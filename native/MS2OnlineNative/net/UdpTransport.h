#pragma once
// UDP-транспорт (Winsock). Для тестов двух копий игры на одном ПК: Steam не соединяет аккаунт сам с собой.
#include "Transport.h"

namespace net
{
    class UdpTransport : public Transport
    {
    public:
        explicit UdpTransport(uint16_t hostPort) : hostPort(hostPort) {}
        ~UdpTransport() override { Close(); }

        bool Open(bool host) override;
        void Close() override;
        bool SendTo(const NetAddress& to, const uint8_t* data, size_t size) override;
        bool Receive(NetAddress& from, std::vector<uint8_t>& data) override;
        const char* Name() const override { return "UDP"; }

    private:
        uint16_t hostPort;
        uintptr_t sock = ~uintptr_t(0);  // SOCKET; INVALID_SOCKET, пока закрыт
    };
}
