#pragma once
// Транспорт: только ненадёжные датаграммы. Надёжность, порядок и подтверждения — уровнем выше (Session),
// поэтому UDP и Steam ведут себя одинаково.
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include "NetAddress.h"

namespace net
{
    class Transport
    {
    public:
        virtual ~Transport() = default;

        // host = true — принимать входящие (UDP: занять известный порт, Steam: принимать сессии)
        virtual bool Open(bool host) = 0;
        virtual void Close() = 0;
        virtual bool SendTo(const NetAddress& to, const uint8_t* data, size_t size) = 0;
        // Забрать один пришедший пакет; false — пакетов больше нет
        virtual bool Receive(NetAddress& from, std::vector<uint8_t>& data) = 0;
        // Отправить всё отложенное немедленно (игра закрывается: другого случая не будет)
        virtual void Flush() {}
        // Транспорт сам узнал, что связь с собеседником оборвалась (Steam); false — таких больше нет
        virtual bool PollDisconnected(NetAddress& who) { return false; }

        virtual const char* Name() const = 0;
        // Имя игрока по умолчанию (Steam — имя профиля)
        virtual std::string LocalName() const { return ""; }
    };
}
