#include "Signalingserver.h"
#include <App.h>
#include <nlohmann/json.hpp>
#include <iostream>
#include <string_view>
#include <chrono>
#include <iomanip>
#include <sstream>
#include <ctime>

using json = nlohmann::json;

// ── close code 定义 ───────────────────────────────────────────────
// 1000 Normal          — 正常关闭（发了 bye）
// 1001 Going Away      — 软件关闭（发了 bye）
// 1006 Abnormal        — 网络掉线（没有发 bye，TCP 直接断）
// 4000 我们自定义       — 被踢掉（同角色重连替换）
static constexpr int kCodeNormal    = 1000;
static constexpr int kCodeGoingAway = 1001;
static constexpr int kCodeAbnormal  = 1006;
static constexpr int kCodeReplaced  = 4000;

// 判断是否是主动关闭（发过 bye，不需要重连）
// 1000 = 正常关闭
// 1001 = Going Away（标签关闭/导航离开）
// 1005 = No Status（wscat/客户端未发 close code，视为异常）
// 1006 = Abnormal（TCP 直接断，网络掉线）
// 4000 = 被踢（同角色重连替换）
static bool isGraceful(int code)
{
    // 只有明确的正常关闭才算 graceful
    // 1005 虽然"没有错误"但表示客户端没有发 close frame，视为异常
    return code == kCodeNormal || code == kCodeGoingAway;
}

// ── 工具 ──────────────────────────────────────────────────────────

static std::string nowTime()
{
    using namespace std::chrono;

    auto now = system_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;

    std::time_t t = system_clock::to_time_t(now);
    std::tm tm{};

#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif

    std::ostringstream oss;
    oss << std::put_time(&tm, "%H:%M:%S")
        << "."
        << std::setfill('0') << std::setw(3) << ms.count();

    return oss.str();
}

static const char* roleName(PeerRole role)
{
    return role == PeerRole::Host ? "host" : "guest";
}

static const char* peerRoleName(PeerRole role)
{
    return role == PeerRole::Host ? "guest" : "host";
}

template<typename WS>
static void sendJson(WS* ws, const json& obj)
{
    if (ws) ws->send(obj.dump(), uWS::OpCode::TEXT);
}

// ── SignalingServer ───────────────────────────────────────────────

SignalingServer::SignalingServer(uint16_t port, bool useSSL,
    const std::string& certFile, const std::string& keyFile)
    : _port(port), _useSSL(useSSL), _certFile(certFile), _keyFile(keyFile)
{}

Room& SignalingServer::getOrCreateRoom(const std::string& id)
{
    auto it = _rooms.find(id);
    if (it == _rooms.end())
    {
        Room r; r.id = id;
        _rooms[id] = r;
    }
    return _rooms[id];
}

void SignalingServer::removeFromRoom(const PeerData& pd)
{
    auto it = _rooms.find(pd.deviceCode);
    if (it == _rooms.end()) return;

    auto& room = it->second;
    if (pd.role == PeerRole::Host) room.hostWs  = nullptr;
    else                           room.guestWs = nullptr;

    if (room.isEmpty()) _rooms.erase(it);
}

// ── 路由注册（模板，App / SSLApp 通用）───────────────────────────

template<typename APP>
void SignalingServer::setupRoutes(APP& app)
{
    app.template ws<PeerData>("/ws/:deviceCode/:role",
    {
        .compression      = uWS::DISABLED,
        .maxPayloadLength = 64 * 1024,
        .idleTimeout      = 60,

        // ── upgrade：提取路径参数 → userData ─────────────────────
        .upgrade = [](auto* res, auto* req, auto* ctx)
        {
            auto code = std::string(req->getParameter(0));
            auto role = std::string(req->getParameter(1));

            res->template upgrade<PeerData>(
                PeerData{
                    (role == "host") ? PeerRole::Host : PeerRole::Guest,
                    code,
                    false   // graceful = false 初始值
                },
                req->getHeader("sec-websocket-key"),
                req->getHeader("sec-websocket-protocol"),
                req->getHeader("sec-websocket-extensions"),
                ctx
            );
        },

        // ── open：注册到房间，通知对端 ────────────────────────────
        .open = [this](auto* ws)
        {
            auto& pd   = *ws->getUserData();
            auto& code = pd.deviceCode;
            auto  role = roleName(pd.role);

            if (code.empty()) { ws->end(1008, "invalid params"); return; }

            std::lock_guard lock(_mu);
            auto& room = getOrCreateRoom(code);

            void*& slot = (pd.role == PeerRole::Host)
                          ? room.hostWs : room.guestWs;

            // 踢掉旧连接（断线重连场景）
            if (slot)
            {
                auto* old = reinterpret_cast<
                    uWS::WebSocket<false, true, PeerData>*>(slot);

                std::cout << "[" << nowTime() << "] "
                          << "[" << code << "][" << role << "] "
                          << "旧连接被新连接替换\n";

                old->getUserData()->graceful = true;  // 被踢，不算网络掉线
                old->end(kCodeReplaced, "replaced by new connection");
            }

            slot = ws;

            std::cout << "[" << nowTime() << "] "
                      << "[" << code << "][" << role << "] 已连接\n";

            // 通知对端：你的 peer 上线了
            void* peerPtr = room.peerOf(pd.role);
            if (peerPtr)
            {
                auto* peer = reinterpret_cast<
                    uWS::WebSocket<false, true, PeerData>*>(peerPtr);

                auto peerRole = std::string(peerRoleName(pd.role));

                std::cout << "[" << nowTime() << "] "
                          << "[" << code << "] "
                          << role << " <-> " << peerRole
                          << " 配对成功\n";

                sendJson(peer, {{"type", "peer-joined"}, {"role", role}});
                sendJson(ws,   {{"type", "peer-joined"}, {"role", peerRole}});
            }
            else
            {
                std::cout << "[" << nowTime() << "] "
                          << "[" << code << "][" << role << "] "
                          << "等待 " << peerRoleName(pd.role) << " 连接\n";
            }
        },

        // ── message：转发给对端 ───────────────────────────────────
        .message = [this](auto* ws, std::string_view msg, uWS::OpCode opCode)
        {
            if (opCode != uWS::OpCode::TEXT) return;

            auto& pd = *ws->getUserData();

            json j;
            try { j = json::parse(msg); } catch (...) { return; }
            if (!j.is_object()) return;

            auto type = j.value("type", "?");

            auto fromRole = roleName(pd.role);
            auto toRole   = peerRoleName(pd.role);

            std::cout << "[" << nowTime() << "] "
                      << "[" << pd.deviceCode << "]["
                      << fromRole << " -> " << toRole
                      << "] " << type << "\n";

            // 收到 bye：标记为主动关闭
            // 不在 message 回调里直接调 ws->end()，会导致 uWS 事件循环异常
            // 改为：转发给对端，然后用 ws->close() 发送 close frame
            // close frame 发出后会触发 close 回调，在那里清理房间
            if (type == "bye")
            {
                pd.graceful = true;

                // 先转发给对端
                {
                    std::lock_guard lock(_mu);
                    auto it = _rooms.find(pd.deviceCode);
                    if (it != _rooms.end())
                    {
                        void* peerPtr = it->second.peerOf(pd.role);
                        if (peerPtr)
                        {
                            auto* peer = reinterpret_cast<
                                uWS::WebSocket<false, true, PeerData>*>(peerPtr);

                            std::cout << "[" << nowTime() << "] "
                                      << "[" << pd.deviceCode << "]["
                                      << fromRole << " -> " << toRole
                                      << "] 转发 bye\n";

                            peer->send(msg, uWS::OpCode::TEXT);
                        }
                        else
                        {
                            std::cout << "[" << nowTime() << "] "
                                      << "[" << pd.deviceCode << "]["
                                      << fromRole << " -> " << toRole
                                      << "] bye 无对端可转发\n";
                        }
                    }
                }

                // 发送 close frame（不阻塞事件循环）
                ws->close();
                return;
            }

            // 转发给对端（非 bye 消息）
            std::lock_guard lock(_mu);
            auto it = _rooms.find(pd.deviceCode);
            if (it == _rooms.end())
            {
                std::cout << "[" << nowTime() << "] "
                          << "[" << pd.deviceCode << "]["
                          << fromRole << " -> " << toRole
                          << "] 房间不存在，消息丢弃 type=" << type << "\n";
                return;
            }

            void* peerPtr = it->second.peerOf(pd.role);
            if (!peerPtr)
            {
                std::cout << "[" << nowTime() << "] "
                          << "[" << pd.deviceCode << "]["
                          << fromRole << " -> " << toRole
                          << "] 对端不在线，消息丢弃 type=" << type << "\n";
                return;
            }

            auto* peer = reinterpret_cast<
                uWS::WebSocket<false, true, PeerData>*>(peerPtr);

            peer->send(msg, uWS::OpCode::TEXT);
        },

        // ── close：区分主动关闭 vs 网络掉线，通知对端不同消息 ────
        .close = [this](auto* ws, int closeCode, std::string_view reason)
        {
            auto& pd   = *ws->getUserData();
            auto  role = roleName(pd.role);
            auto  peerRole = peerRoleName(pd.role);

            // graceful = 收到过 bye 消息 或 close code 是正常关闭
            bool graceful = pd.graceful || isGraceful(closeCode);

            std::cout << "[" << nowTime() << "] "
                      << "[" << pd.deviceCode << "][" << role << "] 断开"
                      << "  code=" << closeCode
                      << "  graceful=" << (graceful ? "yes" : "no");

            if (!reason.empty())
            {
                std::cout << "  reason=" << reason;
            }

            std::cout << "\n";

            // 通知对端
            {
                std::lock_guard lock(_mu);
                auto it = _rooms.find(pd.deviceCode);
                if (it != _rooms.end())
                {
                    void* peerPtr = it->second.peerOf(pd.role);
                    if (peerPtr)
                    {
                        auto* peer = reinterpret_cast<
                            uWS::WebSocket<false, true, PeerData>*>(peerPtr);

                        if (graceful)
                        {
                            std::cout << "[" << nowTime() << "] "
                                      << "[" << pd.deviceCode << "]["
                                      << role << " -> " << peerRole
                                      << "] 通知 peer-left graceful=true\n";

                            // 主动关闭 → 对端不重连，回到待机
                            sendJson(peer, {
                                {"type",     "peer-left"},
                                {"graceful", true},
                                {"role",     role}
                            });
                        }
                        else
                        {
                            std::cout << "[" << nowTime() << "] "
                                      << "[" << pd.deviceCode << "]["
                                      << role << " -> " << peerRole
                                      << "] 通知 peer-left graceful=false\n";

                            // 网络掉线 → 对端重置并等待重连
                            sendJson(peer, {
                                {"type",     "peer-left"},
                                {"graceful", false},
                                {"role",     role}
                            });
                        }
                    }
                    else
                    {
                        std::cout << "[" << nowTime() << "] "
                                  << "[" << pd.deviceCode << "]["
                                  << role << " -> " << peerRole
                                  << "] 对端不在线，无需通知\n";
                    }
                }

                removeFromRoom(pd);
            }
        },
    })

    // ── GET /api/device/:deviceCode ── 查询设备是否在线 ──────────
    .get("/api/device/:deviceCode", [this](auto* res, auto* req)
    {
        auto code = std::string(req->getParameter(0));

        std::lock_guard lock(_mu);
        auto it = _rooms.find(code);
        bool online = (it != _rooms.end()) && (it->second.hostWs != nullptr);

        res->writeHeader("Content-Type", "application/json")
           ->writeHeader("Access-Control-Allow-Origin", "*")
           ->end(json{{"online", online}, {"code", code}}.dump());
    })

    // ── GET /health ───────────────────────────────────────────────
    .get("/health", [this](auto* res, auto*)
    {
        std::lock_guard lock(_mu);
        int hosts = 0;
        for (auto& [id, room] : _rooms)
            if (room.hostWs) hosts++;

        res->writeHeader("Content-Type", "application/json")
           ->end(json{
               {"status",      "ok"},
               {"rooms",       (int)_rooms.size()},
               {"onlineHosts", hosts}
           }.dump());
    })

    .listen(_port, [this](auto* sock)
    {
        if (sock)
        {
            std::cout << "[" << nowTime() << "] "
                      << "DotDesk 信令服务器已启动  port=" << _port << "\n";
        }
        else
        {
            std::cerr << "[" << nowTime() << "] "
                      << "监听失败  port=" << _port << "\n";
        }
    })

    .run();
}

void SignalingServer::run()
{
    if (_useSSL)
    {
        uWS::SSLApp app({
            .key_file_name  = _keyFile.c_str(),
            .cert_file_name = _certFile.c_str(),
        });
        setupRoutes(app);
    }
    else
    {
        uWS::App app;
        setupRoutes(app);
    }
}