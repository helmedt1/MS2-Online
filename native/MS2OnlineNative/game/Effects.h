#pragma once
// Акторы, которые создают способности врагов: ядовитое облако (BP_ToxicStalker_Fart_AOE), снаряды-корни
// (BP_RootProjectile) и т. п. У гостя способности его копий врагов не работают (ИИ выключен, монтажи — от хоста),
// поэтому таких акторов у него не было. Хост замечает их по ReceiveBeginPlay (владелец или зачинщик — враг под
// синхронизацией) и рассылает класс и положение, гость создаёт такой же у своей копии врага. Урон по гостю от них
// решает гость (корни и облако у двоих летят по-своему; так же действует яд и др. эффекты состояния), хост их удары
// по фантому не пересылает. Только игровой поток.
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "Enemies.h"

namespace SDK
{
    class AActor;
    class APawn;
    class UClass;
}

namespace game
{
    // Игроки в своём мире: актор → id игрока (свой персонаж, фантомы; InvalidId — не игрок) и обратно
    using PlayerOfFn = std::function<uint8_t(const SDK::AActor* actor)>;
    using PlayerActorFn = std::function<SDK::AActor*(uint8_t id)>;

    class EffectSync
    {
    public:
        EffectSync(SendFn send, const EnemySync& enemies, PlayerOfFn playerOf, PlayerActorFn playerActor)
            : send(std::move(send)), enemies(enemies), playerOf(std::move(playerOf)), playerActor(std::move(playerActor)) {}

        // Акторы, начавшие игру (из хука ProcessEvent: ReceiveBeginPlay). Хост рассылает созданные врагами,
        // гость запоминает созданные своими копиями врагов сами (смерть и др.) — чтобы не создать второй такой же
        // Свой снаряд (зачинщик — own) рассылается другим игрокам для вида
        void Process(std::vector<std::pair<SDK::AActor*, int32_t>>& begun, bool host, double now, SDK::APawn* own, uint8_t ownId);
        // Другой игрок выстрелил: создать такой же снаряд для вида (урон придёт как обычный удар)
        void OnPlayerProjectile(const PlayerProjectileMsg& msg, SDK::APawn* own);
        // Снаряд для вида: ударов не наносит
        bool IsCosmetic(const SDK::AActor* actor) const;
        // Гость: хост прислал актор
        void OnSpawn(const EffectSpawnMsg& msg, SDK::APawn* own, double now);
        // Эффект врага под синхронизацией. Его удары решает тот, в чьём мире жертва: гость — по своему персонажу
        // (видит облако и корни у себя), хост — по своему; удары по фантомам и по копиям врагов не засчитываются
        bool IsSynced(const SDK::AActor* actor) const;
        void Reset();
        // Гость, каждый тик: присланный снаряд подлетел к своему персонажу — нанести его удар
        void TrackProjectiles(double now);

    private:
        struct Tracked
        {
            SDK::AActor* actor;
            int32_t index;
            SDK::APawn* own;
            int32_t ownIndex;
            uint16_t enemyId;
            HitData hit;
            double start;
        };
        static constexpr double TrackTime = 6.0;  // с: дольше снаряд не отслеживаем
        static constexpr double ProjectileHitRadius = 150.0, ProjectileHitHeight = 300.0;  // см: корни идут под землёй
        static constexpr size_t MaxTracked = 32;
        std::vector<Tracked> tracked;

        struct LocalSpawn
        {
            SDK::UClass* cls = nullptr;
            double pos[3] = {};
            double time = 0;
        };

        // Враг, создавший актор: владелец (по цепочке) или зачинщик. 0 — не враг под синхронизацией
        uint16_t EnemyOf(SDK::AActor* actor, bool host) const;

        // Параметры появления (ExposeOnSpawn): у корней — IntendedTarget (за кем самонаводиться) и OffsetToTarget.
        // Без них копия у гостя летела без цели и никого не задевала. Ссылки на игроков и врагов — по id
        std::vector<EffectSpawnMsg::Param> ReadParams(SDK::AActor* actor) const;
        void WriteParams(SDK::AActor* actor, const std::vector<EffectSpawnMsg::Param>& params) const;

        SendFn send;
        const EnemySync& enemies;
        PlayerOfFn playerOf;
        PlayerActorFn playerActor;
        // Эффекты врагов под синхронизацией: хост — разосланные, гость — созданные по сообщениям хоста и своими копиями
        std::vector<std::pair<SDK::AActor*, int32_t>> synced;
        std::vector<LocalSpawn> recentLocal;                    // гость: созданные своими копиями врагов
        std::vector<std::pair<SDK::AActor*, int32_t>> cosmetic; // снаряды других игроков, для вида
        std::map<SDK::UClass*, int> logged;                     // сколько раз писали в лог о классе
    };
}
