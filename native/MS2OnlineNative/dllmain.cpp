// MS2OnlineNative — нативная часть мода MS2Online (сетевой кооператив для Mortal Shell 2).
// Грузится Lua-модом UE4SS через package.loadlib в игровом потоке (ExecuteInGameThread): поток загрузки
// запоминается как игровой. Дальше всё работает из хука UObject::ProcessEvent (game\Game.cpp).
// Сеть — своя, в духе Souls: каждый игрок в своём мире, хост — авторитет, обмен через Steam P2P или UDP (net\).
#include <windows.h>
#include <string>
#include "MinHook.h"
#include "Log.h"
#include "game/Game.h"

#define MS2_VERSION "0.1.7-alpha-test12"  // менять при каждой выкладке (README, CHANGELOG, текст Nexus)

namespace
{
    void Init(HMODULE self)
    {
        // Закрепить DLL в процессе: её грузит Lua (package.loadlib), и при закрытии/перезапуске Lua-состояния UE4SS
        // она выгружалась, а хуки оставались в коде игры — вылет «MS2OnlineNative.dll_unloaded» (25.10.2026, 19:52)
        HMODULE pinned = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&Init), &pinned);
        // Путь — в Unicode: GetModuleFileNameA портил буквы не из системной кодировки, и лог не открывался (тестер 17.11)
        wchar_t path[MAX_PATH * 2];
        GetModuleFileNameW(self, path, MAX_PATH * 2);
        std::wstring dir(path, wcsrchr(path, L'\\'));  // ...\Mods\MS2Online\native
        // Две копии игры на одном ПК: вторая пишет в MS2OnlineNative_2.log (мьютекс живёт до конца процесса)
        CreateMutexW(nullptr, FALSE, L"MS2OnlineNative_FirstInstance");
        bool second = GetLastError() == ERROR_ALREADY_EXISTS;
        const wchar_t* fileName = second ? L"MS2OnlineNative_2.log" : L"MS2OnlineNative.log";
        std::wstring logPath = dir + L"\\" + fileName;
        const wchar_t* opened = LogOpenW(logPath.c_str(), fileName);
        if (opened[0] && logPath != opened)
        {
            char utf8[MAX_PATH * 3] = {};
            WideCharToMultiByte(CP_UTF8, 0, opened, -1, utf8, sizeof(utf8), nullptr, nullptr);
            Log("лог: рядом с модом записать нельзя — пишу сюда: %s", utf8);
        }

        auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        // Версия мода и метка сборки exe (TimeDateStamp из PE): по логу игрока видно, не вышел ли патч игры
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        Log("MS2Online %s загружен, база игры 0x%llX, сборка exe 0x%08X", MS2_VERSION, static_cast<unsigned long long>(base),
            static_cast<unsigned>(nt->FileHeader.TimeDateStamp));

        MH_STATUS status = MH_Initialize();
        if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED)
        {
            Log("MH_Initialize не удался");
            return;
        }
        // config.txt читается по «узкому» пути, как раньше; буквы не из системной кодировки — короткое имя 8.3, если оно есть
        std::wstring configW = dir.substr(0, dir.rfind(L'\\')) + L"\\config.txt";
        wchar_t shortPath[MAX_PATH * 2] = {};
        if (GetShortPathNameW(configW.c_str(), shortPath, MAX_PATH * 2)) configW = shortPath;
        char configA[MAX_PATH * 2] = {};
        WideCharToMultiByte(CP_ACP, 0, configW.c_str(), -1, configA, sizeof(configA), nullptr, nullptr);
        game::Init(base, GetCurrentThreadId(), configA);
    }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(module);
        Init(module);
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        game::Shutdown();  // DLL закреплена — сюда попадаем только при выходе из игры
    }
    return TRUE;
}
