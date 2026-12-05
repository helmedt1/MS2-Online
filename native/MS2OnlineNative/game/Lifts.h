#pragma once
// Лифты: у каждого игрока свой мир, и лифт, на котором уехал один, у другого оставался на месте — гость, перенесённый к хосту,
// падал в пустоту (тест 13.11). Здесь: лифт тронулся у одного — тот же лифт (имя актора одно на всех ПК) трогается у остальных.
// Все лифты игры (BP_Wooden_Elevator_Platform_01, BP_Circle_Wooden_Elevator, BP_FC_Elevator, BP_Grand_Elevator_02 …) — разные
// блупринты с общими функциями: GetLiftMovingBool(out IsLiftMoving), GetLiftStateBool(out Top), TriggerMovingActor(TopLevelLever).
// Запускают их по-разному (плита, кнопки, рычаг вызова), поэтому следим не за нажатием, а за состоянием «поехал».
// Только игровой поток.
#include <map>
#include <string>
#include <unordered_map>
#include <vector>
#include "Enemies.h"  // SendFn
#include "GameProtocol.h"

namespace SDK
{
    class AActor;
    class APawn;
    class ACharacter;
    class UObject;
    class UClass;
    class UFunction;
}

namespace game
{
    class LiftSync
    {
    public:
        explicit LiftSync(SendFn send) : send(std::move(send)) {}

        void Tick(double now, SDK::APawn* own);
        // Лифт тронулся у другого игрока; relay — хосту переслать остальным гостям (from — отправитель)
        void OnMove(const std::string& name, bool fromTop, double now);
        void WorldChanged();
        void Reset();

        // Положение на лифте: лифт у другого игрока трогается на 0.1–0.3 с позже, и фантом, ведомый по миру, висел над
        // платформой или под ней (тест 13.11). Персонаж стоит на компоненте лифта — id (хэш «лифт|компонент», один на всех ПК)
        // и смещение от этого компонента; 0 — не на лифте
        uint32_t BaseOf(SDK::ACharacter* character, float rel[3]);
        // Где у меня этот компонент лифта сейчас; false — не загружен
        bool BaseLocation(uint32_t id, double out[3], double now);

    private:
        struct Lift
        {
            SDK::AActor* actor = nullptr;
            int32_t index = -1;
            std::string name;
            bool moving = false, top = false, known = false;
            double remoteUntil = -1;  // запущен по сообщению — своё «поехал» не рассылать
        };
        struct Functions
        {
            SDK::UFunction* moving = nullptr;
            SDK::UFunction* state = nullptr;
            SDK::UFunction* trigger = nullptr;
            bool lift = false;
        };
        struct Pending
        {
            bool fromTop = false;
            double until = 0;
        };

        const Functions& FunctionsOf(SDK::UClass* cls);
        void Scan(SDK::APawn* own);
        bool Read(Lift& lift, bool& moving, bool& top);
        bool Start(Lift& lift, bool fromTop, double now);

        SendFn send;
        std::unordered_map<SDK::UClass*, Functions> classes;  // каждый встреченный класс — проверка имени один раз
        std::vector<Lift> lifts;
        std::map<std::string, Pending> pending;  // сообщение пришло, а лифт у нас ещё не загружен
        double lastScan = -100, lastPoll = 0;
        struct Base
        {
            SDK::UObject* component = nullptr;
            int32_t index = -1;
        };
        std::unordered_map<uint32_t, Base> bases;  // id компонента лифта → компонент в моём мире
        double lastBaseBuild = -100;
    };
}
