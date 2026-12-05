#pragma once
// Сверка врагов хоста и гостя — только для лога, на игру не влияет. Хост раз в несколько секунд присылает снимок врагов
// рядом с игроками, гость сравнивает его со своей копией в тот же момент часов хоста (с учётом задержки интерполяции).
// Миры разные, точного совпадения нет: сравниваем с допусками и дискретное (жив, спрятан, монтаж). Цель не сравниваем:
// у копии нет ИИ. Без зависимостей от игры — проверяется в tests\NetTest.cpp.
#include <cmath>
#include <map>
#include <string>
#include "../net/Protocol.h"

namespace game
{
    enum AuditField : uint8_t
    {
        AuditMissing = 1,    // у гостя нет копии (нет ключа или свой враг не найден)
        AuditPosition = 2,
        AuditHealth = 4,
        AuditDeath = 8,
        AuditMontage = 16,
        AuditHidden = 32,
    };

    constexpr float AuditPositionTolerance = 200.0f;  // см: враг бежит ~6 м/с, момент сравнения совпадает до кадра
    constexpr float AuditHealthTolerance = 5.0f;      // как HealthTolerance: меньше гость не выравнивает
    constexpr size_t AuditPerPacket = 50;             // 50 × 23 байта — меньше MaxPacketSize

    struct AuditEntry
    {
        uint16_t id = 0;
        float pos[3] = {};
        float health = -1;  // -1 — нет компонента здоровья
        bool dead = false;
        bool hidden = false;
        uint32_t montage = 0;  // AuditHash имени активного монтажа, 0 — монтажа нет

        void Write(net::ByteWriter& w) const
        {
            w.U16(id);
            for (float v : pos) w.F32(v);
            w.F32(health);
            w.U8(static_cast<uint8_t>((dead ? 1 : 0) | (hidden ? 2 : 0)));
            w.U32(montage);
        }

        bool Read(net::ByteReader& r)
        {
            id = r.U16();
            for (float& v : pos) v = r.F32();
            health = r.F32();
            uint8_t flags = r.U8();
            dead = (flags & 1) != 0;
            hidden = (flags & 2) != 0;
            montage = r.U32();
            return r.Ok();
        }
    };

    // Что гость видит у своей копии; found = false — копии нет
    struct AuditLocal
    {
        bool found = false;
        float pos[3] = {};
        float health = -1;
        bool dead = false;
        bool hidden = false;
        uint32_t montage = 0;
    };

    // FNV-1a: имя монтажа совпадает на обоих ПК, указатель — нет
    inline uint32_t AuditHash(const std::string& text)
    {
        uint32_t hash = 2166136261u;
        for (unsigned char c : text)
        {
            hash ^= c;
            hash *= 16777619u;
        }
        return hash ? hash : 1;  // 0 занят под «монтажа нет»
    }

    // Какие поля разошлись (маска AuditField)
    inline uint8_t AuditCompare(const AuditEntry& host, const AuditLocal& local)
    {
        if (!local.found) return AuditMissing;
        uint8_t mask = 0;
        if (host.dead != local.dead) mask |= AuditDeath;
        if (host.dead || local.dead) return mask;  // у трупа своя физика и анимация смерти
        float dx = host.pos[0] - local.pos[0], dy = host.pos[1] - local.pos[1], dz = host.pos[2] - local.pos[2];
        if (dx * dx + dy * dy + dz * dz > AuditPositionTolerance * AuditPositionTolerance) mask |= AuditPosition;
        if (host.health >= 0 && local.health >= 0 && fabsf(host.health - local.health) > AuditHealthTolerance) mask |= AuditHealth;
        if (host.montage != local.montage) mask |= AuditMontage;
        if (host.hidden != local.hidden) mask |= AuditHidden;
        return mask;
    }

    inline std::string AuditFieldNames(uint8_t mask)
    {
        std::string names;
        auto add = [&](uint8_t field, const char* name) {
            if (!(mask & field)) return;
            if (!names.empty()) names += ", ";
            names += name;
        };
        add(AuditMissing, "нет копии");
        add(AuditPosition, "положение");
        add(AuditHealth, "здоровье");
        add(AuditDeath, "смерть");
        add(AuditMontage, "монтаж");
        add(AuditHidden, "видимость");
        return names;
    }

    // Разовое расхождение — обычно сообщение в пути. Сообщаем о поле, разошедшемся в двух сверках подряд, один раз;
    // снова — только если оно успело сойтись
    class AuditTracker
    {
    public:
        struct Result
        {
            uint8_t fresh = 0;     // пора сообщить
            uint8_t resolved = 0;  // сообщали, теперь сошлось
        };

        Result Update(uint16_t id, uint8_t mask)
        {
            State& state = states[id];
            Result result;
            result.resolved = state.reported & static_cast<uint8_t>(~mask);
            result.fresh = mask & state.last & static_cast<uint8_t>(~state.reported);
            state.reported = (state.reported & mask) | result.fresh;
            state.last = mask;
            return result;
        }

        void Forget(uint16_t id) { states.erase(id); }
        void Clear() { states.clear(); }

    private:
        struct State
        {
            uint8_t last = 0, reported = 0;
        };
        std::map<uint16_t, State> states;
    };
}
