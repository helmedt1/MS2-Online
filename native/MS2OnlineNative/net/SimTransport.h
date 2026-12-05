#pragma once
// Имитация плохой сети поверх любого транспорта: задержка, разброс задержки (даёт и перестановку пакетов), потери.
// Только для тестов; включается настройками Sim* в config.txt или параметрами -ms2sim*. По умолчанию выключена.
#include <map>
#include <memory>
#include <random>
#include "Transport.h"

namespace net
{
    struct SimSettings
    {
        int pingMs = 0;       // RTT, если имитация включена у обеих сторон: каждая задерживает свои пакеты на половину
        int jitterMs = 0;     // к задержке каждого пакета прибавляется случайное 0..jitterMs
        int lossPercent = 0;  // сколько исходящих пакетов теряется

        bool Active() const { return pingMs > 0 || jitterMs > 0 || lossPercent > 0; }
    };

    class SimTransport : public Transport
    {
    public:
        SimTransport(std::unique_ptr<Transport> inner, const SimSettings& settings, unsigned seed);

        bool Open(bool host) override;
        void Close() override;
        bool SendTo(const NetAddress& to, const uint8_t* data, size_t size) override;
        bool Receive(NetAddress& from, std::vector<uint8_t>& data) override;
        void Flush() override;
        bool PollDisconnected(NetAddress& who) override { return inner->PollDisconnected(who); }

        const char* Name() const override { return inner->Name(); }
        std::string LocalName() const override { return inner->LocalName(); }

        int PacketsSent() const { return sent; }   // сколько пакетов пыталась отправить сессия, вместе с потерянными
        int PacketsLost() const { return lost; }

    private:
        struct Pending
        {
            NetAddress to;
            std::vector<uint8_t> data;
        };

        void Release(bool all);

        std::unique_ptr<Transport> inner;
        SimSettings settings;
        std::mt19937 rng;
        std::multimap<double, Pending> queue;  // по времени отправки
        int sent = 0, lost = 0;
    };
}
