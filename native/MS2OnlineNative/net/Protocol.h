#pragma once
// Протокол MS2Online. Пакет — одно сообщение:
//   u16 Magic | u8 ProtocolVersion | u8 тип | u8 флаги | u16 seq (порядковый номер надёжного сообщения) | данные
// либо пачка (тип Bundle): несколько сообщений одному собеседнику, накопленных за тик (см. Session::FlushPeer).
// Hello, Reject и Bye в пачку не кладутся: их формат должен читаться любой версией.
// Типы 1..63 — служебные (Session), 64+ — игровые (передаются слушателю сессии как есть).
// Числа — little-endian (x64 Windows с обеих сторон), строки — u8 длина + UTF-8.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace net
{
    constexpr uint16_t Magic = 0x324D;      // "M2"
    constexpr uint8_t ProtocolVersion = 38;  // менять при любой несовместимой правке протокола (и игровых сообщений)
    constexpr size_t HeaderSize = 7;
    constexpr size_t PrefixSize = 3;        // Magic и версия: в пачке общие, у вложенных сообщений их нет
    constexpr size_t MaxPacketSize = 1400;  // меньше MTU — без фрагментации (Steam большие сообщения режет сам); предел пачки
    // Предел одного сообщения: оно уходит отдельным пакетом (Steam делит сам, UDP — IP-фрагментами). 15.11 внешность игрока весила
    // 1402 байта и не доходила вовсе (предел был 1400) — напарники видели прежнее снаряжение
    constexpr size_t MaxMessageSize = 16000;
    // Хост + до 2 союзников (напарники или призрачные помощники) + до 2 захватчиков (решение 19.11). Кто куда — решает игровой
    // уровень по роли из Hello (Session::Listener::OnJoinRequest)
    constexpr int MaxPlayers = 5;
    constexpr uint8_t HostId = 0;
    constexpr uint8_t InvalidId = 0xFF;

    enum class MsgType : uint8_t
    {
        Ack = 1,       // u16 seq — подтверждение надёжного сообщения
        Hello,         // гость → хост: имя, u32 номер соединения (случайный на каждый вход), u16 n + n байт сведений игрока (роль, сила)
        Welcome,       // хост → гость: id гостя, имя хоста, u16 n + n байт сведений хоста
        Reject,        // хост → гость: причина (RejectReason)
        PlayerJoined,  // хост → гости: id, имя, u16 n + n байт сведений игрока
        PlayerLeft,    // хост → гости: id
        Ping,          // u32 время отправителя, мс
        Pong,          // u32 то же время — отправитель считает RTT
        Bye,           // выход из сессии
        Bundle,        // пачка сообщений одному собеседнику: подряд { u16 длина | u8 тип | u8 флаги | u16 seq | данные }
        GameFirst = 64,
    };

    enum class RejectReason : uint8_t
    {
        Full = 1,
        VersionMismatch,
        NoSlot,    // для этой роли места нет (ячейка занята, на перезарядке или её условие не выполнено)
        Busy,      // у хоста идёт кат-сцена — попробовать позже
    };

    inline const char* RejectText(RejectReason reason)
    {
        switch (reason)
        {
        case RejectReason::Full: return "хост отказал: сессия заполнена";
        case RejectReason::VersionMismatch: return "хост отказал: другая версия мода";
        case RejectReason::NoSlot: return "хост отказал: нет места для этой роли";
        case RejectReason::Busy: return "хост отказал: у хоста кат-сцена, попробуйте позже";
        }
        return "хост отказал";
    }

    // Сведения игрока (роль, сила) — непрозрачные байты игрового уровня, не длиннее этого
    constexpr size_t MaxPlayerInfo = 64;

    enum PacketFlags : uint8_t
    {
        FlagReliable = 1,
    };

    // Сравнение номеров с переполнением: a новее b
    inline bool SeqNewer(uint16_t a, uint16_t b)
    {
        return static_cast<int16_t>(a - b) > 0;
    }

    class ByteWriter
    {
    public:
        void U8(uint8_t v) { Raw(&v, 1); }
        void U16(uint16_t v) { Raw(&v, 2); }
        void U32(uint32_t v) { Raw(&v, 4); }
        void U64(uint64_t v) { Raw(&v, 8); }
        void F32(float v) { Raw(&v, 4); }
        void Str(const std::string& s)
        {
            size_t n = (std::min)(s.size(), size_t(255));
            U8(static_cast<uint8_t>(n));
            Raw(s.data(), n);
        }
        void Raw(const void* p, size_t n)
        {
            auto* b = static_cast<const uint8_t*>(p);
            data.insert(data.end(), b, b + n);
        }

        const uint8_t* Data() const { return data.data(); }
        size_t Size() const { return data.size(); }

    private:
        std::vector<uint8_t> data;
    };

    // Чтение с проверкой границ: при выходе за конец Ok() = false, дальше читаются нули
    class ByteReader
    {
    public:
        ByteReader(const uint8_t* data, size_t size) : data(data), size(size) {}

        uint8_t U8() { uint8_t v = 0; Raw(&v, 1); return v; }
        uint16_t U16() { uint16_t v = 0; Raw(&v, 2); return v; }
        uint32_t U32() { uint32_t v = 0; Raw(&v, 4); return v; }
        uint64_t U64() { uint64_t v = 0; Raw(&v, 8); return v; }
        float F32() { float v = 0; Raw(&v, 4); return v; }
        std::string Str()
        {
            std::string s(U8(), '\0');
            if (!Raw(s.data(), s.size())) s.clear();
            return s;
        }
        bool Raw(void* out, size_t n)
        {
            if (!ok || n > size - pos)
            {
                ok = false;
                memset(out, 0, n);
                return false;
            }
            memcpy(out, data + pos, n);
            pos += n;
            return true;
        }

        bool Skip(size_t n)
        {
            if (!ok || n > size - pos) return ok = false;
            pos += n;
            return true;
        }

        bool Ok() const { return ok; }
        const uint8_t* Rest() const { return data + pos; }
        size_t Remaining() const { return size - pos; }

    private:
        const uint8_t* data;
        size_t size;
        size_t pos = 0;
        bool ok = true;
    };

    struct PacketHeader
    {
        uint8_t version = 0;
        uint8_t type = 0;
        uint8_t flags = 0;
        uint16_t seq = 0;
    };

    inline void WriteHeader(ByteWriter& w, uint8_t type, uint8_t flags, uint16_t seq)
    {
        w.U16(Magic);
        w.U8(ProtocolVersion);
        w.U8(type);
        w.U8(flags);
        w.U16(seq);
    }

    // false — не наш пакет. Версию проверяет вызывающий: несовпадение надо уметь отклонить вежливо
    inline bool ReadHeader(ByteReader& r, PacketHeader& h)
    {
        if (r.U16() != Magic) return false;
        h.version = r.U8();
        h.type = r.U8();
        h.flags = r.U8();
        h.seq = r.U16();
        return r.Ok();
    }
}
