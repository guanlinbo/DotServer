#pragma once
#include <string>
#include <unordered_map>
#include <mutex>
#include "Room.h"

struct PeerData
{
    PeerRole    role;
    std::string deviceCode;
    bool        graceful = false;   // 收到 bye 消息 or 正常 close code
};

class SignalingServer
{
public:
    explicit SignalingServer(uint16_t port, bool useSSL = false,
                             const std::string& certFile = "",
                             const std::string& keyFile  = "");
    void run();

private:
    uint16_t    _port;
    bool        _useSSL;
    std::string _certFile, _keyFile;

    std::unordered_map<std::string, Room> _rooms;
    std::mutex _mu;

    Room& getOrCreateRoom(const std::string& id);
    void  removeFromRoom(const PeerData& pd);   // 不再需要 ws 指针

    template<typename APP>
    void setupRoutes(APP& app);
};