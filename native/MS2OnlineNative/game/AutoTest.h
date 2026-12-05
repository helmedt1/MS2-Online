#pragma once
// Автотест без человека. Включается только параметром запуска -ms2auto=host|guest (запуск — tools\autotest.ps1), при обычной игре
// не работает. Из главного меню: создать сессию или подключиться, «Продолжить», подойти к врагу и бить его через обычный ввод игры.
// Что получилось — в логе, строки «автотест:». Только игровой поток.
#include <cstddef>
#include <functional>
#include <string>

namespace SDK
{
    class APawn;
    class AActor;
}

namespace game
{
    enum class AutoRole { None, Host, Guest };
    AutoRole AutoTestRole();

    struct AutoContext
    {
        double now = 0;
        SDK::APawn* pawn = nullptr;
        bool sessionActive = false;
        size_t players = 0;
        std::function<void(const std::string&)> command;  // «ms2 …»
        std::function<void(int, const std::string&)> setAggro;  // EnemySync::SetAggroTest
        SDK::AActor* pvpTarget = nullptr;  // -ms2scenario=pvp: фантом враждебного игрока (гость-захватчик бьёт хоста)
        bool pvpLocked = false;            // меня парировали / оглушили / добивают — не нажимать атаку (живой игрок в анимации)
    };

    void AutoTestTick(const AutoContext& context);
}
