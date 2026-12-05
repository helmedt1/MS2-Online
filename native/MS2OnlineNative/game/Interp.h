#pragma once
// Интерполяция удалённого персонажа по снимкам (фантом игрока, враг у гостя). Показываем прошлое с задержкой
// InterpDelay: между двумя снимками всегда есть что смешать. Время снимков — часы отправителя; сдвиг к своим часам
// оценивается по самому быстрому пакету.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>

namespace game
{
    struct Snapshot
    {
        double time = 0;  // часы отправителя, с
        double pos[3] = {};
        double yaw = 0;
        double vel[3] = {};
        double accel[3] = {};
        bool hasAccel = false;  // прислано ускорение от ввода (игрок); у врагов — нет, считается по скорости
    };

    class Interp
    {
    public:
        static constexpr double InterpDelay = 0.12;
        static constexpr double MaxExtrapolation = 0.25;  // снимки пропали — недолго продолжаем по скорости
        static constexpr size_t MaxSnapshots = 32;

        // timeMs — часы отправителя, now — свои (с). Устаревшие (не новее последнего) отбрасываются
        void Add(uint32_t timeMs, const float pos[3], float yaw, const float vel[3], double now, const float* accel = nullptr)
        {
            Snapshot s;
            s.time = timeMs / 1000.0;
            if (!snapshots.empty() && s.time <= snapshots.back().time) return;
            for (int k = 0; k < 3; k++)
            {
                s.pos[k] = pos[k];
                s.vel[k] = vel[k];
                if (accel) s.accel[k] = accel[k];
            }
            s.hasAccel = accel != nullptr;
            s.yaw = yaw;
            // Сдвиг часов: минимум «пришло − отправлено» ≈ самый быстрый пакет; медленно следуем за дрейфом
            double offset = now - s.time;
            if (!haveOffset || offset < clockOffset)
            {
                clockOffset = offset;
                haveOffset = true;
            }
            else
            {
                clockOffset += (offset - clockOffset) * 0.01;
            }
            snapshots.push_back(s);
            while (snapshots.size() > MaxSnapshots) snapshots.pop_front();
        }

        bool Ready() const { return haveOffset && !snapshots.empty(); }
        // Момент по часам отправителя, который показываем сейчас
        double RenderTime(double now) const { return now - clockOffset - InterpDelay; }
        const Snapshot& Latest() const { return snapshots.back(); }

        bool Sample(double renderTime, Snapshot& out) const
        {
            if (snapshots.empty()) return false;
            if (renderTime <= snapshots.front().time)
            {
                out = snapshots.front();
                return true;
            }
            for (size_t i = 1; i < snapshots.size(); i++)
            {
                const Snapshot& b = snapshots[i];
                if (b.time < renderTime) continue;
                const Snapshot& a = snapshots[i - 1];
                double t = (renderTime - a.time) / (b.time - a.time);
                for (int k = 0; k < 3; k++)
                {
                    out.pos[k] = a.pos[k] + (b.pos[k] - a.pos[k]) * t;
                    out.vel[k] = a.vel[k] + (b.vel[k] - a.vel[k]) * t;
                    out.accel[k] = a.accel[k] + (b.accel[k] - a.accel[k]) * t;
                }
                out.hasAccel = a.hasAccel && b.hasAccel;
                double delta = fmod(b.yaw - a.yaw + 540.0, 360.0) - 180.0;  // кратчайший поворот
                out.yaw = a.yaw + delta * t;
                out.time = renderTime;
                return true;
            }
            out = snapshots.back();
            double dt = (std::min)(renderTime - out.time, MaxExtrapolation);
            for (int k = 0; k < 3; k++) out.pos[k] += out.vel[k] * dt;
            return true;
        }

    private:
        std::deque<Snapshot> snapshots;
        double clockOffset = 0;  // свои часы − часы отправителя
        bool haveOffset = false;
    };
}
