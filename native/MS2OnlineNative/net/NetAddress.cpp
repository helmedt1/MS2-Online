#include "NetAddress.h"
#include <cstdio>
#include <cstdlib>

namespace net
{
    NetAddress NetAddress::FromIp(uint32_t ip, uint16_t port)
    {
        NetAddress a;
        a.kind = Kind::Ip;
        a.ip = ip;
        a.port = port;
        return a;
    }

    NetAddress NetAddress::FromSteam(uint64_t steamId)
    {
        NetAddress a;
        a.kind = Kind::Steam;
        a.steamId = steamId;
        return a;
    }

    bool NetAddress::Parse(const std::string& text, uint16_t defaultPort, NetAddress& out)
    {
        if (text.rfind("steam:", 0) == 0)
        {
            uint64_t id = std::strtoull(text.c_str() + 6, nullptr, 10);
            if (id == 0) return false;
            out = FromSteam(id);
            return true;
        }
        unsigned a, b, c, d, port = defaultPort;
        char tail;
        int n = sscanf_s(text.c_str(), "%u.%u.%u.%u:%u%c", &a, &b, &c, &d, &port, &tail, 1);
        if ((n != 4 && n != 5) || a > 255 || b > 255 || c > 255 || d > 255 || port == 0 || port > 65535) return false;
        // Байты адреса в памяти по порядку a.b.c.d — порядок сети
        out = FromIp(a | (b << 8) | (c << 16) | (d << 24), static_cast<uint16_t>(port));
        return true;
    }

    std::string NetAddress::ToString() const
    {
        char text[64];
        switch (kind)
        {
        case Kind::Ip:
            sprintf_s(text, "%u.%u.%u.%u:%u", ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, ip >> 24, port);
            return text;
        case Kind::Steam:
            sprintf_s(text, "steam:%llu", static_cast<unsigned long long>(steamId));
            return text;
        default:
            return "(нет)";
        }
    }
}
