#pragma once
// Игровая часть мода: хук UObject::ProcessEvent → тик в игровом потоке, команды «ms2 …» от Lua,
// горячие клавиши, связь игры с сетевой сессией.
#include <cstdint>
#include <string>

namespace game
{
    // gameThreadId — поток, из которого можно трогать объекты UE (Lua грузит DLL через ExecuteInGameThread)
    bool Init(uintptr_t imageBase, unsigned long gameThreadId, const std::string& configPath);
    // Выход из игры: попрощаться с собеседниками
    void Shutdown();
}
