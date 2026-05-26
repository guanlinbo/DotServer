#pragma once
#include <string>
#include <chrono>

enum class PeerRole { Host, Guest };

// 房间：host（被控端）+ guest（控制端）
// 用 void* 持有 uWS::WebSocket* 避免模板污染头文件
struct Room
{
    std::string id;
    void* hostWs  = nullptr;   // PeerState* 挂在 ws->getUserData()
    void* guestWs = nullptr;

    std::chrono::steady_clock::time_point createdAt
        = std::chrono::steady_clock::now();

    bool isFull()  const { return hostWs && guestWs; }
    bool isEmpty() const { return !hostWs && !guestWs; }

    // 返回对端指针（用于消息转发）
    void* peerOf(PeerRole role) const
    {
        return role == PeerRole::Host ? guestWs : hostWs;
    }
};