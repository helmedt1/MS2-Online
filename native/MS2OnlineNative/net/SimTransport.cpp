#include "SimTransport.h"
#include <chrono>
#include "../Log.h"

namespace net
{
    namespace
    {
        double Now()
        {
            using namespace std::chrono;
            return duration<double>(steady_clock::now().time_since_epoch()).count();
        }
    }

    SimTransport::SimTransport(std::unique_ptr<Transport> inner, const SimSettings& settings, unsigned seed)
        : inner(std::move(inner)), settings(settings), rng(seed)
    {
    }

    bool SimTransport::Open(bool host)
    {
        queue.clear();
        sent = lost = 0;
        return inner->Open(host);
    }

    void SimTransport::Close()
    {
        Release(true);  // прощание уходит сразу: дальше транспорт закрыт
        if (sent > 0) Log("имитация сети: отправлено пакетов %d, потеряно %d", sent, lost);
        sent = lost = 0;
        inner->Close();
    }

    bool SimTransport::SendTo(const NetAddress& to, const uint8_t* data, size_t size)
    {
        Release(false);
        sent++;
        if (std::uniform_int_distribution<int>(0, 99)(rng) < settings.lossPercent)
        {
            lost++;
            return true;
        }
        double delayMs = settings.pingMs / 2.0;
        if (settings.jitterMs > 0) delayMs += std::uniform_int_distribution<int>(0, settings.jitterMs)(rng);
        if (delayMs <= 0) return inner->SendTo(to, data, size);
        queue.emplace(Now() + delayMs / 1000.0, Pending{ to, std::vector<uint8_t>(data, data + size) });
        return true;
    }

    bool SimTransport::Receive(NetAddress& from, std::vector<uint8_t>& data)
    {
        Release(false);  // сессия зовёт приём каждое обновление, даже когда отправлять нечего
        return inner->Receive(from, data);
    }

    void SimTransport::Flush()
    {
        Release(true);
        inner->Flush();
    }

    void SimTransport::Release(bool all)
    {
        double now = Now();
        while (!queue.empty() && (all || queue.begin()->first <= now))
        {
            const Pending& pending = queue.begin()->second;
            inner->SendTo(pending.to, pending.data.data(), pending.data.size());
            queue.erase(queue.begin());
        }
    }
}
