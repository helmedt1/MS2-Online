#pragma once
// Союзники игрока — ИИ-персонажи, которых призывает его снаряжение (Гриша: шанс с удара). Такой союзник живёт только
// в мире своего игрока; другим его показывает копия без ИИ, которую ведут по снимкам владельца (как фантома игрока).
// Копия никого не бьёт и сама ударов не получает: урон союзника идёт как удар его владельца (Game::OnLocalHit).
// Только игровой поток.
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "Enemies.h"  // SendFn
#include "GameProtocol.h"
#include "Interp.h"

namespace SDK
{
    class AActor;
    class APawn;
    class ACharacter;
    class UAnimMontage;
}

namespace game
{
    class AllySync
    {
    public:
        // isPhantom — актор — фантом другого игрока (союзника, призванного «от имени» фантома, убираем: у владельца свой)
        AllySync(SendFn send, std::function<bool(const SDK::AActor*)> isPhantom) : send(std::move(send)), isPhantom(std::move(isPhantom)) {}

        // Каждый тик в мире игры: найти своих союзников и разослать, вести копии чужих
        void Tick(double now, SDK::APawn* own, uint8_t localId);
        void SendAll(uint8_t to, uint8_t localId);  // новому собеседнику — свои союзники

        void OnSpawn(const AllySpawnMsg& msg, double now);
        void OnState(const AllyStateMsg& msg, double now);
        void OnMontage(uint8_t owner, uint8_t id, const MontageEvent& event);
        void OnGone(uint8_t owner, uint8_t id);
        void OnLook(const AllyLookMsg& msg);
        void OwnerLeft(uint8_t owner);

        void WorldChanged();  // акторы прежнего мира уничтожены
        void Reset();         // конец сессии

        bool IsCopy(const SDK::AActor* actor) const;  // копия чужого союзника
        bool IsOwn(const SDK::AActor* actor) const;   // свой союзник (его удары по врагам — как свои)

    private:
        struct Own
        {
            SDK::ACharacter* actor = nullptr;
            int32_t index = -1;
            std::string cls;
            SDK::UAnimMontage* lastMontage = nullptr;
            float lastMontagePosition = 0;
            double foundAt = 0;
            int looksRead = 0;       // вид читаем трижды (сразу, через 1.5 и 3 с): призрачный материал проявляется постепенно
            bool lookSent = false;
            AllyLookMsg look;        // последний разосланный
        };

        struct Copy
        {
            AllySpawnMsg spawn;
            SDK::ACharacter* actor = nullptr;
            int32_t index = -1;
            Interp interp;
            double lastPos[3] = {};
            bool havePos = false;
            double nextSpawnTry = 0;
            int spawnTries = 0;
            MontageEvent pendingMontage;        // пришёл до создания копии
            unsigned long long pendingMontageTick = 0;
            AllyLookMsg look;                   // вид от владельца (материалы, наложение, аура)
            bool haveLook = false;
            std::vector<std::string> effects;   // системы Niagara, уже созданные на копии
        };

        void ScanOwn(double now, SDK::APawn* own, uint8_t localId);
        void SendOwnStates(double now, uint8_t localId);
        void CheckOwnMontages(double now, uint8_t localId);
        void SendOwnLooks(double now, uint8_t localId);
        void SendLook(const AllyLookMsg& look, uint8_t to);
        bool SpawnCopy(Copy& copy, SDK::APawn* own);
        void DestroyCopy(Copy& copy);

        SendFn send;
        std::function<bool(const SDK::AActor*)> isPhantom;
        std::map<uint8_t, Own> own;                           // id → свой союзник
        std::map<std::pair<uint8_t, uint8_t>, Copy> copies;   // (владелец, id) → копия
        uint8_t nextId = 1;
        double lastScan = 0, lastState = 0, lastMontageCheck = 0;
        int logs = 0;
    };
}
