#pragma once
// Враги (ASpartaAICharacter с ASpartaAIController). Как в Souls, хозяин врагов — хост:
// - хост находит враждебных ИИ-персонажей, раздаёт им id и рассылает гостям ключ (класс + точка появления),
//   затем ~10 раз в секунду — положение/скорость/здоровье врагов рядом с игроками, и монтажи (атаки);
// - гость находит у себя того же врага по ключу (имена акторов на двух ПК разные — номера объектов, а ИИ-контроллер
//   остаётся в точке появления и совпадает), выключает ему ИИ и ведёт его по снимкам хоста, как фантома.
// Урон (удары врагов хоста по фантому гостя и удары гостя по врагам) — следующая фаза. Только игровой поток.
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <vector>
#include "Audit.h"
#include "GameProtocol.h"
#include "Interp.h"

namespace SDK
{
    class UObject;
    class AActor;
    class APawn;
    class ASpartaAICharacter;
    class UAnimMontage;
}

namespace game
{
    // Ctrl+F3 / «ms2 enemies»: враги в радиусе вокруг своего персонажа — имя, класс, расстояние, здоровье, контроллер
    void DumpEnemies(SDK::APawn* own, double radiusMeters);
    // Автотест: ближайший живой видимый враг; distance — см. Перебор акторов: звать не чаще раза в полсекунды
    SDK::ASpartaAICharacter* NearestHostileEnemy(SDK::APawn* own, double& distance);

    // Отправить игровое сообщение: to = InvalidId — всем собеседникам
    using SendFn = std::function<void(GameMsg type, const net::ByteWriter& payload, bool reliable, uint8_t to)>;

    inline constexpr const char* TarGolemDeathHandler =
        "BndEvt__BP_TarGolem_BPC_BossAI_K2Node_ComponentBoundEvent_1_OnBossDeath__DelegateSignature";

    class EnemySync
    {
    public:
        explicit EnemySync(SendFn send) : send(std::move(send)) {}

        // --- хост ---
        // players — где игроки (свой персонаж и фантомы в этом мире): состояние шлём только для врагов рядом с ними
        // targets — кого враги могут выбирать целью: свой персонаж и фантомы живых гостей
        void HostTick(double now, SDK::APawn* own, const std::vector<std::array<double, 3>>& players,
            const std::vector<SDK::AActor*>& targets);
        void SendAllInfos(uint8_t to);  // новому гостю — ключи всех известных врагов
        bool ObserveTarGolemDeath(SDK::UObject* actor);
        void HostCheckTarGolemDeath(double now);
        void HostGuestHitApplied(uint8_t guest);  // удар гостя применён: следующие снимки его подтверждают

        // --- гость ---
        void OnInfo(const EnemyInfoMsg& info);
        void OnState(const EnemyStateMsg& state, double now);
        void ClientHitSent(uint8_t ownId, double now);  // свой удар по копии ушёл хосту
        void ResetHitCounters();  // начало сессии (Reset не подходит: гость зовёт его и при смене мира у хоста, а счёт идёт дальше)
        void OnMontage(uint16_t id, const MontageEvent& event);
        void OnIdle(uint16_t id, const std::string& path);
        void OnGone(uint16_t id);
        void OnDead(const EnemyInfoMsg& key);
        void OnAudit(net::ByteReader& payload);
        void SetAuditFault(bool fault) { auditFault = fault; }
        // Автотест «aggro» (хост): цель врагов — targets[mode] (0 свой персонаж, 1 фантом), -1 — как обычно. Смена режима
        // пишет в лог итог прошлой фазы: сколько враг провёл рядом, двигался, начал монтажей, попал
        void SetAggroTest(int mode, const std::string& label);
        void AggroNoteHit(bool onOwn);
        // Из хука ProcessEvent после вызова: проверка BTD_* (PerformConditionCheckAI) или запуск способности (K2_ActivateAbility)
        void AggroNoteCall(SDK::UObject* object, bool isDecorator, void* params);
        void ClientTick(double now, SDK::APawn* own);

        // Смена мира. Хост: забыть врагов и сказать гостям (EnemyReset). Гость: только отпустить своих врагов —
        // ключи хоста остаются (гость получает их ещё в главном меню, до загрузки мира)
        void HostWorldChanged();
        void ClientWorldChanged();
        void Rested();  // общий отдых у костра: враги возрождаются — забыть убитых до него (хост и гость)
        // Конец сессии: врагам гостя вернуть ИИ, всё забыть
        void Reset();

        // Враг ↔ id (0 — не найден / не синхронизируется). Хост — свои настоящие враги, гость — копии под управлением
        uint16_t HostIdOf(const SDK::AActor* actor) const;
        // Хост: враг рядом с гостем (повешен тег «не убирать», HostKeepNearPhantoms)
        bool HostKeptNearPhantom(const SDK::AActor* actor) const;
        SDK::ASpartaAICharacter* HostActorOf(uint16_t id) const;
        uint16_t ClientIdOf(const SDK::AActor* actor) const;
        SDK::ASpartaAICharacter* ClientActorOf(uint16_t id) const;
        void PrintStatus() const;
        // Гость добивает врага: у хоста — монтаж жертвы, а смерть от удара ждёт его конца
        void HostStartRiposte(uint16_t id, const MontageEvent& event, SDK::AActor* phantom, double now);
        bool HostIsRiposting(uint16_t id) const;
        void HostDeferKill(uint16_t id);
        // Гость: точки появления ключей хоста, у которых своего врага нет (враг хоста был бы невидимкой)
        std::vector<std::array<double, 3>> ClientFreeKeys() const;
        // Гость: пока у меня идёт кат-сцена, спавнеры не запускать — сцена сама убирает и ставит врагов (16.11: в сцене поражения
        // от TarGolem копия босса пропала, мод запустил спавнер, новый босс спрятан, а его полоска здоровья осталась на экране)
        void SetSpawnersPaused(bool paused) { spawnersPaused = paused; }
        // Гость: какое оружие копии врага скрыто у хоста (камень громилы игра показывает способностью — у копии их нет)
        void OnWeapons(uint16_t id, uint32_t hiddenMask);
        // Гость: последний враг, которого я добивал, и когда (удары по его копии в монтаже жертвы не пускаем только 8 с)
        uint16_t lastOwnRiposteId = 0;
        double lastOwnRiposteAt = -100;

    private:
        bool spawnersPaused = false;
        struct HostEnemy
        {
            SDK::ASpartaAICharacter* actor = nullptr;
            int32_t index = -1;
            EnemyInfoMsg info;
            bool inRange = false;
            bool dead = false;
            bool trackedLiveGolem = false, golemEventSeen = false;
            double golemEventDue = -1;
            SDK::UAnimMontage* lastMontage = nullptr;
            float lastMontagePosition = 0;
            double lastMontageTime = 0;
            double lastMontageJump = 0;
            SDK::UObject* lastIdle = nullptr;
            double lastWeaponCheck = -1;          // видимость оружия (камень громилы): проверка раз в 0.5 с
            uint32_t weaponHiddenMask = 0xFFFFFFFFu;  // бит i — оружие i скрыто; всё единицы — ещё не слали
            SDK::AActor* lastTarget = nullptr;
            SDK::AActor* overrideTarget = nullptr;
            double overrideAt = 0;
            bool noDespawn = false;  // повешен AI.Options.DisableLeashAndDespawn: рядом другой игрок (HostKeepNearPhantoms)
            bool riposte = false, deferKill = false;
            double riposteAt = 0;
            float healthScale = 1.0f;  // во сколько раз поднято здоровье (CoopEnemyHealth, пока есть гость)
            // Разведка (10.11, «враги дёргаются»): рассылки монтажа за последние 2 с и их причины
            double burstStart = 0, burstLogged = -100;
            int burstSends = 0, burstNew = 0, burstRestart = 0, burstJump = 0, burstEmpty = 0;
            std::vector<std::string> burstTrail;
        };

        struct AggroStats
        {
            int samples = 0, onTarget = 0, moving = 0, inMontage = 0, hitsOwn = 0, hitsPhantom = 0, ticketFails = 0;
            int targetChecks = 0, targetInvisible = 0, targetDeath = 0;  // теги цели, при которых BT_Base ждёт
            double lastTargetTags = 0;
            double distance = 0;
            std::map<std::string, int> montages;
            std::map<std::string, std::pair<int, int>> decorators;  // «класс врага / проверка» → прошла, не прошла
            std::map<std::string, int> abilities;
            struct PerClass
            {
                int samples = 0, within200 = 0, within400 = 0, within500 = 0, fightTarget = 0;
                // Зона 2–5 м: распределение расстояния и что враг в ней делает
                int zone = 0, bin23 = 0, bin34 = 0, bin45 = 0, zoneMoving = 0, zoneMontage = 0, facing = 0;
                int moveStatus[4] = {};  // EPathFollowingStatus: Idle, Waiting, Paused, Moving
                double angle = 0;
                std::map<std::string, int> tasks;  // активная задача дерева
            };
            std::map<std::string, PerClass> classes;
        };
        AggroStats aggro;
        int aggroMode = -1;
        std::string aggroLabel;
        SDK::AActor* aggroTarget = nullptr;
        void HostHoldTargets(double now, const std::vector<SDK::AActor*>& targets);
        void HostKeepNearPhantoms(double now, SDK::APawn* own, const std::vector<std::array<double, 3>>& players);
        void NoteMontageBurst(HostEnemy& enemy, double now, SDK::UAnimMontage* montage, float position, float rate, bool changed, bool restarted, bool jumped);
        void HostFinishRipostes(double now);
        void ClientSendRiposte(double now, SDK::APawn* own);
        SDK::UAnimMontage* ownRiposteMontage = nullptr;
        double ownRiposteStart = 0;
        bool riposteSent = false;
        double lastTargetHold = 0;
        double lastKeepNear = 0;
        std::array<double, 3> lastOwn{};  // для разведки «частый монтаж» (обновляется в HostKeepNearPhantoms)
        std::vector<std::array<double, 3>> lastPlayers;
        double lastTicketCheck = 0;
        int clientMontageLogs = 0;
        double lastTargetCheck = 0;
        int targetLogs = 0;
        double lastUnmatchedLog = 0;
        static constexpr double StaleMontageDelay = 0.5;  // с: события монтажей могли быть ещё в пути
        static constexpr float MontageJumpTolerance = 0.25f;  // с: положение монтажа ушло дальше — смена секции
        static constexpr double MontageJumpMinInterval = 0.5;  // с: чаще секции не меняются

        struct ClientEnemy
        {
            EnemyInfoMsg info;
            SDK::ASpartaAICharacter* actor = nullptr;  // свой враг под управлением хоста (nullptr — ещё не найден)
            int32_t index = -1;
            Interp interp;
            std::deque<MontageEvent> montages;
            double noMontageSince = -1;  // с какого момента у хоста нет монтажа (-1 — есть или неизвестно)
            double lastPos[3] = {};
            bool havePos = false;
            float health = -1;  // последнее здоровье от хоста (-1 — не приходило)
            float ownMaxHealth = -1;  // максимум здоровья своего врага до копии (вернуть в Release)
            // Последнее событие монтажа от хоста — и пока копии нет: зацикленная поза (культист молится) начиналась раньше, чем
            // гость находил копию, и терялась до следующей смены монтажа (автотест 13.11). catchUp — догнать при взятии копии
            MontageEvent lastEvent;
            bool haveLastEvent = false, catchUp = false;
            uint8_t death = 0;
            bool killed = false; // умер у хоста (смерть у нас — в момент deathAt)
            double deathAt = -1; // часы хоста, с: когда запустить смерть у нас (сразу за ней — монтаж смерти хоста)
            bool deathStarted = false;
            bool surfaced = false;    // враг вышел из-под земли: эффекты подземного состояния на копии сняты
            bool corpseHeld = false;  // поза трупа закреплена: монтаж смерти на паузе
            SDK::UAnimMontage* deathMontage = nullptr;  // монтаж смерти и докуда он дошёл
            float deathPosition = 0;
            std::string idlePath;  // поза покоя от хоста: применить, когда появится своя копия
            std::string lastMontagePath;  // последний монтаж от хоста (сверка: хост шлёт только хеш имени)
            uint32_t lastStateTime = 0;
            double lastStateAt = -100;  // свои часы: когда пришёл последний снимок
            double missingSince = -1;   // с какого момента враг рядом с нами, а копии нет
            double localReactionSince = -1;
            uint32_t weaponHiddenMask = 0;   // от хоста: какое оружие копии скрыто
            bool haveWeaponMask = false;  // с какого момента копия в своей лёгкой реакции, а хост шлёт другое
            bool copySpawned = false;   // копию пришлось создать самим (враг хоста без спавнера — вызванный другим врагом)
            double spawnerTriggeredAt = -100;  // когда запускали свой спавнер этого врага
            int spawnerTries = 0;
            double spawnedSeenAt = -1;         // когда спавнер впервые показал этого врага (ждём конца настройки)
            bool spawnActivated = false;       // враг спавнера долго не готов — его движение уже включали (ActivateEnemyMovement)
            bool spawnStuckLogged = false;     // состояние спавнера через 30 с без готовности — уже в логе
            bool spawnerReported = false;      // спавнер не дал врага — написано в лог
            double missingSpawnerSince = -1;   // с какого момента спавнер отказывает
            AuditEntry audit;      // снимок сверки: сравнить, когда копия покажет этот момент хоста
            double auditTime = -1; // часы хоста, с; -1 — снимка нет
        };

        void HostSendAudit(double now);
        void ClientCheckAudit(uint16_t id, ClientEnemy& enemy, SDK::APawn* own);
        void ClientAuditReport(uint16_t id, const std::string& cls, const AuditEntry& host, const AuditLocal& local, SDK::APawn* own);
        void ClientAuditSummary(double now);
        AuditTracker auditTracker;
        bool auditFault = false;
        double lastAudit = 0, lastAuditSummary = 0;
        int auditChecked = 0, auditDiffering = 0, auditMissing = 0, auditLogs = 0, healthRaiseLogs = 0, staleStateLogs = 0, healthHeldLogs = 0;
        // Подтверждение ударов гостя (см. EnemyStateMsg::guestHits)
        uint8_t hostGuestHits[net::MaxPlayers - 1] = {};  // хост: применено ударов каждого гостя
        uint8_t ownHitsSent = 0;                          // гость: отправлено своих ударов
        uint8_t ownId = net::InvalidId;
        double ownHitAt = -100;
        static constexpr double OwnHitAckTimeout = 2.0;   // с: счёт разошёлся или сеть встала — снова верим снимкам
        uint16_t auditHostTotal = 0;

        void HostScan(SDK::APawn* own);
        void HostSendStates(double now, const std::vector<std::array<double, 3>>& players);
        void HostCheckMontages(double now);
        void HostKeepAnimating(double now);
        int animFixTick = 0, animFixPause = 0, animFixSkeleton = 0, animFixLogs = 0;
        double lastAnimFixLog = 0;
        double lastBudgetSet = 0;
        bool budgetOff = false;  // хост выключил бюджет анимации движка (есть гость)
    public:
        // Сессия кончилась: вернуть бюджет анимации (Reset зовётся и без своего персонажа)
        void RestoreAnimationBudget(SDK::UObject* context);
        // Сложность вдвоём (config.txt хоста): здоровье врагов в процентах и прибавка билетов атаки на каждого игрока
        void SetCoopTuning(int healthPercent, int extraTickets);
        // Сессия кончилась: вернуть врагам здоровье, игрокам — билеты
        void RestoreCoopTuning(SDK::UObject* context);
    private:
        void HostCoopTune(SDK::APawn* own, const std::vector<SDK::AActor*>& targets, bool coop);
        int coopHealthPercent = 150, coopTickets = 1;
        double lastCoopTune = 0;
        std::vector<std::pair<SDK::AActor*, int32_t>> ticketBoosted;  // кому прибавлены билеты (актор + индекс)
        void ClientMatch(SDK::APawn* own);
        void TakeControl(ClientEnemy& enemy, SDK::ASpartaAICharacter* actor);
        void ClientPairMissing(uint16_t id, ClientEnemy& enemy, double now, SDK::APawn* own);
        void MarkSurfaced(uint16_t id, ClientEnemy& enemy);
        void ClientRequestSpawners(double now, SDK::APawn* own);
        void ActivatePendingEnemies(double now, SDK::APawn* own);
        std::map<SDK::UObject*, double> pendingSince;  // спавнер → когда заметили ждущего врага; < 0 — уже активировали
        double lastPendingCheck = 0;
        double lastSpawnerRequest = 0;
        int missingCopyLogs = 0;
        void Release(ClientEnemy& enemy);
        // driven — враг под управлением хоста (остаётся им до конца: падает там же, где у хоста)
        void Kill(SDK::ASpartaAICharacter* actor, bool driven);
        void Send(GameMsg type, const net::ByteWriter& w, bool reliable, uint8_t to = net::InvalidId) const
        {
            send(type, w, reliable, to);
        }

        SendFn send;
        std::vector<HostEnemy> hostEnemies;
        std::vector<EnemyInfoMsg> deadKeys;  // хост: убитые в этом мире; гость: убитые у хоста (найти и убить у себя)
        std::vector<std::array<double, 3>> scanPlayers;  // хост: где игроки на момент последнего обхода (для лога выгрузки)
        std::vector<std::pair<SDK::ASpartaAICharacter*, int32_t>> killedLocal;  // гость: кому уже послали Event.Death
        // гость: свои враги без пары у хоста — ИИ остановлен (иначе они бьют гостя сами), пока не придёт ключ
        std::vector<std::pair<SDK::ASpartaAICharacter*, int32_t>> frozen;
        uint16_t nextId = 1;
        double lastScan = -100, lastStates = 0, lastMontageCheck = 0;
        std::map<uint16_t, ClientEnemy> clientEnemies;
        double lastMatch = -100;
        size_t unmatchedLocal = 0;  // свои враги, которых нет у хоста (для статуса)
    };
}
