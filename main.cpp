#include "Signalingserver.h"
#include <iostream>
#include <cstdlib>
#include <csignal>

// 从环境变量读配置，方便 Docker/systemd 部署
static uint16_t getPort()
{
    const char* p = std::getenv("DOTDESK_PORT");
    return p ? static_cast<uint16_t>(std::atoi(p)) : 5000;
}

static bool getSSL()
{
    const char* s = std::getenv("DOTDESK_SSL");
    return s && std::string(s) == "1";
}

int main()
{
    uint16_t port    = getPort();
    bool     useSSL  = getSSL();
    std::string cert = std::getenv("DOTDESK_CERT") ? std::getenv("DOTDESK_CERT") : "";
    std::string key  = std::getenv("DOTDESK_KEY")  ? std::getenv("DOTDESK_KEY")  : "";

    std::cout << "=== DotDesk Signaling Server ===\n"
              << "Port : " << port   << "\n"
              << "SSL  : " << (useSSL ? "on" : "off") << "\n\n";

    SignalingServer server(port, useSSL, cert, key);
    server.run();   // 阻塞

    return 0;
}