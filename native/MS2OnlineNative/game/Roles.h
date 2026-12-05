#pragma once
// Роли игроков и ячейки сессии (решения пользователя 19.11.2026, см. docs\RESEARCH.md — «Знаки, помощники, вторжения»).
// - Союзников у хоста не больше двух: либо 2 напарника (друзья), либо 2 призрачных помощника (по знаку) — смешивать нельзя.
// - Захватчик 1 — как только хост открыл сессию; захватчик 2 — если у хоста 2 союзника любого вида или захватчик 1 прожил
//   в мире хоста 3 минуты. У каждой ячейки захватчика своя перезарядка: 5 минут после ухода её захватчика (смерть, выход).
// - Условия проверяются только при входе: занявший ячейку не теряет её, если условие потом перестало выполняться.
// - Во время кат-сцены у хоста захватчика не впускаем (Busy — пусть попробует позже).
// Чистая логика без игры — проверяется в tests\NetTest.cpp.
#include <cstdint>
#include <map>
#include <vector>
#include "../net/Protocol.h"

namespace game
{
    enum class Role : uint8_t
    {
        Partner = 0,  // постоянный напарник (друг): общий сюжет, общий отдых — как было до 0.1.7
        Helper = 1,   // призрачный помощник по знаку: сюжет хоста не получает, уходит после босса или смерти хоста
        Invader = 2,  // захватчик: враг хоста и союзников
        Host = 3,
    };

    inline const char* RoleName(Role role)
    {
        switch (role)
        {
        case Role::Partner: return "напарник";
        case Role::Helper: return "помощник";
        case Role::Invader: return "захватчик";
        case Role::Host: return "хост";
        }
        return "?";
    }

    // Сила персонажа для подбора знаков и вторжений: числа из телеметрии разработчиков
    // (USpartaBetaTelemetrySubsystem::SubmitPlayerSnapshot: уровень игрока, улучшение оружия, улучшение второй руки)
    struct Power
    {
        uint32_t level = 0;  // весь заработанный мрак (CumulativeGloom); уровень игрока в MS2 всегда 1
        uint8_t weapon = 0;
        uint8_t sidearm = 0;

        // Сильнейший по каждому числу отдельно (сила мира для вторжений: хост и постоянные напарники, решение 19.11)
        static Power Max(const Power& a, const Power& b)
        {
            Power m;
            m.level = a.level > b.level ? a.level : b.level;
            m.weapon = a.weapon > b.weapon ? a.weapon : b.weapon;
            m.sidearm = a.sidearm > b.sidearm ? a.sidearm : b.sidearm;
            return m;
        }
    };

    // Сведения игрока в рукопожатии сессии (Session: Hello / Welcome / PlayerJoined)
    struct PlayerInfo
    {
        Role role = Role::Partner;
        Power power;

        std::vector<uint8_t> Write() const
        {
            net::ByteWriter w;
            w.U8(2);  // версия формата (2 — сила 32 бита)
            w.U8(static_cast<uint8_t>(role));
            w.U32(power.level);
            w.U8(power.weapon);
            w.U8(power.sidearm);
            return std::vector<uint8_t>(w.Data(), w.Data() + w.Size());
        }

        // Пусто или непонятно — напарник без силы (как игроки до 0.1.7)
        static PlayerInfo Read(const std::vector<uint8_t>& bytes)
        {
            PlayerInfo info;
            if (bytes.empty()) return info;
            net::ByteReader r(bytes.data(), bytes.size());
            if (r.U8() != 2) return info;
            uint8_t role = r.U8();
            Power power;
            power.level = r.U32();
            power.weapon = r.U8();
            power.sidearm = r.U8();
            if (!r.Ok() || role > static_cast<uint8_t>(Role::Host)) return info;
            info.role = static_cast<Role>(role);
            info.power = power;
            return info;
        }
    };

    // Хост: кого впускать. Время — секунды игры (как now в Online)
    class SlotRules
    {
    public:
        static constexpr double SecondInvaderAfter = 180.0;  // захватчик 1 прожил в мире столько — открыта ячейка 2
        static constexpr double InvaderCooldown = 300.0;     // перезарядка ячейки после ухода её захватчика

        // Решение о входе. 0 — принять (ячейку занимает OnJoined), иначе net::RejectReason
        uint8_t Decide(Role role, double now, bool cutscene, bool invasionsAllowed) const
        {
            int partners = Count(Role::Partner), helpers = Count(Role::Helper);
            switch (role)
            {
            case Role::Partner:
                return helpers == 0 && partners < 2 ? 0 : Reject(net::RejectReason::NoSlot);
            case Role::Helper:
                return partners == 0 && helpers < 2 ? 0 : Reject(net::RejectReason::NoSlot);
            case Role::Invader:
                if (!invasionsAllowed) return Reject(net::RejectReason::NoSlot);
                if (InvaderSlotFor(now) < 0) return Reject(net::RejectReason::NoSlot);
                return cutscene ? Reject(net::RejectReason::Busy) : 0;
            default:
                return Reject(net::RejectReason::NoSlot);
            }
        }

        // Принятый игрок вошёл (сразу после Decide = 0)
        void OnJoined(uint8_t id, Role role, double now)
        {
            roles[id] = role;
            if (role != Role::Invader) return;
            int slot = InvaderSlotFor(now);
            if (slot < 0) return;  // не бывает: Decide проверил
            invaders[slot].occupant = id;
            invaders[slot].since = now;
        }

        // Игрок ушёл (погиб и вернулся к себе, вышел, пропала связь) — ячейка захватчика уходит на перезарядку
        void OnLeft(uint8_t id, double now)
        {
            roles.erase(id);
            for (Slot& slot : invaders)
            {
                if (slot.occupant != id) continue;
                slot.occupant = net::InvalidId;
                slot.cooldownUntil = now + InvaderCooldown;
            }
        }

        void Reset()
        {
            roles.clear();
            for (Slot& slot : invaders) slot = Slot{};
        }

        int Count(Role role) const
        {
            int n = 0;
            for (auto& [id, r] : roles) n += r == role;
            return n;
        }

        // Номер ячейки захватчика (0, 1), которую занял бы вошедший сейчас; -1 — нет
        int InvaderSlotFor(double now) const
        {
            if (Free(invaders[0], now)) return 0;
            bool secondOpen = Count(Role::Partner) + Count(Role::Helper) >= 2 ||
                (invaders[0].occupant != net::InvalidId && now - invaders[0].since >= SecondInvaderAfter);
            if (secondOpen && Free(invaders[1], now)) return 1;
            return -1;
        }

        Role RoleOf(uint8_t id) const
        {
            auto it = roles.find(id);
            return it == roles.end() ? Role::Partner : it->second;
        }

    private:
        struct Slot
        {
            uint8_t occupant = net::InvalidId;
            double since = 0;
            double cooldownUntil = 0;
        };

        static uint8_t Reject(net::RejectReason reason) { return static_cast<uint8_t>(reason); }
        static bool Free(const Slot& slot, double now) { return slot.occupant == net::InvalidId && now >= slot.cooldownUntil; }

        std::map<uint8_t, Role> roles;  // гости (без хоста)
        Slot invaders[2];
    };
}
