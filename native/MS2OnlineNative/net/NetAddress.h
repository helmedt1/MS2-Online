#pragma once
// Адрес собеседника: IPv4 + порт (UDP, тесты на одном ПК) или SteamID64 (Steam P2P).
#include <cstdint>
#include <string>

namespace net
{
    struct NetAddress
    {
        enum class Kind : uint8_t { None, Ip, Steam };

        Kind kind = Kind::None;
        uint32_t ip = 0;      // IPv4, порядок байт сети (как sin_addr)
        uint16_t port = 0;    // порядок байт хоста
        uint64_t steamId = 0;

        static NetAddress FromIp(uint32_t ip, uint16_t port);
        static NetAddress FromSteam(uint64_t steamId);
        // "1.2.3.4:27777", "1.2.3.4" (порт по умолчанию), "steam:76561198..."
        static bool Parse(const std::string& text, uint16_t defaultPort, NetAddress& out);

        std::string ToString() const;
        bool IsValid() const { return kind != Kind::None; }

        bool operator==(const NetAddress& o) const
        {
            return kind == o.kind && ip == o.ip && port == o.port && steamId == o.steamId;
        }
        bool operator!=(const NetAddress& o) const { return !(*this == o); }
    };
}
