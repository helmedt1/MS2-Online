#pragma once
// Фантом другого игрока в своём мире. Класс — призываемая оболочка BP_Shell_Summon_C (SpartaCharacter с анимацией
// ABP_Player, как у игрока): анимация игрока работает только с персонажем Sparta. ИИ-контроллер не создаётся.
// Если класс не загрузился — простой ACharacter (только стойка). Меш — тот, что прислал игрок.
// Движение — интерполяция по снимкам PlayerState с задержкой; действия (атаки, перекаты...) — монтажи анимации,
// проигрываются в тот же момент по часам отправителя. Коллизия включена (по ней в фантома попадают враги).
// Только игровой поток.
#include <deque>
#include <functional>
#include <set>
#include <string>
#include "GameProtocol.h"
#include "Interp.h"

namespace SDK
{
    class UObject;
    class AActor;
    class APawn;
    class ACharacter;
    class UClass;
    class UWorld;
}

namespace game
{
    // Разведка анимации остановки: как только у персонажа пропало ускорение при ненулевой скорости — секунду пишем в лог,
    // что видит слой локомоции (свой персонаж и фантом — сравнить)
    struct StopTrace
    {
        bool wasMoving = false;
        double until = -1, lastLog = 0, start = 0, lastRun = 0;
        int count = 0, runCount = 0;
    };
    void TraceStop(SDK::ACharacter* character, const char* who, StopTrace& trace, double now);
    // Походка из слоя анимации своего персонажа — для фантома у других игроков
    uint8_t LocomotionFlags(SDK::ACharacter* character);

    class Puppet
    {
    public:
        ~Puppet();

        // Снимок положения (time — часы отправителя, мс; now — свои, с)
        void AddSnapshot(const PlayerState& state, double now);
        // Где у меня компонент лифта (LiftSync::BaseLocation) — по высоте фантом стоит на своей платформе, а не по миру
        static std::function<bool(uint32_t id, double out[3])> LiftBase;
        void AddMontage(const MontageEvent& event);
        void AddCue(CueKind kind, const std::string& tag);
        // Профиль другого игрока (облик, слои анимации, оружие). Пока он не пришёл, фантом не создаётся
        void SetAppearance(const AppearanceInfo& info);
        // Создать при необходимости и передвинуть. ownPawn — образец (меш по умолчанию, капсула)
        void Update(SDK::APawn* ownPawn, double now);
        void Destroy();
        bool IsSpawned();
        SDK::ACharacter* Actor() { return IsSpawned() ? actor : nullptr; }
        // Здоровье фантома — огромное: удары врагов по нему получает настоящий персонаж игрока, фантом не умирает
        void RestoreHealth();
        // Призрачный вид (0.1.7): помощник — союзный, захватчик — враждебный; напарник — обычный
        enum class Ghost : uint8_t { None, Ally, Hostile };
        void SetGhost(Ghost mode) { if (mode != ghost) { ghost = mode; ghostApplied = false; } }
        // PvP (0.1.7): фантом — враг этого игрока (захватчик для хоста и союзников, они — для захватчика). Ставить до появления
        static constexpr const char* EnemyTeam = "Team.Hostile.Default";
        void SetEnemy(bool value) { enemy = value; }
        bool IsEnemy() const { return enemy; }
        // Фигура знака помощника (0.1.7): стоит в стойке с оружием, без коллизии, враги её не видят, мир вокруг не грузит. Ставить до появления
        void SetStatue(bool value) { statue = value; }
        static float StatueOpacity;  // непрозрачность фигуры знака (config SignOpacity, 0.4 — «60 % прозрачности»)
        // Затухание фигуры по расстоянию (20.11: «до 15 м такой, какой есть, дальше затухает»): 0..1
        void SetStatueFade(float fade) { statueFade = fade; }

    private:
        bool Spawn(SDK::APawn* ownPawn);
        void ApplyAppearance();
        // Материалы слотов — как у игрока (скин). Вызывается и раз в секунду: логика призыва может поменять их сама
        void ApplyMaterials(bool logAll);
        // Истинная форма: сброс данных эффекта отрыва оболочки на меше (размазанный фантом после выбивания)
        void ResetShellDetachData(const char* when);
        int detachLogs = 0;
        double lastMaterialCheck = 0;
        Ghost ghost = Ghost::None;
        bool ghostApplied = false;
        bool enemy = false;
        bool statue = false;
        // Плавное появление (20.11: «мгновенно материализуются»): первые FadeInTime секунд — призрак игры, проявляющийся из ничего;
        // потом — обычный вид. Материалы одежды и оружия до покраски запоминаются и возвращаются
        static constexpr double FadeInTime = 1.5;
        bool fading = false;
        double fadeStart = 0, lastFadePaint = 0;
        SDK::UObject* fadeMaterial = nullptr;
        int32_t fadeMaterialIndex = -1;
        struct SavedMaterials
        {
            SDK::UObject* component = nullptr;
            int32_t index = -1;
            std::vector<SDK::UObject*> materials;
        };
        std::vector<SavedMaterials> fadeSaved;
        void TickFadeIn(double now);
        SDK::UObject* statueMaterial = nullptr;
        int32_t statueMaterialIndex = -1;
        float statueOpacityApplied = -1.0f;
        float statueFade = 1.0f;  // 1 — видна полностью (до 15 м), 0 — не видна (30 м)
        int statueLogs = 0;
        double lastStatuePaint = 0;
        bool collisionMatched = false, targetableAdded = false;
        double lastCollisionMatch = 0;
        double ghostSince = 0, lastHostileCheck = 0;
        int hostileSteps = 0;
        SDK::UObject* hostileMaterial = nullptr;  // свой красный материал призрака (MakeHostileGhostMaterial)
        int32_t hostileMaterialIndex = -1;
        // Игровой актор-источник загрузки мира на фантоме (компонент движка игра не учитывала, 08.11) и проверка загрузки вокруг
        SDK::AActor* streamingActor = nullptr;
        int32_t streamingIndex = -1;
        double lastStreamingCheck = 0;
        int streamingLogs = 0;
        int materialLogs = 0, invisibilityLogs = 0, attachableLogs = 0, movementFixLogs = 0, foleyLogs = 0;
        // Одежда и маски — как у игрока; компонент фантома при появлении грузит их из своего, чужого сохранения — снимаем
        void ApplyAttachables();
        void ApplyWeapons(bool respawn);
        void FixLocomotionLayer();
        void ApplyGait();
        std::set<std::string> activeCues;  // длительные эффекты игрока: вернуть, если фантом создан заново
        float remoteMaxSpeed = 0;
        uint8_t remoteGait = 0;
        uint32_t liftId = 0;    // последний снимок: на каком лифте стоит игрок
        float liftRel[3] = {};
        bool liftLogged = false;
        void ApplyMontages(double renderTime);
        // Игроки не проходят сквозь друг друга: у капсулы призыва профиль ShellSummonCapsule (канал игрока не
        // блокирует), у капсулы игрока PlayerCapsule — канал призыва тоже. Обоим ставим Block друг на друга;
        // своей капсуле — вернуть как было при удалении фантома
        void BlockOwnPawn(SDK::APawn* ownPawn, double now);
        // Прицел и захват цели не должны брать фантома: у призыва есть USpartaTargetableComponent — убираем
        void RemoveTargetable(SDK::ACharacter* own);
        void UnblockOwnPawn();

        SDK::ACharacter* actor = nullptr;
        int32_t actorIndex = -1;           // индекс в GObjects: проверка, что объект ещё жив
        SDK::UWorld* actorWorld = nullptr; // мир сменился — актор уничтожен вместе с ним
        Interp interp;
        std::deque<MontageEvent> montages; // ждут своего момента
        AppearanceInfo appearance;
        bool haveAppearance = false;
        bool appearanceDirty = false;
        unsigned long long layerWaitSince = 0;  // смена слоёв ждёт конца монтажа фантома (GetTickCount64, мс; 0 — не ждём)
        AppearanceInfo applied;            // что уже применено к актору (меняем только отличия)
        bool haveApplied = false;
        std::vector<std::pair<SDK::UClass*, int32_t>> linkedLayers;  // подключённые слои: отключить при смене
        double lastPos[3] = {};            // где фантом стоял в прошлом кадре
        bool havePos = false;
        SDK::ACharacter* blockedOwn = nullptr;  // своя пешка, которой поставлен Block на фантома
        int32_t blockedOwnIndex = -1;
        uint8_t blockedChannel = 0;        // канал объекта капсулы фантома
        uint8_t ownPreviousResponse = 0;   // ответ своей капсулы на этот канал до нас
        double lastCollisionCheck = 0;
    };
}
