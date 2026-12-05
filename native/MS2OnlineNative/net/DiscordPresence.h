#pragma once
// Статус в профиле Discord (Rich Presence) без SDK Discord: локальный канал \\.\pipe\discord-ipc-N запущенного клиента,
// рукопожатие с Application ID и команда SET_ACTIVITY (JSON). Работает в своём потоке: игровой поток только задаёт,
// что показывать. Нет Discord — тихо ничего не делает и раз в 30 с пробует снова
#include <cstdint>
#include <string>

namespace net::discord
{
    struct Activity
    {
        std::string details;     // первая строка: «Co-op — host» и т. п.
        std::string state;       // вторая строка: «Party 2/4», «Spectating»
        int64_t startUnix = 0;   // с какого момента идёт таймер (0 — без таймера)
        int partySize = 0, partyMax = 0;  // 0 — не показывать
        // Подписи картинки и кнопок (на языке надписей)
        std::string largeText = "MS2Online - online co-op mod";
        std::string modButton = "Get the co-op mod", discordButton = "Join our Discord";
    };

    // Запустить поток (один раз). applicationId — Application ID приложения Discord
    void Start(const std::string& applicationId);
    // Что показывать; одинаковое повторно не отправляется
    void Set(const Activity& activity);
    // Убрать статус и закрыть канал (при выходе из игры)
    void Stop();
}
