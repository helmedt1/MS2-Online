#include "Game.h"
#include <windows.h>
#ifdef DrawText
#undef DrawText  // windows.h: иначе AHUD::DrawText из SDK становится DrawTextA
#endif
#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <tuple>
#include "MinHook.h"
#include "../net/DiscordPresence.h"
#include <ctime>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Engine_parameters.hpp"
#include "Sparta_classes.hpp"
#include "GameplayAbilities_classes.hpp"
#include "CameraState_Sparta_Master_parameters.hpp"
#include "BP_Spawner_Proximity_classes.hpp"
#include "BP_Spawner_Proximity_parameters.hpp"
#include "AIModule_parameters.hpp"
#pragma warning(pop)
#include "../Config.h"
#include "AutoTest.h"
#include "../Log.h"
#include "../net/Session.h"
#include "../net/SimTransport.h"
#include "../net/SteamLobby.h"
#include "../net/SteamTransport.h"
#include "../net/UdpTransport.h"
#include "GameProtocol.h"
#include "Lifts.h"
#include "Effects.h"
#include "Allies.h"
#include "Enemies.h"
#include "Hits.h"
#include "Puppet.h"
#include "Roles.h"
#include "Unreal.h"

using namespace SDK;

namespace game
{
    extern bool PuppetAnimation;
    extern std::string PuppetClassPath;

    namespace
    {
        constexpr double TickInterval = 1.0 / 120;  // ProcessEvent зовётся много раз за кадр — тик не чаще этого
        constexpr double StateInterval = 1.0 / 15;  // как часто рассылать своё положение
        constexpr double DodgeVetoWindow = 1.0;     // с после своего рывка: пришедший удар мог быть рассчитан по отставшему фантому
        constexpr double DodgeVetoDistance = 400.0; // см от копии врага: дальше удар в мире гостя уже не достал бы
        constexpr double ReportInterval = 5.0;      // как часто писать в лог положение других игроков
        constexpr double TeleportSettle = 2.0;      // мир только загрузился — дать персонажу появиться перед телепортом
        constexpr double AllyPanelHideDistance = 3000.0;  // см: виден на экране ближе — строка панели не нужна
        constexpr double TeleportDistance = 250.0;  // на каком расстоянии от хоста встаёт гость (см)
        constexpr double GroundWaitTimeout = 20.0;  // сколько ждать подгрузки земли у хоста (потом — назад, на прежнее место)
        constexpr double NoGroundMessageTime = 6.0;
        constexpr const char* NoGroundText = "Can't reach the host there (that area isn't loaded in your world). Get closer and try again.";
        constexpr const char* MainMenuWorld = "L_MainMenu";
        constexpr double AppearanceCheckInterval = 0.5;  // как часто проверять облик и оружие (смена оружия в руках)
        constexpr double AppearanceSettle = 1.0;         // внешность рассылается, только простояв столько (не мигания в бою)

        using ProcessEventFn = void(__fastcall*)(UObject* object, UFunction* function, void* params);
        ProcessEventFn ProcessEventOrig = nullptr;

        DWORD GameThreadId = 0;
        bool InTick = false;
        bool Disabled = false;  // после исключения в тике мод выключается, игра продолжает работать
        UFunction* ExecConsoleFn = nullptr;
        // Акторы, начавшие игру (ReceiveBeginPlay) с прошлого тика — эффекты способностей врагов (game\Effects).
        // Собираются только в сессии
        int32_t BeginPlayName = -1;
        // Отдых у костра: всё начинает это событие BP_LandingAreaBase_C (меню, сохранение, SessionReset → враги
        // возрождаются). В сессии откладывается, пока у костра не нажмут все (Online::InterceptRest)
        constexpr const char* RestEventFunction =
            "BndEvt__BP_LandingAreaBase_BPC_IH_LandingArea_Menu_K2Node_ComponentBoundEvent_4_OnInteraction__DelegateSignature";
        constexpr double RestCancelDistance = 600.0;  // отошёл от костра дальше (см) — ожидание отдыха отменяется
        constexpr const char* RestWaitText = "Waiting for other players at the campfire…";  // config.txt RestWaitText
        // Меню костра у гостя: выход и переносы ведёт хост (config.txt CampLeaveText, CampTravelText)
        constexpr uint8_t LandingConfirmInput = 13;  // EInterfaceInput «подтвердить»: HandleConfirmation меню костра проверяет Input == 13
        constexpr const char* CampLeaveText = "Waiting for the host to leave the campfire";
        constexpr const char* CampTravelText = "Co-op: the host chooses where to travel - you will follow";
        constexpr const char* CampHostLeftText = "The host left the campfire - you will leave when you close this menu";
        int32_t RestEventName = -1;
        int32_t InteractStartName = -1;  // BP_Interaction_C.OnInteractStart — двери, ворота, рычаги
        const char* volatile TickStage = nullptr;  // шаг тика — в лог при исключении (LogException)
        int32_t SpartaApplyHitName = -1;  // удар по разрушаемому предмету (BP_VFX_Breakable.SpartaApplyHit)
    int32_t MenuConfirmName = -1, MenuCloseName = -1;  // WBP_CoopMenu_C.HandleConfirmation / OnMenuClose — меню F2
    int32_t NavClickName = -1, NavHoverName = -1;
    int32_t OptionLeftName = -1, OptionRightName = -1, SliderLeftName = -1, SliderRightName = -1;  // стрелки WBP_NB_Option / WBP_NB_Option_Slider  // WBP_NavigationButton: клик и наведение мыши (UButton OnClicked / OnHovered)
    int32_t MenuNavConfirmName = -1, MenuBackName = -1;  // события списка (выбор) и слушателя ввода («назад») окна WBP_CoopMenu
    const char* MenuNavConfirmFunction = "BndEvt__WBP_MGT_SaveSlots_BP_VB_Slots_K2Node_ComponentBoundEvent_5_OnNavigableConfirmed__DelegateSignature";
    const char* MenuBackFunction = "BndEvt__WBP_SaveGameMenu_IL_SaveMenu_K2Node_ComponentBoundEvent_0_OnBackInputTriggered__DelegateSignature";
    int32_t TarGolemDeathName = -1;
    int32_t SkipEventName = -1;      // BP_CinematicPlayer.OnSkipEvent — игрок дожал «пропустить» кат-сцену  // удар по разрушаемому предмету (BP_VFX_Breakable.SpartaApplyHit)
    int32_t InteractInputName = -1;  // BP_Interaction_C.OnInputEvent_Completed — кнопка взаимодействия дожата (видно хуку)
    int32_t BossDefeatedName = -1;   // событие BossDefeated (BP_DeathManager, BP_LandingArea_Boss, BP_TarArena…) — помощники уходят
        int32_t BeaconEnterName = -1;    // GA_Traversal_EnterBeacon.OnBeaconEnterNotify — вход в светоч
        // Меню костра (v37, Online::OnLandingConfirm и др.): подтверждение пункта, «назад», начало закрытия меню
        constexpr const char* LandingConfirmFunction =
            "BndEvt__WBP_MGT_LandingArea_VerticalBox_Menu_Options_K2Node_ComponentBoundEvent_8_OnNavigableConfirmed__DelegateSignature";
        constexpr const char* LandingBackFunction =
            "BndEvt__WBP_MGT_LandingArea_WBP_IL_Menu_LandingArea_K2Node_ComponentBoundEvent_3_OnBackInputTriggered__DelegateSignature";
        int32_t LandingConfirmName = -1, LandingBackName = -1, LandingCloseName = -1, TravelActivateName = -1, TravelActivateEventName = -1, CanUseName = -1, ExecuteName = -1;

        // Доделка эффекта состояния на фантоме зовёт функции эффекта (SpawnVFX). 15.11 (лог тестера) второе отравление фантома
        // после переподключения уронило тик мода — эффект из пула игры, причина внутри не выяснена. Исключение здесь не должно
        // выключать весь мод: ловим отдельно (в функции с __try не может быть объектов с деструкторами — строка в отдельной)
        void CompleteStateInto(UObject* cue, ACharacter* phantom, bool begin, std::string* out)
        {
            *out = CompleteStateCueOnPhantom(cue, phantom, begin);
        }

        // Текущий монтаж персонажа содержит в имени text (Riposte — добивание)
        bool MontageNameHas(ACharacter* character, const char* text)
        {
            UAnimInstance* anim = character && character->Mesh ? character->Mesh->GetAnimInstance() : nullptr;
            UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
            return montage && montage->GetName().find(text) != std::string::npos;
        }

        DWORD CaptureException(EXCEPTION_POINTERS* info);
        std::string ExceptionPlace();  // «код модуль+смещение, данные 0x…» последнего пойманного исключения

        bool TryCompleteState(UObject* cue, ACharacter* phantom, bool begin, std::string* out)
        {
            __try
            {
                CompleteStateInto(cue, phantom, begin, out);
                return true;
            }
            __except (CaptureException(GetExceptionInformation()))
            {
                return false;
            }
        }
        // Смерть: SpartaCharacter.OnDeathStarted (свой персонаж погиб), WBP_DeathScreen_C.OnDeathSelection — выбор
        // на экране смерти, дальше перезагрузка мира у костра. В сессии выбор откладывается — погибший наблюдает
        // Без меню выбора (когда выбирать нечего) экран смерти сам зовёт CreateLoadingScreen — перехват и его
        int32_t DeathStartedName = -1, DeathSelectionName = -1, DeathLoadingName = -1, DeathEffectEndName = -1;
        // Камера наблюдения (CameraState_*.GetCameraPivot) и реакция врагов на смерть игрока (у копий гостя — нет)
        int32_t CameraPivotName = -1, PlayerDeathName = -1, HandleDeaggroName = -1, OnDeaggroName = -1;
        constexpr const char* SpectateText = "You will return when an ally rests at a campfire";  // config.txt SpectateText (вторая строка)
        constexpr const char* SpectateSwitchText = "   (LMB / RMB or RB / LB - switch)";  // config.txt SpectateSwitchText
        constexpr double ReviveSettle = 3.0;  // новый персонаж после перезагрузки — дать появиться перед телепортом
        constexpr double PhantomDeathLinger = 5.5;  // с: сколько фантом погибшего ещё виден
        // Спавнер близости реагирует только на персонажа игрока — фантом запускает его сами (Online::OnSpawnerOverlap)
        constexpr const char* SpawnerOverlapFunction =
            "BndEvt__BP_Spawner_Proximity_Sphere_K2Node_ComponentBoundEvent_1_ComponentBeginOverlapSignature__DelegateSignature";
        int32_t SpawnerOverlapName = -1;
        int32_t ReceivedNotifyName = -1;  // AnimNotify блупринта (AN_CameraShake на фантоме не пускаем)
        int32_t CueBurstName = -1;  // GameplayCue-всплеск на своём персонаже (лечение) — передаём на фантома
        int32_t CueHandleName = -1;  // начало и конец длительного эффекта (отравление)
        bool CollectBegun = false;
        std::vector<std::pair<AActor*, int32_t>> BegunActors;
        double LastHitHookCheck = 0;
        std::string ConfigPath;
        Config Cfg;
        LARGE_INTEGER Frequency{}, StartCounter{};
        double LastTick = 0;

        // Сторож зависаний: игровой поток отмечается в ProcessEvent; если отметок нет дольше секунды — стек игрового
        // потока в лог (адреса «модуль+смещение»; адреса exe — в tools\ghidra\DecompileRva.java). Выключается
        // Watchdog=0 в config.txt. Так видно, кто держит поток: наш код, блокирующая загрузка ассета или сама игра
        std::atomic<ULONGLONG> Heartbeat{ 0 };
        constexpr ULONGLONG StallDumpAfter = 1000;     // мс без отметок до первого стека
        constexpr ULONGLONG StallDumpInterval = 2500;  // мс между стеками одного зависания
        constexpr int StallMaxDumps = 4;               // стеков на одно зависание
        constexpr int WatchdogMaxDumps = 60;           // всего за запуск (загрузка мира тоже считается)
        constexpr int StackDepth = 40;

        // Поток остановлен: здесь ни кучи, ни лога — он мог держать их блокировки
        int CaptureStack(HANDLE thread, DWORD64* frames, int max)
        {
            if (SuspendThread(thread) == static_cast<DWORD>(-1)) return 0;
            int count = 0;
            __try
            {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_FULL;
                if (GetThreadContext(thread, &ctx))
                {
                    while (count < max && ctx.Rip)
                    {
                        frames[count++] = ctx.Rip;
                        DWORD64 image = 0;
                        if (PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &image, nullptr))
                        {
                            void* handlerData = nullptr;
                            DWORD64 establisher = 0;
                            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, fn, &ctx, &handlerData, &establisher, nullptr);
                        }
                        else
                        {
                            ctx.Rip = *reinterpret_cast<DWORD64*>(ctx.Rsp);  // функция-лист: адрес возврата на вершине стека
                            ctx.Rsp += 8;
                        }
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            ResumeThread(thread);
            return count;
        }

        std::string DescribeAddress(DWORD64 address)
        {
            char text[160];
            HMODULE module = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(address), &module))
            {
                snprintf(text, sizeof(text), "0x%llX", address);
                return text;
            }
            if (module == GetModuleHandleW(nullptr))
            {
                snprintf(text, sizeof(text), "exe+0x%llX", address - reinterpret_cast<DWORD64>(module));
                return text;
            }
            wchar_t path[MAX_PATH] = {};
            GetModuleFileNameW(module, path, MAX_PATH);
            const wchar_t* slash = wcsrchr(path, L'\\');
            char name[80] = {};
            WideCharToMultiByte(CP_UTF8, 0, slash ? slash + 1 : path, -1, name, sizeof(name) - 1, nullptr, nullptr);
            snprintf(text, sizeof(text), "%s+0x%llX", name, address - reinterpret_cast<DWORD64>(module));
            return text;
        }

        DWORD WINAPI WatchdogThread(void*)
        {
            HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, GameThreadId);
            if (!thread)
            {
                Log("сторож зависаний: не удалось открыть игровой поток (%lu)", GetLastError());
                return 0;
            }
            int total = 0, dumps = 0;
            ULONGLONG nextDump = 0, stalledBeat = 0;
            for (;;)
            {
                Sleep(200);
                ULONGLONG beat = Heartbeat.load(std::memory_order_relaxed);
                if (!beat) continue;
                ULONGLONG now = GetTickCount64();
                if (now < beat + StallDumpAfter)
                {
                    if (stalledBeat)
                    {
                        Log("зависание: конец, игровой поток стоял %.1f с", (beat - stalledBeat) / 1000.0);
                        stalledBeat = 0;
                    }
                    continue;
                }
                if (!stalledBeat)
                {
                    stalledBeat = beat;
                    dumps = 0;
                    nextDump = now;
                }
                if (now < nextDump || dumps >= StallMaxDumps || total >= WatchdogMaxDumps) continue;
                dumps++;
                total++;
                nextDump = now + StallDumpInterval;
                DWORD64 frames[StackDepth];
                int count = CaptureStack(thread, frames, StackDepth);
                std::string line;
                for (int i = 0; i < count; i++) line += (i ? " " : "") + DescribeAddress(frames[i]);
                Log("зависание: нет отметок %.1f с, в тике мода %d, стек: %s", (now - beat) / 1000.0, InTick ? 1 : 0, line.c_str());
            }
        }

        // Трассировка вызовов UFunction в игровом потоке (Ctrl+F10 — начать/закончить): разведка того, что игра
        // делает при отдыхе у костра, смерти и т. п.
        // Имена — сразу при первом вызове: к концу записи класс может быть уже выгружен (смерть → перезагрузка мира)
        struct TraceEntry
        {
            double first;
            uint32_t count;
            std::string cls, fn;
        };
        bool Tracing = false;
        double TraceStart = 0;
        std::map<std::pair<UClass*, UFunction*>, TraceEntry> TraceCalls;
        constexpr double TraceSkipFirst = 0.3;  // вызванное в первые доли секунды — фон (тики), не печатаем
        constexpr size_t TraceMaxLines = 800;

        double Seconds()
        {
            LARGE_INTEGER counter;
            QueryPerformanceCounter(&counter);
            return static_cast<double>(counter.QuadPart - StartCounter.QuadPart) / Frequency.QuadPart;
        }

        APawn* LocalPawn()
        {
            UWorld* world = UWorld::GetWorld();
            if (!world || !world->OwningGameInstance) return nullptr;
            auto& players = world->OwningGameInstance->LocalPlayers;
            if (players.Num() == 0 || !players[0] || !players[0]->PlayerController) return nullptr;
            return players[0]->PlayerController->AcknowledgedPawn;
        }

        // Хэш имени текущего мира (FNV-1a): игроки в разных мирах (меню / открытый мир) не видят друг друга
        uint32_t WorldHash()
        {
            static uint32_t lastHash = 0;
            UWorld* world = UWorld::GetWorld();
            if (!world) return 0;
            std::string name = world->GetName();
            uint32_t hash = 2166136261u;
            for (unsigned char c : name) hash = (hash ^ c) * 16777619u;
            if (hash != lastHash)
            {
                lastHash = hash;
                Log("мир: %s", name.c_str());
            }
            return hash;
        }

        bool TimeNewer(uint32_t a, uint32_t b)
        {
            return static_cast<int32_t>(a - b) > 0;
        }

        // Подгрузка мира (World Partition) завершена. В мирах без World Partition подсистемы нет — считаем, что да
        bool WorldStreamingCompleted(APawn* pawn)
        {
            auto* subsystem = static_cast<UWorldPartitionSubsystem*>(
                USubsystemBlueprintLibrary::GetWorldSubsystem(pawn, UWorldPartitionSubsystem::StaticClass()));
            return !subsystem || subsystem->IsAllStreamingCompleted();
        }

        UCharacterMovementComponent* Movement(APawn* pawn)
        {
            return pawn && pawn->IsA(ACharacter::StaticClass()) ? static_cast<ACharacter*>(pawn)->CharacterMovement : nullptr;
        }

        USkeletalMeshComponent* OwnMesh()
        {
            APawn* pawn = LocalPawn();
            return pawn && pawn->IsA(ACharacter::StaticClass()) ? static_cast<ACharacter*>(pawn)->Mesh : nullptr;
        }

        // Путь объекта с кэшем по указателю: PathName отдаёт строку движка, которую SDK не освобождает
        std::string CachedPathName(UObject* object)
        {
            static std::map<UObject*, std::string> cache;
            if (!object) return "";
            auto it = cache.find(object);
            if (it != cache.end()) return it->second;
            return cache[object] = PathName(object);
        }

        // Внешность своего персонажа: меш и классы связанных слоёв анимации. Меш пуст — персонажа нет
        AppearanceInfo OwnAppearance()
        {
            AppearanceInfo info;
            USkeletalMeshComponent* mesh = OwnMesh();
            if (!mesh) return info;
            info.mesh = CachedPathName(mesh->GetSkeletalMeshAsset());
            for (int32_t i = 0; i < mesh->GetNumMaterials(); i++)
            {
                UMaterialInterface* material = mesh->GetMaterial(i);
                // Динамический материал живёт только в этой игре: по сети — его основа
                if (material && material->IsA(UMaterialInstanceDynamic::StaticClass()))
                    material = static_cast<UMaterialInstanceDynamic*>(material)->Parent;
                info.materials.push_back(material ? CachedPathName(material) : "");
            }
            auto& linked = mesh->LinkedInstances;
            for (int i = 0; i < linked.Num(); i++)
            {
                if (!linked[i]) continue;
                std::string path = CachedPathName(linked[i]->Class);
                if (!path.empty() && std::find(info.layers.begin(), info.layers.end(), path) == info.layers.end())
                    info.layers.push_back(path);
            }
            APawn* pawn = LocalPawn();
            if (pawn->IsA(ASpartaCharacter::StaticClass()))
            {
                if (UWeaponsComponent* weapons = static_cast<ASpartaCharacter*>(pawn)->WeaponsComponent)
                {
                    std::vector<ASpartaWeapon*> all = AllWeapons(weapons);
                    for (ASpartaWeapon* weapon : all)
                    {
                        WeaponInfo w;
                        w.path = CachedPathName(weapon->Class);
                        w.socket = AttachSocket(weapon);
                        w.inHand = WeaponIsInHand(weapon);
                        w.hidden = WeaponIsHidden(weapon);
                        if (USkeletalMeshComponent* mesh = weapon->WeaponMesh)
                            w.meshHidden = !mesh->IsVisible() || mesh->bHiddenInGame;
                        for (ASpartaWeapon* other : all) w.additional |= other != weapon && other->AdditionalWeapon == weapon;
                        info.weapons.push_back(w);
                    }
                    std::sort(info.weapons.begin(), info.weapons.end());  // порядок в TMap не постоянный
                }
            }
            for (const AttachableSlot& slot : ReadAttachables(pawn))
            {
                AttachableInfo item;
                item.path = CachedPathName(slot.cls);
                item.category = slot.category;
                item.mask = slot.mask;
                item.visible = slot.visible;
                info.attachables.push_back(item);
            }
            std::sort(info.attachables.begin(), info.attachables.end(), [](const AttachableInfo& a, const AttachableInfo& b) {
                return std::tie(a.mask, a.category) < std::tie(b.mask, b.category);  // порядок в TMap не постоянный
            });
            return info;
        }

        // Связь игры с сессией: что отправлять и что делать с пришедшим
        class Online : public net::Session::Listener
        {
        public:
            bool SessionActive() const { return session && session->IsActive(); }
            size_t SessionPlayers() const { return session ? session->Players().size() : 0; }
            void SetAggroTest(int mode, const std::string& label) { enemies.SetAggroTest(mode, label); }
            void AggroNoteCall(UObject* object, bool isDecorator, void* params) { enemies.AggroNoteCall(object, isDecorator, params); }

            // ---- роли (0.1.7): напарник, призрачный помощник, захватчик (game\Roles.h) ----

            // С какой ролью входить: -ms2role=helper|invader (автотест), иначе JoinRole в config.txt; по умолчанию — напарник
            static Role ConfiguredRole()
            {
                std::string text = Cfg.Get("JoinRole", "partner");
                if (const wchar_t* found = wcsstr(GetCommandLineW(), L"-ms2role="))
                {
                    text.clear();
                    for (const wchar_t* c = found + wcslen(L"-ms2role="); *c && *c != L' '; c++) text += static_cast<char>(*c);
                }
                if (text == "helper") return Role::Helper;
                if (text == "invader") return Role::Invader;
                return Role::Partner;
            }

            std::vector<uint8_t> LocalInfo(Role role)
            {
                PlayerInfo info;
                info.role = role;
                info.power.level = static_cast<uint32_t>(OwnPower());
                return info.Write();
            }

            // ---- Знаки помощников и вторжения через лобби Steam (0.1.7, этап 3) ----
            // Сила для подбора — весь заработанный мрак, CumulativeGloom (PlayerLevel в MS2 всегда 1, счётчика боссов нет). Подходят игроки
            // с разницей не больше PowerRange % от большего (config, по умолчанию 30), но не меньше PowerRangeMin (500). Для вторжений
            // сила мира — наибольшая у хоста и его напарников (решение 19.11)
            static constexpr const char* LobbyVersionKey = "ms2";
            // Свечение призрака: одна частица-спрайт, без меша. PS_Ghost_SummonAura берёт точки с костей скелета — без меша не видна (20.11)
            static constexpr const char* SignEffectPath = "/Game/Sparta/FX/VFX/Abilities/Ghost/PS_GhostGlow.PS_GhostGlow";
            static constexpr double SignEffectScale = 2.0;
            static constexpr float SignEffectOpacity = 1.0f;
            static constexpr double SignSearchEvery = 4.0, SignViewDistance = 3000.0, SignUseDistance = 350.0, SignCancelDistance = 15000.0;
            // SignViewDistance: знаки видны в 30 м (20.11: «чтоб не нагружать»)
            static constexpr double WorldLobbyEvery = 3.0, SummonWait = 40.0;
            static constexpr const char* SignPlacedText = "Summon sign placed";
            static constexpr const char* SignRemovedText = "Summon sign removed";
            static constexpr const char* SignFarText = "Summon sign removed: you went too far";
            static constexpr const char* SignWorldText = "Summon sign removed: you left the area";
            static constexpr const char* SignSummonedText = "You are being summoned to another world…";
            static constexpr const char* SignNearText = "F2 - summon ";
            static constexpr const char* SummoningText = "Summoning ";
            static constexpr const char* InvadeSearchText = "Searching for a world to invade…";
            static constexpr const char* InvadeNoneText = "No worlds to invade right now";
            static constexpr const char* InvadeFoundText = "Invading the world of ";
            static constexpr const char* NeedSteamText = "Signs and invasions need Transport=steam in config.txt";
            static constexpr const char* SignInSessionText = "Leave the co-op session first (F2)";
            static constexpr const char* NotInWorldText = "Only in your own world";
            static constexpr const char* InvadeInSessionText = "Leave the co-op session first (F2)";

            struct VisibleSign
            {
                uint64_t lobby = 0, owner = 0;
                std::string name;
                double pos[3] = {};
                UObject* effect = nullptr;
                int32_t effectIndex = -1;
                bool seen = false;
                double yaw = 0;
                std::shared_ptr<Puppet> figure;  // призрачная фигура владельца в стойке с его оружием (нет внешности в лобби — нет фигуры)
            };
            // Фигура знака — фантом-статуя (Puppet::SetStatue): внешность и оружие владельца, призрак союзника, стоит где положен знак
            std::shared_ptr<Puppet> ownSignFigure;
            AppearanceInfo ownSignLook;  // внешность своего знака (пусто — без фигуры, свечение)
            // Помощник по знаку появляется у знака: место запоминается при призыве, переносом к хосту не пользуемся
            bool summonSpotValid = false;
            uint32_t summonSpotWorld = 0;
            FVector summonSpot{};
            double summonSpotYaw = 0;
            static constexpr double InvaderMinDistance = 7000.0, InvaderMaxDistance = 10000.0;  // захватчик — в 70–100 м от хоста
            double signYaw = 0;
            uint32_t figureClock = 0;

            static std::shared_ptr<Puppet> MakeSignFigure(const AppearanceInfo& look)
            {
                auto figure = std::make_shared<Puppet>();
                figure->SetStatue(true);  // свой полупрозрачный призрак (Puppet::StatueOpacity); вид призрака призыва не включаем — он маскированный
                // Непрозрачность из config.txt: SignOpacity=0.4 (≈ 60 % прозрачности)
                Puppet::StatueOpacity = std::clamp(static_cast<float>(atof(Cfg.Get("SignOpacity", "0.4").c_str())), 0.05f, 1.0f);
                figure->SetAppearance(look);
                return figure;
            }

            // Расстояние от меня до знака (см); нет персонажа — «далеко»
            double SignDistance(const double pos[3])
            {
                APawn* pawn = LocalPawn();
                if (!pawn) return 1e9;
                FVector p = pawn->K2_GetActorLocation();
                double dx = p.X - pos[0], dy = p.Y - pos[1], dz = p.Z - pos[2];
                return sqrt(dx * dx + dy * dy + dz * dz);
            }

            // Затухание фигуры (20.11): до 15 м — как есть, к 30 м плавно до нуля
            static float SignFade(double distance)
            {
                constexpr double FadeStart = 1500.0;
                double t = (SignViewDistance - distance) / (SignViewDistance - FadeStart);
                return static_cast<float>(std::clamp(t, 0.0, 1.0));
            }

            // Каждый тик: фигура стоит на месте (снимок с нулевой скоростью) — Puppet сам создаёт актора и держит позу
            void TickSignFigure(Puppet& figure, const double pos[3], double yaw)
            {
                PlayerState state;
                state.time = figureClock;
                state.worldHash = WorldHash();
                for (int i = 0; i < 3; i++) state.pos[i] = static_cast<float>(pos[i]);
                state.yaw = static_cast<float>(yaw);
                figure.AddSnapshot(state, now);
                if (APawn* pawn = LocalPawn()) figure.Update(pawn, now);
            }

            // Внешность в данных лобби: AppearanceInfo → байты → hex (значение лобби до 8 КБ)
            static std::string LookToText(const AppearanceInfo& look)
            {
                net::ByteWriter w;
                look.Write(w);
                static const char* digits = "0123456789abcdef";
                std::string text;
                for (size_t i = 0; i < w.Size(); i++)
                {
                    text += digits[w.Data()[i] >> 4];
                    text += digits[w.Data()[i] & 15];
                }
                return text;
            }

            static bool LookFromText(const std::string& text, AppearanceInfo& look)
            {
                if (text.empty() || text.size() % 2) return false;
                std::vector<uint8_t> bytes(text.size() / 2);
                for (size_t i = 0; i < bytes.size(); i++)
                    bytes[i] = static_cast<uint8_t>(strtoul(text.substr(i * 2, 2).c_str(), nullptr, 16));
                net::ByteReader r(bytes.data(), bytes.size());
                return look.Read(r) && !look.mesh.empty();
            }
            std::map<uint64_t, VisibleSign> visibleSigns;
            bool signOpen = false;                  // лежит свой знак (лобби «sign»)
            bool worldOpen = false;                 // мир открыт для вторжений (лобби «world»)
            double signPos[3] = {};
            uint32_t signWorld = 0;
            UObject* ownSignEffect = nullptr;       // свой знак виден и владельцу (та же аура, что у чужих)
            int32_t ownSignEffectIndex = -1;
            uint32_t autoHostWorld = 0;             // мир, в котором замечен вход (для паузы перед автохостом)
            double autoHostWorldSince = -1;

            void CloseWorldLobby()
            {
                if (!worldOpen) return;
                net::SteamLobby::Leave("world");
                worldOpen = false;
                Log("вторжения: мир закрыт");
            }

            // Мир всегда открыт (20.11: «почему игрок постоянно не хост? В Dark Souls к тебе могли вторгнуться, даже если знак стоит»):
            // в своём мире без сессии — сам становлюсь хостом, через 5 с после входа в мир. Не мешает: вход к другу и призыв по знаку
            // заменяют сессию (CreateSession), поиск мира для вторжения — ждём его конца. config AutoHost=0 — по-старому, по Host
            void TickAutoHost(bool inWorld, bool active)
            {
                uint32_t world = inWorld ? WorldHash() : 0;
                if (world != autoHostWorld)
                {
                    autoHostWorld = world;
                    autoHostWorldSince = now;
                }
                if (!inWorld || active || Cfg.GetInt("AutoHost", 1) == 0 || AutoTestRole() != AutoRole::None) return;
                if (now - autoHostWorldSince < 5.0 || now - lastJoinAt < 15.0 || friendSearchUntil > 0 || !searchFor.empty() ||
                    hostLeftResetAt >= 0 || steamJoinHost)
                    return;
                if (session && session->GetState() != net::Session::State::Idle) return;
                Log("сессия: мир открыт сам (AutoHost)");
                Host();
            }

            // Снять свой знак: лобби, аура, надпись с причиной
            void RemoveOwnSign(const char* why, const char* key, const char* text)
            {
                net::SteamLobby::Leave("sign");
                signOpen = false;
                if (ownSignEffect && IsAlive(ownSignEffect, ownSignEffectIndex)) DestroyEffect(ownSignEffect);
                ownSignEffect = nullptr;
                ownSignFigure.reset();
                ownSignLook = AppearanceInfo{};
                Log("знак: снят — %s", why);
                if (text) ShowMatchHint(key, text);
            }
            double lastSignSearch = -100, lastWorldLobby = -100, summonStarted = -1;
            uint64_t summoningLobby = 0;
            uint32_t invasionWorld = 0;
            uint64_t previousWorldLobby = 0;
            std::string searchFor;                  // ждём ответ поиска: "sign" / "world"
            std::string matchHint;                  // своя строка на экране вне сессии
            double matchHintUntil = -1;
            std::string matchHintShown;
            bool matchWasActive = false;
            int ownPowerCache = -1;
            std::map<uint8_t, int> remotePower;     // хост: сила гостей (PowerInfo)

            int OwnPower()
            {
                if (InPlayWorld())
                    if (int bosses = BossesDefeated(LocalPawn()); bosses >= 0) ownPowerCache = bosses;
                return ownPowerCache > 0 ? ownPowerCache : 0;
            }

            int PowerRange() const { return Cfg.GetInt("PowerRange", 30); }
            bool PowerFits(int other, bool invasion = false)
            {
                int mine = OwnPower();
                int minimum = Cfg.GetInt("PowerRangeMin", 500);
                if (invasion) minimum = (std::max)(minimum, Cfg.GetInt("InvasionPowerRangeMin", 2000));
                int allowed = (std::max)(minimum, (std::max)(mine, other) * PowerRange() / 100);
                return abs(other - mine) <= allowed;
            }

            // Сила мира для вторжений: наибольшая у хоста и постоянных напарников
            int WorldPower()
            {
                int power = OwnPower();
                if (session)
                    for (auto& [id, name] : session->Players())
                        if (RoleOf(id) == Role::Partner)
                        {
                            int p = remotePower.count(id) ? remotePower[id] : PlayerInfo::Read(session->PlayerInfo(id)).power.level;
                            power = (std::max)(power, p);
                        }
                return power;
            }

            void ShowMatchHint(const char* key, const std::string& text, double seconds = 4.0)
            {
                matchHint = Cfg.Get(key, text);
                matchHintUntil = now + seconds;
                if (session && session->IsActive()) ShowCampHint(key, matchHint.c_str());
            }

            bool SteamReady(bool tell)
            {
                bool ok = Cfg.Get("Transport", "udp") == "steam" && net::SteamTransport::IsAvailable();
                if (!ok && tell)
                {
                    Log("знаки/вторжения: нужен Steam (Transport=steam в config.txt)");
                    ShowMatchHint("NeedSteamText", NeedSteamText);
                }
                return ok;
            }

            static std::string Num(double v) { return std::to_string(static_cast<long long>(v)); }

            // ---- меню кооператива в мире (F2, 20.11): окно игры WBP_CoopMenu со своими пунктами; пункт → команда «ms2 …» ----
            UObject* coopMenu = nullptr;
            int32_t coopMenuIndex = -1;
            // Пункт меню: кнопка — команда «ms2 …»; переключатель/ползунок — настройка config.txt, меняется на месте (стрелки, клик)
            struct MenuEntry
            {
                CoopMenuItem view;
                std::string command;  // кнопка
                std::string key;      // настройка
                int value = 0;        // переключатель: 0/1; ползунок: проценты
                int min = 0, max = 100, step = 5;
            };
            std::vector<MenuEntry> menuEntries;      // по номеру кнопки
            std::string pendingMenuCommand;          // выбранный пункт — выполнит тик (HandleCommand)
            double menuCloseAt = -1;                 // «BACK»: окно доигрывает исчезновение, потом убираем
            double menuActivateAt = -1;
            std::vector<UObject*> menuButtons;       // кнопки окна по порядку, последняя — «BACK»
            int menuHover = -1;                      // мышь навелась на пункт — выделить в тике
            bool menuEscapeHeld = false;             // Esc нажат в меню — закрыть по отпусканию (иначе то же нажатие открывало меню паузы)
            bool menuKeys[8] = {};                   // прошлое состояние клавиш меню (вверх, вниз, выбор, назад, влево, вправо)
            double menuRepeatAt = 0;                 // удержание стрелки на ползунке — следующий шаг

            // Внутренняя кнопка (WBP_NavigationButton) → номер пункта: её Outer — дерево виджетов кнопки WBP_NB_Coop
            int MenuButtonIndex(UObject* navButton)
            {
                UObject* owner = navButton && navButton->Outer ? navButton->Outer->Outer : nullptr;
                for (size_t i = 0; i < menuButtons.size(); i++)
                    if (owner && owner == menuButtons[i]) return static_cast<int>(i);
                return -1;
            }

            void OnMenuButtonClick(UObject* navButton)
            {
                if (!MenuOpen()) return;
                if (int index = MenuButtonIndex(navButton); index >= 0) OnMenuConfirm(index);
            }

            void OnMenuButtonHover(UObject* navButton)
            {
                if (!MenuOpen()) return;
                if (int index = MenuButtonIndex(navButton); index >= 0) menuHover = index;
            }

            void OnMenuEscape() { menuEscapeHeld = true; }

            // Стрелки переключателя (WBP_NB_Option: Button_Left/Right) и ползунка (WBP_NB_Option_Slider: WBP_ArrowButton_L/R) — их события
            // приходят на сам виджет пункта
            void OnMenuOptionArrow(UObject* widget, int direction)
            {
                if (!MenuOpen()) return;
                for (size_t i = 0; i < menuButtons.size(); i++)
                    if (widget == menuButtons[i]) ChangeMenuEntry(static_cast<int>(i), direction);
            }

            // Значение пункта-настройки: на шаг влево/вправо (переключатель — по кругу), сразу в config.txt и на экран
            void ChangeMenuEntry(int index, int direction)
            {
                if (index < 0 || index >= static_cast<int>(menuEntries.size())) return;
                MenuEntry& entry = menuEntries[index];
                if (entry.view.kind == CoopMenuItem::Button) return;
                if (entry.view.kind == CoopMenuItem::Toggle)
                    entry.value = entry.value ? 0 : 1;
                else
                    entry.value = std::clamp(entry.value + direction * entry.step, entry.min, entry.max);
                FillMenuEntry(entry);
                ApplySetting(entry.key, entry.view.kind == CoopMenuItem::Toggle ? std::to_string(entry.value)
                    : std::to_string(entry.value / 100.0).substr(0, 4));
                if (index < static_cast<int>(menuButtons.size())) UpdateCoopMenuItem(menuButtons[index], entry.view);
            }

            static void FillMenuEntry(MenuEntry& entry)
            {
                if (entry.view.kind == CoopMenuItem::Toggle)
                    entry.view.value = entry.value ? "ON" : "OFF";
                else if (entry.view.kind == CoopMenuItem::Slider)
                {
                    entry.view.value = std::to_string(entry.value) + "%";
                    entry.view.percent = static_cast<float>(entry.value - entry.min) / static_cast<float>((std::max)(1, entry.max - entry.min));
                }
            }

            // Клавиатура и геймпад сами: привязки окна разработчиков ведут на чужой список (скопированы из меню сохранений), стрелки
            // и Enter до кнопок не доходили (20.11)
            void TickMenuInput()
            {
                APawn* pawn = LocalPawn();
                APlayerController* controller = pawn && pawn->Controller && pawn->Controller->IsA(APlayerController::StaticClass())
                    ? static_cast<APlayerController*>(pawn->Controller) : nullptr;
                DWORD pid = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &pid);
                bool focused = pid == GetCurrentProcessId();
                auto key = [&](int vk) { return focused && (GetAsyncKeyState(vk) & 0x8000) != 0; };
                auto pad = [&](const char* name) { return controller && InputKeyDown(controller, name); };
                bool state[6] = {
                    key(VK_UP) || key('W') || pad("Gamepad_DPad_Up") || pad("Gamepad_LeftStick_Up"),
                    key(VK_DOWN) || key('S') || pad("Gamepad_DPad_Down") || pad("Gamepad_LeftStick_Down"),
                    key(VK_RETURN) || key(VK_SPACE) || key('E') || pad("Gamepad_FaceButton_Bottom"),
                    pad("Gamepad_FaceButton_Right"),
                    key(VK_LEFT) || key('A') || pad("Gamepad_DPad_Left") || pad("Gamepad_LeftStick_Left"),
                    key(VK_RIGHT) || key('D') || pad("Gamepad_DPad_Right") || pad("Gamepad_LeftStick_Right") };
                bool pressed[6];
                for (int i = 0; i < 6; i++)
                {
                    pressed[i] = state[i] && !menuKeys[i];
                    menuKeys[i] = state[i];
                }
                int count = static_cast<int>(menuButtons.size());
                if (count == 0) return;
                int active = CoopMenuActiveIndex(coopMenu);
                // Влево/вправо — значение выделенной настройки; удержание ползунка — повтор 8 раз в секунду
                for (int side = 0; side < 2; side++)
                {
                    bool held = state[4 + side];
                    if (pressed[4 + side]) menuRepeatAt = now + 0.4;
                    if (pressed[4 + side] || (held && now >= menuRepeatAt && active >= 0 && active < static_cast<int>(menuEntries.size()) &&
                                                 menuEntries[active].view.kind == CoopMenuItem::Slider))
                    {
                        if (!pressed[4 + side]) menuRepeatAt = now + 0.12;
                        ChangeMenuEntry(active, side == 0 ? -1 : 1);
                    }
                }
                if (pressed[0] || pressed[1])
                {
                    int next = active < 0 ? 0 : (active + (pressed[0] ? count - 1 : 1)) % count;
                    CoopMenuNavigate(coopMenu, next);
                }
                if (pressed[2]) OnMenuConfirm(active < 0 ? 0 : active);
                if (pressed[3]) OnMenuBack();
                if (menuHover >= 0)
                {
                    if (menuHover != active) CoopMenuNavigate(coopMenu, menuHover);
                    menuHover = -1;
                }
            }

            bool MenuOpen() { return coopMenu && IsAlive(coopMenu, coopMenuIndex); }
            bool IsCoopMenu(UObject* object) { return object && object == coopMenu; }

            std::string TakeMenuCommand()
            {
                std::string command;
                command.swap(pendingMenuCommand);
                return command;
            }

            // page: "main" — основное, "settings" — настройки мода. F2 при открытом меню — закрыть
            void ToggleMenu(const std::string& page = "main")
            {
                if (MenuOpen())
                {
                    CloseMenu("клавиша");
                    if (page == "main") return;
                }
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld()) return;
                bool active = session && session->IsActive();
                bool hosting = active && session->IsHost();
                menuEntries.clear();
                auto add = [&](const std::string& label, const std::string& command) {
                    MenuEntry entry;
                    entry.view.label = label;
                    entry.command = command;
                    menuEntries.push_back(entry);
                };
                // Настройка-переключатель / ползунок (как в настройках игры: «‹ ON ›», полоска)
                auto addToggle = [&](const std::string& label, const char* key, int fallback) {
                    MenuEntry entry;
                    entry.view.kind = CoopMenuItem::Toggle;
                    entry.view.label = label;
                    entry.key = key;
                    entry.value = Cfg.GetInt(key, fallback) != 0 ? 1 : 0;
                    FillMenuEntry(entry);
                    menuEntries.push_back(entry);
                };
                auto addSlider = [&](const std::string& label, const char* key, double value, int min, int max, int step) {
                    MenuEntry entry;
                    entry.view.kind = CoopMenuItem::Slider;
                    entry.view.label = label;
                    entry.key = key;
                    entry.min = min;
                    entry.max = max;
                    entry.step = step;
                    entry.value = std::clamp(static_cast<int>(std::lround(value * 100.0)), min, max);
                    FillMenuEntry(entry);
                    menuEntries.push_back(entry);
                };
                std::string subtitle, title = "CO-OP";
                size_t players = active ? session->Players().size() : 1;
                bool alone = !active || (hosting && players <= 1);
                if (page == "settings")
                {
                    // Настройки мода (20.11): переключатели и ползунок, как в настройках игры; значение сразу пишется в config.txt
                    title = "CO-OP SETTINGS";
                    subtitle = "Saved to config.txt";
                    addToggle("INVASIONS", "AllowInvasions", 1);
                    addToggle("WORLD ALWAYS OPEN", "AutoHost", 1);
                    addSlider("SIGN FIGURE OPACITY", "SignOpacity", atof(Cfg.Get("SignOpacity", "0.4").c_str()), 5, 100, 5);
                    addToggle("DISCORD STATUS (RESTART)", "DiscordPresence", 1);
                    add("RETURN", "ms2 menu");
                }
                else if (alone)
                {
                    // Свой мир: открыт сам (AutoHost) или по HOST SESSION; знак и вторжение — и из открытого мира (как в Dark Souls)
                    subtitle = std::string(active ? (worldOpen ? "World open" : "Hosting") : "Playing solo") + (signOpen ? " - summon sign placed" : "");
                    if (!active) add("HOST SESSION", "ms2 host");
                    if (hosting)
                        if (VisibleSign* sign = NearestSign(SignUseDistance)) add("SUMMON " + sign->name, "ms2 summon");
                    add("JOIN FRIEND", "ms2 join");
                    add(signOpen ? "REMOVE SUMMON SIGN" : "PLACE SUMMON SIGN", "ms2 sign");
                    add("INVADE", "ms2 invade");
                    add("SETTINGS", "ms2 menu settings");
                }
                else
                {
                    subtitle = (hosting ? std::string("Hosting") : std::string("Guest - ") + EnglishRole(localRole)) + " - players: " + std::to_string(players);
                    if (hosting)
                        if (VisibleSign* sign = NearestSign(SignUseDistance)) add("SUMMON " + sign->name, "ms2 summon");
                    if (!hosting && localRole == Role::Partner) add("GO TO HOST", "ms2 tohost");
                    add("LEAVE SESSION", "ms2 leave");
                    add("SETTINGS", "ms2 menu settings");
                }
                std::string error;
                std::vector<CoopMenuItem> items;
                for (const MenuEntry& entry : menuEntries) items.push_back(entry.view);
                coopMenu = OpenCoopMenu(pawn, title, subtitle, items, error, menuButtons);
                menuHover = -1;
                menuEscapeHeld = false;
                // Клавиши, зажатые при открытии (F2 + Enter и т. п.), не должны сразу выбрать пункт
                for (bool& held : menuKeys) held = true;
                coopMenuIndex = coopMenu ? coopMenu->Index : -1;
                menuCloseAt = -1;
                menuActivateAt = coopMenu ? now + 0.4 : -1;  // после анимации появления: снять блок ввода, включить кнопки
                Log("меню: %s (%zu пунктов; %s%s%s)", coopMenu ? "открыто" : "НЕ открылось", items.size(), coopMenu ? subtitle.c_str() : "",
                    coopMenu && !error.empty() ? "; " : "", error.c_str());
            }

            void ApplySetting(const std::string& key, const std::string& value)
            {
                if (key.empty() || value.empty()) return;
                bool saved = Cfg.Set(ConfigPath, key, value);
                Log("настройка: %s = %s%s", key.c_str(), value.c_str(), saved ? "" : " (config.txt не записался)");
                if (key == "SignOpacity")
                    Puppet::StatueOpacity = std::clamp(static_cast<float>(atof(value.c_str())), 0.05f, 1.0f);  // для новых фигур знаков
            }

            static const char* EnglishRole(Role role)
            {
                switch (role)
                {
                case Role::Helper: return "helper";
                case Role::Invader: return "invader";
                default: return "partner";
                }
            }

            void CloseMenu(const char* why)
            {
                bool alive = MenuOpen();
                CloseCoopMenu(LocalPawn(), coopMenu, alive);
                if (coopMenu) Log("меню: закрыто (%s)", why);
                coopMenu = nullptr;
                menuCloseAt = -1;
                menuActivateAt = -1;
                menuButtons.clear();
                menuEscapeHeld = false;
            }

            // WBP_CoopMenu_C.HandleConfirmation нашего окна: номер кнопки (свои — по порядку, «BACK» — последняя: окно само зовёт OnMenuClose)
            void OnMenuConfirm(int index)
            {
                if (menuCloseAt >= 0) return;  // уже закрывается (событие списка и HandleConfirmation — один выбор)
                // Переключатель: выбор (Enter, клик) — сменить значение; ползунок — только стрелками; меню остаётся открытым
                if (index >= 0 && index < static_cast<int>(menuEntries.size()) && menuEntries[index].view.kind != CoopMenuItem::Button)
                {
                    if (menuEntries[index].view.kind == CoopMenuItem::Toggle) ChangeMenuEntry(index, 1);
                    return;
                }
                if (index >= 0 && index < static_cast<int>(menuEntries.size()))
                {
                    pendingMenuCommand = menuEntries[index].command;
                    Log("меню: выбран пункт %d — %s", index, pendingMenuCommand.c_str());
                }
                else
                    Log("меню: выбран пункт %d — «BACK»", index);
                menuCloseAt = now;  // закрыть в тике (не из хука ProcessEvent)
            }

            // «Назад» (Esc / кнопка геймпада через слушатель ввода окна) или «BACK»: закрыть в тике
            void OnMenuBack()
            {
                if (menuCloseAt < 0) menuCloseAt = now;
            }

            void TickMenu()
            {
                if (!coopMenu) return;
                if (!MenuOpen() || !InPlayWorld()) CloseMenu("окно пропало или мир сменился");
                else if (menuCloseAt >= 0 && now >= menuCloseAt) CloseMenu("выбор или «BACK»");
                else if (menuEscapeHeld && !(GetAsyncKeyState(VK_ESCAPE) & 0x8000)) CloseMenu("Esc");
                else if (menuActivateAt >= 0 && now >= menuActivateAt)
                {
                    menuActivateAt = -1;
                    ActivateCoopMenu(LocalPawn(), coopMenu);
                    CoopMenuNavigate(coopMenu, 0);
                    Log("меню: блок ввода снят, кнопки включены, выделен пункт %d", CoopMenuActiveIndex(coopMenu));
                }
                else if (menuActivateAt < 0)
                    TickMenuInput();
            }

            // Положить знак помощника там, где стою (или убрать свой)
            void ToggleSign()
            {
                if (signOpen)
                {
                    RemoveOwnSign("убран игроком", "SignRemovedText", SignRemovedText);
                    return;
                }
                if (!SteamReady(true)) return;
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld())
                {
                    Log("знак: положить можно только в своём мире");
                    ShowMatchHint("NotInWorldText", NotInWorldText);
                    return;
                }
                // Хост один в своём мире — знак кладётся, а мир остаётся открытым для вторжений (20.11, как в Dark Souls)
                bool aloneHost = session && session->IsActive() && session->IsHost() && session->Players().size() <= 1;
                if (session && session->IsActive() && !aloneHost)
                {
                    Log("знак: в сессии с другими игроками знак не кладётся");
                    ShowMatchHint("SignInSessionText", SignInSessionText);
                    return;
                }
                FVector p = pawn->K2_GetActorLocation();
                signPos[0] = p.X;
                signPos[1] = p.Y;
                signPos[2] = p.Z;
                signWorld = WorldHash();
                signYaw = pawn->K2_GetActorRotation().Yaw;
                AppearanceInfo look = OwnAppearance();
                std::string lookText = look.mesh.empty() ? "" : LookToText(look);
                if (lookText.size() > 8000) lookText.clear();  // не влезет в значение лобби — без фигуры у других
                std::map<std::string, std::string> data = {
                    { LobbyVersionKey, std::to_string(net::ProtocolVersion) }, { "kind", "sign" }, { "name", LocalName() },
                    { "world", std::to_string(signWorld) }, { "x", Num(p.X) }, { "y", Num(p.Y) }, { "z", Num(p.Z) },
                    { "yaw", Num(signYaw) }, { "power", std::to_string(OwnPower()) }, { "look", lookText } };
                net::SteamLobby::Create("sign", data, 4);
                signOpen = true;
                // Фигура в стойке с оружием (20.11, просьба пользователя); без внешности — просто свечение
                ownSignLook = look;  // фигура пропадает дальше 30 м и создаётся заново по ней
                if (!look.mesh.empty()) ownSignFigure = MakeSignFigure(look);
                else
                {
                    ownSignEffect = SpawnEffectAt(pawn, SignEffectPath, signPos, SignEffectScale, SignEffectOpacity);
                    ownSignEffectIndex = ownSignEffect ? ownSignEffect->Index : -1;
                }
                Log("знак: кладу в (%.0f %.0f %.0f), мир %08X, сила %d, фигура %s (внешность %zu байт в лобби)", p.X, p.Y, p.Z, signWorld,
                    OwnPower(), ownSignFigure ? "есть" : ownSignEffect ? "нет — свечение" : "нет", lookText.size() / 2);
                ShowMatchHint("SignPlacedText", SignPlacedText);
            }

            // Хост: призвать ближайший знак рядом
            void SummonNearestSign()
            {
                if (!SteamReady(true)) return;
                VisibleSign* best = NearestSign(SignUseDistance);
                if (!best)
                {
                    Log("знак: рядом нет знаков");
                    return;
                }
                if (session && session->IsActive() && !session->IsHost())
                {
                    Log("знак: призывать может только хост");
                    return;
                }
                if (!session || !session->IsHost()) Host();  // призыв открывает мир
                if (!session || !session->IsHost()) return;
                summoningLobby = best->lobby;
                summonStarted = now;
                net::SteamLobby::Join(best->lobby, "summon", std::to_string(net::SteamLobby::LocalId()));
                Log("знак: призываю «%s» (лобби %llu)", best->name.c_str(), static_cast<unsigned long long>(best->lobby));
                ShowMatchHint("SummoningText", SummoningText + best->name + "…", 6.0);
            }

            // Захватчик: найти мир для вторжения
            void StartInvasion()
            {
                if (!SteamReady(true)) return;
                if (!InPlayWorld())
                {
                    Log("вторжение: только из своего мира");
                    ShowMatchHint("NotInWorldText", NotInWorldText);
                    return;
                }
                if (searchFor == "world" || searchFor == "worldQueued" || searchFor == "worldOwner") return;
                invasionWorld = WorldHash();
                previousWorldLobby = net::SteamLobby::Own("world");
                // Хост без гостей — сессию закрыть (как у знака)
                if (session && session->IsActive() && session->IsHost() && session->Players().size() <= 1)
                {
                    Leave("ищу мир для вторжения");
                    CloseWorldLobby();
                }
                if (session && session->IsActive())
                {
                    Log("вторжение: в сессии с другими игроками нельзя");
                    ShowMatchHint("InvadeInSessionText", InvadeInSessionText);
                    return;
                }
                if (signOpen) ToggleSign();
                if (net::SteamLobby::Searching())
                    searchFor = "worldQueued";  // текущий ответ на поиск знаков сначала нужно забрать
                else
                    SearchInvasionWorlds();
                Log("вторжение: ищу миры (моя сила %d, разброс %d)", OwnPower(), PowerRange());
                ShowMatchHint("InvadeSearchText", InvadeSearchText, 6.0);
            }

            VisibleSign* NearestSign(double maxDistance)
            {
                APawn* pawn = LocalPawn();
                if (!pawn) return nullptr;
                FVector p = pawn->K2_GetActorLocation();
                VisibleSign* best = nullptr;
                double bestDistance = maxDistance;
                for (auto& [id, sign] : visibleSigns)
                {
                    double dx = sign.pos[0] - p.X, dy = sign.pos[1] - p.Y, dz = sign.pos[2] - p.Z;
                    double distance = sqrt(dx * dx + dy * dy + dz * dz);
                    if (distance <= bestDistance)
                    {
                        bestDistance = distance;
                        best = &sign;
                    }
                }
                return best;
            }

            void ClearSigns()
            {
                for (auto& [id, sign] : visibleSigns)
                    if (sign.effect && IsAlive(sign.effect, sign.effectIndex)) DestroyEffect(sign.effect);
                visibleSigns.clear();
            }

            // Каждый тик, и вне сессии
            void TickMatchmaking()
            {
                bool steam = Cfg.Get("Transport", "udp") == "steam" && net::SteamTransport::IsAvailable();
                bool inWorld = InPlayWorld();
                bool active = session && session->IsActive();
                figureClock = static_cast<uint32_t>(now * 1000.0);  // «часы отправителя» снимков фигур знаков — свои
                // Строка на экране вне сессии (в сессии — подсказки сессии). Сессия только что закрылась — её последнюю подсказку стереть
                if (!active && matchWasActive)
                {
                    ShowScreenMessage(LocalPawn(), now < matchHintUntil ? matchHint : "");
                    matchHintShown = now < matchHintUntil ? matchHint : "";
                }
                matchWasActive = active;
                if (!active)
                {
                    // Пока свой знак лежит — постоянная надпись (20.11: «как понять, что знак установлен?»)
                    // Постоянной надписи знака больше нет (20.11: «не исчезает»): что знак лежит — видно в меню F2 и по фигуре
                    std::string hint = now < matchHintUntil ? matchHint : "";
                    if (!inWorld) hint.clear();  // в главном меню и на загрузке — без надписей
                    if (hint != matchHintShown)
                    {
                        matchHintShown = hint;
                        ShowScreenMessage(LocalPawn(), hint);
                    }
                }
                else if (!matchHintShown.empty())
                {
                    // Мир открылся сам (AutoHost) — надпись вне сессии стирается, остаток показывают подсказки сессии (они гаснут сами).
                    // 20.11: «No worlds to invade» висела навсегда — после поиска мир открывался, а стереть её было некому
                    ShowScreenMessage(LocalPawn(), "");
                    if (now < matchHintUntil) ShowCampHint("", matchHint.c_str());
                    matchHintShown.clear();
                }
                if (!steam) return;

                // Свой знак: сняли, если ушёл далеко, сменил мир, в мир кто-то вошёл или я вошёл в чужой; хост призвал — подключиться помощником.
                // Свой мир при этом может быть открыт для вторжений (хост один, 20.11: «как в Dark Souls»)
                bool aloneHost = active && session->IsHost() && session->Players().size() <= 1;
                if (signOpen)
                {
                    APawn* pawn = LocalPawn();
                    bool tooFar = false;  // не «far»: это макрос windows.h
                    if (pawn && inWorld && WorldHash() == signWorld)
                    {
                        FVector p = pawn->K2_GetActorLocation();
                        double dx = p.X - signPos[0], dy = p.Y - signPos[1];
                        tooFar = sqrt(dx * dx + dy * dy) > SignCancelDistance;
                    }
                    if (active && !aloneHost)
                        RemoveOwnSign(session->IsHost() ? "в мир вошёл другой игрок" : "вошёл в чужой мир", nullptr, nullptr);
                    else if (!inWorld || WorldHash() != signWorld)
                        RemoveOwnSign("сменил мир или вышел из него", "SignWorldText", SignWorldText);
                    else if (tooFar)
                        RemoveOwnSign("ушёл далеко", "SignFarText", SignFarText);
                    else
                    {
                        // Своя фигура — тоже только в 30 м, как чужие (20.11: «должно действовать и на свой знак»)
                        double signDistance = SignDistance(signPos);
                        bool nearSign = signDistance <= SignViewDistance + 200.0;  // запас: у границы фигуру не пересоздавать туда-сюда
                        if (!nearSign) ownSignFigure.reset();
                        else if (!ownSignFigure && !ownSignLook.mesh.empty()) ownSignFigure = MakeSignFigure(ownSignLook);
                        if (ownSignFigure)
                        {
                            ownSignFigure->SetStatueFade(SignFade(signDistance));
                            TickSignFigure(*ownSignFigure, signPos, signYaw);
                        }
                        // Без внешности — свечение (тоже в 30 м); пропало (перезагрузка участка) — поставить заново
                        bool glowAlive = ownSignEffect && IsAlive(ownSignEffect, ownSignEffectIndex);
                        if (ownSignLook.mesh.empty() && nearSign && pawn && !glowAlive)
                        {
                            ownSignEffect = SpawnEffectAt(pawn, SignEffectPath, signPos, SignEffectScale, SignEffectOpacity);
                            ownSignEffectIndex = ownSignEffect ? ownSignEffect->Index : -1;
                        }
                        else if (!nearSign && glowAlive)
                        {
                            DestroyEffect(ownSignEffect);
                            ownSignEffect = nullptr;
                        }
                    }
                    if (signOpen)
                        for (auto& [member, value] : net::SteamLobby::MemberData("sign", "summon"))
                        {
                            uint64_t host = _strtoui64(value.c_str(), nullptr, 10);
                            if (!host || member != host) continue;
                            RemoveOwnSign("призван", nullptr, nullptr);
                            // Появиться там, где лежал знак, а не у хоста (20.11)
                            summonSpotValid = true;
                            summonSpotWorld = signWorld;
                            summonSpot = { signPos[0], signPos[1], signPos[2] };
                            summonSpotYaw = signYaw;
                            Log("знак: меня призывает %llu — подключаюсь помощником", static_cast<unsigned long long>(host));
                            ShowMatchHint("SignSummonedText", SignSummonedText, 6.0);
                            CloseWorldLobby();
                            // CreateSession закрывает и свою сессию хоста (в мире никого — некого выкидывать)
                            if (CreateSession()) JoinAs(net::NetAddress::FromSteam(host), static_cast<int>(Role::Helper));
                            break;
                        }
                }

                // Мир всегда открыт (20.11, «как в Dark Souls»): в своём мире вне чужой сессии — сам хост, без нажатия Host
                TickAutoHost(inWorld, active);

                // Хост: лобби открытого мира для вторжений (данные — сила мира и открыта ли ячейка захватчика сейчас)
                bool hosting = active && session->IsHost();
                if (hosting && inWorld && Cfg.GetInt("AllowInvasions", 1) != 0 && now - lastWorldLobby >= WorldLobbyEvery)
                {
                    lastWorldLobby = now;
                    bool open = slots.Decide(Role::Invader, now, !cinematicsPlaying.empty(), true) == 0;
                    std::map<std::string, std::string> data = { { LobbyVersionKey, std::to_string(net::ProtocolVersion) }, { "kind", "world" },
                        { "name", LocalName() }, { "power", std::to_string(WorldPower()) }, { "open", open ? "1" : "0" } };
                    if (!worldOpen)
                    {
                        net::SteamLobby::Create("world", data, 2);
                        worldOpen = true;
                        Log("вторжения: мир открыт (сила %d)", WorldPower());
                    }
                    else
                        for (auto& [key, value] : data) net::SteamLobby::SetData("world", key, value);
                }
                else if (worldOpen && (!hosting || !inWorld || Cfg.GetInt("AllowInvasions", 1) == 0))
                    CloseWorldLobby();

                // Хост (или ещё никто): знаки помощников рядом — пока есть место помощнику (без напарников и меньше двух помощников).
                // Свой знак лежит — чужие не ищем: я сам жду призыва
                bool canSummon = inWorld && (!active || (hosting && slots.Decide(Role::Helper, now, false, true) == 0)) && !signOpen;
                if (canSummon && now - lastSignSearch >= SignSearchEvery && !net::SteamLobby::Searching() && searchFor.empty())
                {
                    lastSignSearch = now;
                    searchFor = "sign";
                    net::SteamLobby::Search({ { LobbyVersionKey, std::to_string(net::ProtocolVersion) }, { "kind", "sign" } }, 50);
                }
                if (!canSummon && !visibleSigns.empty()) ClearSigns();

                // Самопроверка на одном ПК (MatchSelfTest=1 в config.txt): своё лобби мира находится поиском Steam с нашими фильтрами
                static bool selfTestDone = false;
                static double selfTestAt = -1;
                if (Cfg.GetInt("MatchSelfTest", 0) && worldOpen && net::SteamLobby::Own("world") && selfTestAt < 0) selfTestAt = now + 6.0;
                if (Cfg.GetInt("MatchSelfTest", 0) && !selfTestDone && selfTestAt >= 0 && now >= selfTestAt && searchFor.empty() &&
                    !net::SteamLobby::Searching())
                {
                    selfTestDone = true;
                    searchFor = "selftest";
                    net::SteamLobby::Search({ { LobbyVersionKey, std::to_string(net::ProtocolVersion) }, { "kind", "world" } }, 50);
                }

                std::vector<net::SteamLobby::Info> found;
                if (!searchFor.empty() && net::SteamLobby::PollSearch(found))
                {
                    std::string what = searchFor;
                    searchFor.clear();
                    if (what == "sign" && canSummon) UpdateSigns(found);
                    else if (what == "worldQueued" && StillSeekingInvasion()) SearchInvasionWorlds();
                    else if (what == "world" && StillSeekingInvasion()) ChooseWorld(found);
                    else if (what == "selftest")
                    {
                        const net::SteamLobby::Info* mine = nullptr;
                        for (const auto& info : found)
                            if (info.id == net::SteamLobby::Own("world")) mine = &info;
                        Log("самопроверка лобби: найдено миров %zu, своё %s%s", found.size(), mine ? "есть" : "НЕТ",
                            mine ? (": сила " + mine->Get("power") + ", открыт " + mine->Get("open") + ", имя " + mine->Get("name")).c_str() : "");
                    }
                }

                uint64_t owner = 0;
                if (searchFor == "worldOwner" && net::SteamLobby::PollWorldOwner(owner))
                {
                    searchFor.clear();
                    if (owner && StillSeekingInvasion() && CreateSession())
                        JoinAs(net::NetAddress::FromSteam(owner), static_cast<int>(Role::Invader));
                    else
                        ShowMatchHint("InvadeNoneText", InvadeNoneText);
                }

                // Призыв: помощник подключился или ждали слишком долго — выйти из лобби знака
                if (summoningLobby && (now - summonStarted > SummonWait || slots.Count(Role::Helper) > 0))
                {
                    net::SteamLobby::LeaveJoined();
                    visibleSigns.erase(summoningLobby);
                    summoningLobby = 0;
                }

                // Фигуры чужих знаков
                for (auto& [id, sign] : visibleSigns)
                    if (sign.figure)
                    {
                        sign.figure->SetStatueFade(SignFade(SignDistance(sign.pos)));
                        TickSignFigure(*sign.figure, sign.pos, sign.yaw);
                    }

                // Подсказка у знака
                if (VisibleSign* nearSign = NearestSign(SignUseDistance); nearSign && !summoningLobby && now >= matchHintUntil - 3.5)
                    ShowMatchHint("SignNearText", SignNearText + nearSign->name, 0.6);
            }

            void UpdateSigns(const std::vector<net::SteamLobby::Info>& found)
            {
                APawn* pawn = LocalPawn();
                if (!pawn) return;
                FVector p = pawn->K2_GetActorLocation();
                uint32_t world = WorldHash();
                uint64_t me = net::SteamLobby::LocalId();
                for (auto& [id, sign] : visibleSigns) sign.seen = false;
                int shown = 0;
                for (const auto& info : found)
                {
                    if (info.owner == me || strtoul(info.Get("world").c_str(), nullptr, 10) != world) continue;
                    int power = atoi(info.Get("power").c_str());
                    if (!PowerFits(power)) continue;
                    double pos[3] = { atof(info.Get("x").c_str()), atof(info.Get("y").c_str()), atof(info.Get("z").c_str()) };
                    double dx = pos[0] - p.X, dy = pos[1] - p.Y;
                    if (sqrt(dx * dx + dy * dy) > SignViewDistance) continue;
                    VisibleSign& sign = visibleSigns[info.id];
                    bool fresh = sign.lobby == 0;
                    sign.lobby = info.id;
                    sign.owner = info.owner;
                    sign.name = info.Get("name");
                    memcpy(sign.pos, pos, sizeof(pos));
                    sign.yaw = atof(info.Get("yaw").c_str());
                    sign.seen = true;
                    if (fresh)
                    {
                        AppearanceInfo look;
                        if (LookFromText(info.Get("look"), look)) sign.figure = MakeSignFigure(look);
                        Log("знак: вижу знак «%s» (сила %d) в %.0f м, фигура %s", sign.name.c_str(), power, sqrt(dx * dx + dy * dy) / 100.0,
                            sign.figure ? look.mesh.c_str() : "нет (нет внешности) — свечение");
                    }
                    if (!sign.figure && (fresh || !sign.effect || !IsAlive(sign.effect, sign.effectIndex)))
                    {
                        sign.effect = SpawnEffectAt(pawn, SignEffectPath, pos, SignEffectScale, SignEffectOpacity);
                        sign.effectIndex = sign.effect ? sign.effect->Index : -1;
                        Log("знак: вижу знак «%s» (сила %d) в %.0f м%s", sign.name.c_str(), power, sqrt(dx * dx + dy * dy) / 100.0,
                            sign.effect ? "" : " — эффект не создался");
                    }
                    shown++;
                }
                for (auto it = visibleSigns.begin(); it != visibleSigns.end();)
                    if (!it->second.seen && it->first != summoningLobby)
                    {
                        if (it->second.effect && IsAlive(it->second.effect, it->second.effectIndex)) DestroyEffect(it->second.effect);
                        it = visibleSigns.erase(it);
                    }
                    else ++it;
            }

            void SearchInvasionWorlds()
            {
                searchFor = "world";
                net::SteamLobby::Search({ { LobbyVersionKey, std::to_string(net::ProtocolVersion) }, { "kind", "world" } }, 50);
            }

            bool StillSeekingInvasion()
            {
                return InPlayWorld() && WorldHash() == invasionWorld &&
                    (!session || session->GetState() == net::Session::State::Idle);
            }

            void ChooseWorld(const std::vector<net::SteamLobby::Info>& found)
            {
                uint64_t me = net::SteamLobby::LocalId();
                std::vector<const net::SteamLobby::Info*> fits;
                for (const auto& info : found)
                {
                    const char* reason = nullptr;
                    if (info.id == previousWorldLobby || info.owner == me) reason = "свой мир";
                    else if (info.Get("kind") != "world") reason = "не лобби мира";
                    else if (info.Get("open") != "1") reason = "мир закрыт";
                    else if (!PowerFits(atoi(info.Get("power").c_str()), true)) reason = "разница силы";
                    if (reason) Log("вторжение: лобби %llu (%s), сила %s, open=%s — %s", (unsigned long long)info.id,
                        info.Get("name").c_str(), info.Get("power").c_str(), info.Get("open").c_str(), reason);
                    else fits.push_back(&info);
                }
                Log("вторжение: миров найдено %zu, подходят %zu", found.size(), fits.size());
                if (fits.empty())
                {
                    ShowMatchHint("InvadeNoneText", InvadeNoneText);
                    return;
                }
                const net::SteamLobby::Info* pick = fits[static_cast<size_t>(GetTickCount64() % fits.size())];
                Log("вторжение: вторгаюсь в мир «%s» (сила %s, SteamID %llu)", pick->Get("name").c_str(), pick->Get("power").c_str(), static_cast<unsigned long long>(pick->owner));
                ShowMatchHint("InvadeFoundText", InvadeFoundText + pick->Get("name") + "…", 6.0);
                if (net::SteamLobby::BeginWorldEntry(pick->id)) searchFor = "worldOwner";
                else ShowMatchHint("InvadeNoneText", InvadeNoneText);
            }

            Role RoleOf(uint8_t id) const
            {
                if (!session) return Role::Partner;
                if (id == session->LocalId()) return session->IsHost() ? Role::Host : localRole;
                return PlayerInfo::Read(session->PlayerInfo(id)).role;
            }

            // PvP: захватчик — враг хоста, напарников и помощников; захватчики между собой — не враги
            bool HostileTo(uint8_t id) const
            {
                if (!session || id == session->LocalId()) return false;
                return (RoleOf(session->LocalId()) == Role::Invader) != (RoleOf(id) == Role::Invader);
            }

            // Автотест pvp: меня парировали / оглушили / добивают — гость не жмёт атаку
            bool PvpLocked() const { return now < pvpLockedUntil || now < pvpRiposteUntil; }
            double pvpLockedUntil = -1;

            // Автотест pvp: оглушённый враг-игрок рядом есть (хост бьёт — добивание)
            bool PvpStunnedNear()
            {
                for (auto& [id, remote] : remotes)
                    if (remote.stunnedUntil >= now && HostileTo(id)) return true;
                return false;
            }

            // Автотест pvp: фантом первого враждебного игрока
            AActor* PvpTarget()
            {
                for (auto& [id, remote] : remotes)
                    if (HostileTo(id) && !remote.down)
                        if (ACharacter* phantom = remote.puppet.Actor()) return phantom;
                return nullptr;
            }

            // Сюжет и общий отдых — только у хоста и постоянных напарников; помощник и захватчик в чужом мире ничего не сохраняют
            static bool StoryRole(Role role) { return role == Role::Host || role == Role::Partner; }
            bool OwnStory() const { return !session || session->IsHost() || localRole == Role::Partner; }
            int StoryPlayers() const
            {
                int n = 0;
                if (session)
                    for (auto& [id, name] : session->Players()) n += StoryRole(RoleOf(id));
                return n;
            }

            // Хост: кого впускать — по ячейкам (решения 19.11, SlotRules)
            uint8_t OnJoinRequest(uint8_t id, const std::vector<uint8_t>& bytes) override
            {
                PlayerInfo info = PlayerInfo::Read(bytes);
                bool cutscene = !cinematicsPlaying.empty();
                bool invasions = Cfg.GetInt("AllowInvasions", 1) != 0;
                uint8_t reason = slots.Decide(info.role, now, cutscene, invasions);
                int invaderSlot = slots.InvaderSlotFor(now);
                if (!reason) slots.OnJoined(id, info.role, now);
                std::string verdict = reason ? net::RejectText(static_cast<net::RejectReason>(reason))
                    : info.role == Role::Invader ? "принят, ячейка захватчика " + std::to_string(invaderSlot + 1) : "принят";
                Log("сессия: вход id %d — роль %s, уровень %d: %s", id, RoleName(info.role), info.power.level, verdict.c_str());
                return reason;
            }

            // Хост → помощникам и захватчикам: вернуться в свой мир (причина — в лог и на экран)
            void DismissGhosts(DismissReason reason, bool helpersOnly)
            {
                if (!session || !session->IsHost()) return;
                for (auto& [id, name] : session->Players())
                {
                    Role role = RoleOf(id);
                    if (StoryRole(role) || (helpersOnly && role != Role::Helper)) continue;
                    Log("сессия: «%s» (%s) возвращается в свой мир — %s", name.c_str(), RoleName(role), DismissText(reason));
                    net::ByteWriter w;
                    w.U8(static_cast<uint8_t>(reason));
                    session->Send(id, static_cast<uint8_t>(GameMsg::Dismiss), w, true);
                }
            }

            // Помощник / захватчик: домой — выйти из сессии; OnSessionEnded перезагрузит мир у своего костра (запись сохранений
            // в чужом мире запрещена, поэтому всё, что было в нём, пропадёт вместе с перезагрузкой)
            void GoHome(const char* why)
            {
                Log("сессия: возвращаюсь в свой мир — %s", why);
                goHomeText = std::string(GoHomeText) + "\n" + why;
                Leave(why);
            }

            // Хост: босс побеждён (BP_DeathManager / BP_LandingArea_Boss.BossDefeated) — помощники уходят через несколько секунд
            void OnBossDefeated(UObject* object)
            {
                if (!session || !session->IsHost()) return;
                Log("босс побеждён (%s) — помощники вернутся в свои миры через %.0f с", object && object->Class ? object->Class->GetName().c_str() : "?",
                    BossDismissDelay);
                bossDismissAt = now + BossDismissDelay;
            }

            void Host()
            {
                // Повторное нажатие не пересоздаёт сессию (иначе гости отвалятся); сменить роль — сначала выйти
                if (session && session->IsHost())
                {
                    Log("уже хост — сессия не пересоздаётся (Ctrl+F7 — выйти)");
                    return;
                }
                if (!CreateSession()) return;
                slots.Reset();
                localRole = Role::Partner;
                session->Host(LocalName(), now, LocalInfo(Role::Host));
                Log("сессия: мой уровень %d", PlayerLevel(LocalPawn()));
            }

            void Join(const std::string& addressText)
            {
                if (session && (session->GetState() == net::Session::State::Connecting ||
                                session->GetState() == net::Session::State::Connected))
                {
                    Log("уже подключаюсь или подключён (Ctrl+F7 — выйти)");
                    return;
                }
                if (!CreateSession()) return;
                lastJoinAt = now;
                std::string text = addressText.empty() ? Cfg.Get("JoinAddress", "127.0.0.1") : addressText;
                // Steam без адреса steam:<id> — ищем хоста среди друзей в игре (TickFriendSearch)
                if (steamTransport && text.rfind("steam:", 0) != 0)
                {
                    friendSearchUntil = now + FriendSearchTime;
                    friendSearchNext = now;
                    friendSearchAsked = false;
                    Log("Steam: ищу хоста среди друзей в игре (до %.0f с)", FriendSearchTime);
                    return;
                }
                net::NetAddress address;
                if (!net::NetAddress::Parse(text, static_cast<uint16_t>(Cfg.GetInt("UdpPort", 27777)), address))
                {
                    Log("не понял адрес «%s» (нужно 1.2.3.4[:порт] или steam:<SteamID64>)", text.c_str());
                    return;
                }
                if (steamTransport != (address.kind == net::NetAddress::Kind::Steam))
                {
                    Log("адрес %s не подходит к транспорту %s (Transport в config.txt)", text.c_str(), transport->Name());
                    return;
                }
                JoinAs(address);
            }

            // Подключиться с ролью из настроек (ConfiguredRole) или заданной (знак — помощник, вторжение — захватчик) и своей силой
            void JoinAs(const net::NetAddress& address, int roleOverride = -1)
            {
                localRole = roleOverride >= 0 ? static_cast<Role>(roleOverride) : ConfiguredRole();
                Log("сессия: вхожу как %s, уровень %d", RoleName(localRole), PlayerLevel(LocalPawn()));
                session->Join(address, LocalName(), now, LocalInfo(localRole));
            }

            void Leave(const char* reason = "выход из сессии")
            {
                friendSearchUntil = 0;
                if (session) session->Leave(reason);
            }

            // Lua: главный экран меню снова виден. Гость, который нажал Join и вернулся «Назад» из выбора сохранения, — незаконченный
            // вход сбросить (иначе следующий Join — «уже подключаюсь»). Хост в меню сессию держит (меню сохранений ещё впереди)
            void BackToMainScreen()
            {
                // Вход по кнопке Steam ждёт главного экрана: он появляется только после заставок (тест 13.11: через 31 с после запуска),
                // а до этого меню сохранений не открывается. Экран показан — открыть меню сейчас; это не «Назад»
                if (!InPlayWorld() && steamMenuUntil >= 0)
                {
                    bool opened = OpenLoadGameMenu();
                    Log("Steam: главный экран показан — меню выбора сохранения %s", opened ? "открыто" : "не открылось, жду дальше");
                    if (opened) steamMenuUntil = -1;
                    return;
                }
                if (InPlayWorld() || now - lastJoinAt < JoinMenuGrace || steamJoinHost) return;
                bool joining = session && !session->IsHost() && (session->GetState() == net::Session::State::Connecting ||
                                                                  session->GetState() == net::Session::State::Connected);
                if (!joining && friendSearchUntil <= 0) return;
                Leave("гость вернулся в главное меню — вход отменён");
                Log("сессия: вход отменён — гость вернулся на главный экран");
            }

            // Хост объявляет себя друзьям в rich presence Steam (версия протокола — гость с другой версией не войдёт).
            // Повтор раз в 15 с: игра сама может переписать rich presence
            void TickPresence()
            {
                if (!steamTransport) return;
                bool hosting = session && session->IsHost() && session->IsActive();
                std::string value = hosting ? "host:" + std::to_string(net::ProtocolVersion) : "";
                if (value == presenceSet && (value.empty() || now - presenceAt < 15.0)) return;
                net::SteamTransport::SetPresence(value);
                // Кнопка «Присоединиться к игре» у друзей и «Пригласить в игру» в оверлее хоста
                net::SteamTransport::SetConnect(hosting ? "+ms2join " + std::to_string(net::SteamTransport::LocalSteamId()) : "");
                if (value != presenceSet) Log("Steam: %s", hosting ? "сессия видна друзьям" : "сессия больше не видна друзьям");
                presenceSet = value;
                presenceAt = now;
            }

            // В кооперативе мир не встаёт на паузу (18.11, пользователь: «в меню игра останавливается»): в одиночной игре меню
            // ставит паузу, а у напарника в это время враги бьют замерший фантом, снимки не идут. Пока в сессии ≥ 2 игроков — снимаем
            int noPauseLogs = 0;
            void TickNoPause()
            {
                if (!session || !session->IsActive() || session->Players().size() < 2) return;
                APawn* pawn = LocalPawn();
                if (!pawn || !UGameplayStatics::IsGamePaused(pawn)) return;
                bool ok = UGameplayStatics::SetGamePaused(pawn, false);
                if (noPauseLogs++ < 5) Log("пауза: игра встала на паузу (меню) — в кооперативе снимаю (%s)", ok ? "снята" : "не снялась");
            }

            // Статус в профиле Discord (17.11): одиночная игра / кооп хостом или гостем, сколько игроков, время в сессии.
            // Без имён игроков. Выключатель — DiscordPresence=0 в config.txt; Application ID приложения «Mortal Shell 2 Co-op»
            double lastDiscordAt = -100;
            bool discordStarted = false, discordOff = false, discordWasInSession = false;
            int64_t discordSessionStart = 0;

            void TickDiscord()
            {
                if (discordOff || now - lastDiscordAt < 2.0) return;
                lastDiscordAt = now;
                if (!discordStarted)
                {
                    discordStarted = true;
                    if (Cfg.GetInt("DiscordPresence", 1) == 0)
                    {
                        discordOff = true;
                        Log("Discord: статус в профиле выключен (DiscordPresence=0)");
                        return;
                    }
                    net::discord::Start(Cfg.Get("DiscordAppId", "1572353066458677388"));
                }
                // Мир открыт сам (AutoHost), а в нём никого — для профиля это одиночная игра
                bool inSession = session && session->IsActive() && session->Players().size() > 1;
                if (inSession && !discordWasInSession) discordSessionStart = _time64(nullptr);
                discordWasInSession = inSession;
                // Язык надписей (их видят все, кто смотрит профиль, — Discord их не переводит): DiscordLanguage=auto — как язык
                // игры, ru / en — принудительно. Сейчас переведено на русский; остальные языки — английский
                std::string language = Cfg.Get("DiscordLanguage", "auto");
                if (language == "auto")
                {
                    std::string game = UKismetInternationalizationLibrary::GetCurrentLanguage().ToString();
                    language = game.rfind("ru", 0) == 0 ? "ru" : "en";
                }
                bool ru = language == "ru";
                net::discord::Activity a;
                bool inWorld = InPlayWorld();
                if (inSession)
                {
                    a.details = session->IsHost() ? (ru ? "Кооператив — хост" : "Co-op - hosting") : (ru ? "Кооператив — гость" : "Co-op - guest");
                    a.state = !inWorld ? (ru ? "Загрузка" : "Loading")
                        : ownDown ? (ru ? "Наблюдает за союзником" : "Spectating an ally")
                        : !cinematicsPlaying.empty() ? (ru ? "Смотрит кат-сцену" : "Watching a cutscene")
                        : (ru ? "В мире" : "In the world");
                    a.startUnix = discordSessionStart;
                    a.partySize = static_cast<int>(session->Players().size());
                    a.partyMax = 4;
                }
                else
                {
                    a.details = ru ? "Одиночная игра" : "Playing solo";
                    a.state = inWorld ? (ru ? "В мире" : "In the world") : (ru ? "В главном меню" : "In the main menu");
                }
                if (ru)
                {
                    a.largeText = "MS2Online — онлайн-кооператив";
                    a.modButton = "Скачать кооп-мод";
                    a.discordButton = "Наш Discord";
                }
                net::discord::Set(a);
            }

            // Нажато «Присоединиться к игре» в Steam (или игра запущена из Steam с "+ms2join <SteamID>"): в мире — сразу вход,
            // перенос к хосту — как обычно; в главном меню — вход и выбор своего сохранения, как кнопка Join кооп-меню
            void TickSteamJoin()
            {
                net::SteamTransport::StartJoinListener();
                static bool commandLineChecked = false;
                if (!commandLineChecked && net::SteamTransport::IsAvailable())
                {
                    commandLineChecked = true;
                    char line[1024] = {};
                    WideCharToMultiByte(CP_UTF8, 0, GetCommandLineW(), -1, line, sizeof(line) - 1, nullptr, nullptr);
                    if (uint64_t host = net::SteamTransport::ParseJoin(line))
                    {
                        steamJoinHost = host;
                        steamJoinUntil = now + SteamJoinWait;
                        Log("Steam: игра запущена кнопкой «Присоединиться» к steam:%llu — жду главного меню", static_cast<unsigned long long>(host));
                    }
                }
                uint64_t requested = 0;
                if (net::SteamTransport::PollJoinRequest(requested))
                {
                    steamJoinHost = requested;
                    steamJoinUntil = now + SteamJoinWait;
                    steamJoinNext = now;
                }
                if (!steamJoinHost || now < steamJoinNext) return;
                steamJoinNext = now + 1.0;
                if (now > steamJoinUntil)
                {
                    Log("Steam: вход к steam:%llu отменён — главное меню так и не появилось", static_cast<unsigned long long>(steamJoinHost));
                    steamJoinHost = 0;
                    return;
                }
                if (session && session->IsActive())
                {
                    Log("Steam: «Присоединиться» не выполняю — уже в сессии (%s; Ctrl+F7 — выйти)", session->IsHost() ? "я хост" : "я гость");
                    steamJoinHost = 0;
                    return;
                }
                APawn* pawn = LocalPawn();
                bool inWorld = pawn && InPlayWorld();
                // Главное меню ещё не готово (игра только запустилась) — подождать
                if (!inWorld && !FindLiveObject("WBP_MGT_MainScreen_C")) return;
                uint64_t host = steamJoinHost;
                steamJoinHost = 0;
                Log("Steam: вход к steam:%llu по кнопке Steam (%s)", static_cast<unsigned long long>(host), inWorld ? "я в мире" : "из главного меню");
                forceSteam = true;
                Join("steam:" + std::to_string(host));
                // Меню сохранений — с повторами: сразу после запуска игры главный экран ещё не готов (тест 13.11: «не открылось» через 0.01 с)
                if (!inWorld)
                {
                    steamMenuUntil = now + SteamMenuWait;
                    steamMenuNext = now + 1.0;
                }
            }

            void TickSteamJoinMenu()
            {
                if (steamMenuUntil < 0 || now < steamMenuNext) return;
                steamMenuNext = now + 1.0;
                if (InPlayWorld())
                {
                    steamMenuUntil = -1;  // уже грузится мир — меню не нужно
                    return;
                }
                if (OpenLoadGameMenu())
                {
                    Log("Steam: меню выбора сохранения открыто");
                    steamMenuUntil = -1;
                }
                else if (now > steamMenuUntil)
                {
                    Log("Steam: меню выбора сохранения так и не открылось — выбрать сохранение можно кнопкой «Загрузить игру»");
                    steamMenuUntil = -1;
                }
            }

            void TickFriendSearch()
            {
                if (friendSearchUntil <= 0 || now < friendSearchNext) return;
                friendSearchNext = now + 1.0;
                auto hosts = net::SteamTransport::FriendHosts(!friendSearchAsked);
                friendSearchAsked = true;
                const std::string mine = "host:" + std::to_string(net::ProtocolVersion);
                for (const auto& host : hosts)
                {
                    if (host.presence != mine)
                    {
                        Log("Steam: друг «%s» — хост другой версии мода (%s, у меня %s), пропускаю", host.name.c_str(),
                            host.presence.c_str(), mine.c_str());
                        continue;
                    }
                    friendSearchUntil = 0;
                    if (hosts.size() > 1) Log("Steam: хостов среди друзей %zu — подключаюсь к первому", hosts.size());
                    Log("Steam: нашёл хоста «%s» (steam:%llu), подключаюсь", host.name.c_str(), static_cast<unsigned long long>(host.id));
                    if (session) JoinAs(net::NetAddress::FromSteam(host.id));
                    return;
                }
                if (now >= friendSearchUntil)
                {
                    friendSearchUntil = 0;
                    Log("Steam: хост среди друзей не найден (друг должен быть в игре и нажать «Создать»; "
                        "или JoinAddress=steam:<SteamID64 хоста> в config.txt)");
                }
            }

            // Игра закрывается: только разослать прощание, объекты игры не трогать (движок уже разрушается)
            void Goodbye()
            {
                if (session) session->SendGoodbye();
            }

            // Ctrl+F9 / «ms2 tohost»: гость ещё раз переносится к хосту
            void RequestTeleport()
            {
                if (!session || session->GetState() != net::Session::State::Connected)
                {
                    Log("телепорт к хосту — только для подключённого гостя");
                    return;
                }
                teleportRequested = true;
            }

            // --- общий отдых у костра: начинается, только когда все игроки сессии нажали «отдохнуть» у того же
            // костра, — иначе враги возродились бы в одном мире ---

            // --- двери, ворота, рычаги: у каждого свой мир, и дверь, открытая одним, у другого оставалась закрытой (тест 13.11).
            // Все они — наследники BP_Interaction_C; взаимодействие игрока — событие OnInteractStart (без параметров). У того, кто
            // нажал, оно рассылается по имени актора (одно на всех ПК), у остальных то же событие вызывается у того же актора ---
            static bool MirrorsInteraction(UObject* object)
            {
                UClass* base = BlueprintClass("BP_Interaction_C");
                if (!base || !object->IsA(base)) return false;
                std::string cls = object->Class->GetName();
                // Свои правила или лут у каждого свой: костры, лифты (game\Lifts), сундуки, предметы, диалоги, воспоминания, выход из
                // подземелья; запертые двери с ключом или оплатой — у второго открылось бы окно подтверждения
                static const char* skip[] = { "LandingArea", "Lift", "Elevator", "Chest", "Loot", "Pickup", "Item", "NPC", "Dialogue",
                    "Memory", "Memories", "Investigate", "Examine", "Knock", "Lock", "Merchant", "Shop", "Senser" };
                for (const char* s : skip)
                    if (cls.find(s) != std::string::npos) return false;
                // LeaveDungeon — выход из светоча: вход общий (OnLocalBeaconEnter), значит, и выход
                // Book/Pull/Push/Electric/Puzzle — механизмы подземелий (BP_InteractionPullBook, BP_Electric_StoneGate…), 15.11
                static const char* allow[] = { "Door", "Gate", "Lever", "Bridge", "Statue", "Switch", "Wall", "Floor", "Bell", "Portcullis",
                    "LeaveDungeon", "Book", "Pull", "Push", "Electric", "Puzzle" };
                for (const char* a : allow)
                    if (cls.find(a) != std::string::npos) return true;
                return false;
            }

        public:
            // Из хука, до вызова: BP_Interaction.OnInputEvent_Completed — игрок дожал кнопку взаимодействия. Дальше блупринт сам
            // проверяет ShouldTriggerInteraction и зовёт OnInteractStart, но изнутри своего графа, мимо ProcessEvent: прежний перехват
            // OnInteractStart не срабатывал ни разу (15.11: ни одной строки «взаимодействие замечено» за ~2.5 ч кооператива у тестеров).
            // Поэтому ту же проверку делаем сами и рассылаем, если взаимодействие состоится
            bool DuplicateTarGolemDeath(UObject* actor)
            {
                return session && session->IsHost() && session->Players().size() > 1 && enemies.ObserveTarGolemDeath(actor);
            }

            void OnInteractInput(UObject* object)
            {
                if (replayingInteract || !session || !session->IsActive() || session->Players().size() < 2) return;
                UClass* base = BlueprintClass("BP_Interaction_C");
                if (!base || !object->IsA(base)) return;
                UFunction* check = nullptr;
                for (UStruct* c = object->Class; c && !check; c = c->SuperStruct)
                    check = object->Class->GetFunction(c->GetName().c_str(), "ShouldTriggerInteraction");
                if (!check) return;
                alignas(16) uint8_t params[16] = {};
                object->ProcessEvent(check, params);
                if (!params[0]) return;  // ReturnValue: заперто, нужен ключ и т.п. — у остальных тоже ничего не делаем
                OnLocalInteract(object);
            }

            void OnLocalInteract(UObject* object)
            {
                if (replayingInteract || !session || !session->IsActive() || session->Players().size() < 2) return;
                // Разведка: какие взаимодействия вообще бывают (для белого списка)
                static std::set<std::string> seen;
                if (seen.size() < 60 && seen.insert(object->Class->GetName()).second)
                    Log("взаимодействие замечено: %s (%s)", object->Class->GetName().c_str(), MirrorsInteraction(object) ? "синхронизирую" : "не синхронизирую");
                if (!MirrorsInteraction(object)) return;
                std::string name = object->GetName();
                if (auto it = interactSent.find(name); it != interactSent.end() && now - it->second < 2.0) return;  // одно нажатие — одна рассылка
                interactSent[name] = now;
                net::ByteWriter w;
                w.Str(name);
                session->Broadcast(static_cast<uint8_t>(GameMsg::Interact), w, true);
                Log("взаимодействие: %s (%s) — сообщаю", name.c_str(), object->Class->GetName().c_str());
            }

            // --- светоч: внутренность — отдельная область, её подгружает обработчик телепорта светоча (BPO_STH_Beacon) только у
            // вошедшего, а основной мир на это время выгружается. Хост вошёл первым — у гостя после лифта пустота (13.11). Вход —
            // способность GA_Traversal_EnterBeacon: на кадре OnBeaconEnterNotify она зовёт InitializeEnter() обработчика костра.
            // Вошёл один — у остальных тот же InitializeEnter() у того же костра: их переносит внутрь вместе с ним ---
            static UObject* FindLandingArea(const std::string& name, APawn* around, double maxDistance)
            {
                UClass* cls = BlueprintClass("BP_LandingAreaBase_C");
                if (!cls) return nullptr;
                UObject* best = nullptr;
                double bestDist = maxDistance * maxDistance;
                FVector from = around ? around->K2_GetActorLocation() : FVector{};
                for (int i = 0; i < UObject::GObjects->Num(); i++)
                {
                    UObject* object = UObject::GObjects->GetByIndex(i);
                    if (!object || object->IsDefaultObject() || !object->IsA(cls)) continue;
                    if (!name.empty())
                    {
                        if (object->GetName() == name) return object;
                        continue;
                    }
                    FVector p = static_cast<AActor*>(object)->K2_GetActorLocation();
                    double d = (p.X - from.X) * (p.X - from.X) + (p.Y - from.Y) * (p.Y - from.Y) + (p.Z - from.Z) * (p.Z - from.Z);
                    if (d < bestDist)
                    {
                        bestDist = d;
                        best = object;
                    }
                }
                return best;
            }

            void OnLocalBeaconEnter()
            {
                // Переносы ведёт хост (v37): вход гостя хоста не тянет — иначе хост, сам вошедший первым, входил бы ещё раз
                if (replayingBeacon || !session || !session->IsActive() || !session->IsHost() || session->Players().size() < 2) return;
                APawn* pawn = LocalPawn();
                UObject* area = pawn ? FindLandingArea("", pawn, 3000.0) : nullptr;
                if (!area)
                {
                    Log("светоч: вход, но костра рядом не нашёл — другим не сообщаю");
                    return;
                }
                net::ByteWriter w;
                w.Str(area->GetName());
                session->Broadcast(static_cast<uint8_t>(GameMsg::BeaconEnter), w, true);
                Log("светоч: вхожу у %s — сообщаю", area->GetName().c_str());
            }

            void OnRemoteBeaconEnter(const std::string& name)
            {
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld()) return;
                if (now - campDungeonAt < 30.0)
                {
                    Log("светоч: хост вошёл у %s — я уже вхожу пунктом меню", name.c_str());
                    return;
                }
                if (campPending.action == "Dungeon") campPending = {};  // меню у гостя не открылось — входим напрямую
                UObject* area = FindLandingArea(name, nullptr, 0);
                // TeleportHandlerObject (UBPO_STH_Beacon_C*) — BP_LandingAreaBase +0x538 по SDK; класса обработчика в SDK нет
                UObject* handler = area ? *reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(area) + 0x538) : nullptr;
                UFunction* function = nullptr;
                for (UStruct* c = handler ? handler->Class : nullptr; c && !function; c = c->SuperStruct)
                    function = handler->Class->GetFunction(c->GetName().c_str(), "InitializeEnter");
                if (!function)
                {
                    Log("светоч: вход у %s — %s, не вхожу", name.c_str(), !area ? "костёр не загружен" : !handler ? "нет обработчика" : "нет InitializeEnter");
                    return;
                }
                alignas(16) uint8_t params[64] = {};
                replayingBeacon = true;
                handler->ProcessEvent(function, params);
                replayingBeacon = false;
                Log("светоч: вхожу у %s вслед за другим игроком", name.c_str());
            }

            void OnRemoteInteract(const std::string& name)
            {
                UObject* target = nullptr;
                UClass* base = BlueprintClass("BP_Interaction_C");
                for (int i = 0; base && i < UObject::GObjects->Num() && !target; i++)
                {
                    UObject* object = UObject::GObjects->GetByIndex(i);
                    if (object && !object->IsDefaultObject() && object->IsA(base) && object->GetName() == name) target = object;
                }
                if (!target)
                {
                    Log("взаимодействие: %s у меня не загружено — пропускаю", name.c_str());
                    return;
                }
                UFunction* function = nullptr;
                for (UStruct* c = target->Class; c && !function; c = c->SuperStruct)
                    function = target->Class->GetFunction(c->GetName().c_str(), "OnInteractStart");
                if (!function) return;
                alignas(16) uint8_t params[64] = {};
                replayingInteract = true;
                interactSent[name] = now;  // своё событие от повтора не рассылать
                target->ProcessEvent(function, params);
                replayingInteract = false;
                Log("взаимодействие: %s — повторено по другому игроку", name.c_str());
            }

            // --- кат-сцены: сюжет общий (решение 15.11) — сюжетная кат-сцена хоста запускается и у гостя, в его мире и с
            // последствиями в его сохранении. Сцены ведёт актор уровня BP_CinematicPlayer; старт у него бывает от зоны, события,
            // взаимодействия или появления, и всё это вызовы внутри блупринта (хуку не видны) — поэтому хост раз в секунду
            // смотрит, у кого из них идёт сцена (CutsceneActor играет), и шлёт имя актора (одно на всех ПК) ---
            void TickCinematics()
            {
                if (now - lastCinematicScan < 1.0) return;
                lastCinematicScan = now;
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld()) return;
                TickPendingCinematics();
                for (size_t i = 0; i < cinematicProbes.size();)
                    if (now >= cinematicProbes[i].first)
                    {
                        LogCharacterProbe(cinematicProbes[i].second.c_str());
                        cinematicProbes.erase(cinematicProbes.begin() + i);
                    }
                    else i++;
                std::set<std::string> playing;
                for (AActor* player : CinematicPlayers(pawn))
                    if (CinematicPlaying(player)) playing.insert(player->GetName());
                for (const std::string& name : playing)
                {
                    if (cinematicsPlaying.count(name)) continue;
                    bool tell = session->IsHost() && session->Players().size() >= 2 && now - cinematicStartedByHost[name] > 30.0;
                    Log("кат-сцена: у меня началась %s%s", name.c_str(), tell ? " — сообщаю гостям" : "");
                    LogCharacterProbe(("началась " + name).c_str());
                    if (!tell) continue;
                    net::ByteWriter w;
                    w.Str(name);
                    for (AActor* player : CinematicPlayers(pawn))
                        if (player->GetName() == name)
                        {
                            FVector p = player->K2_GetActorLocation();  // по ней гость найдёт сцену, если имя у него другое
                            w.F32(static_cast<float>(p.X));
                            w.F32(static_cast<float>(p.Y));
                            w.F32(static_cast<float>(p.Z));
                            break;
                        }
                    session->Broadcast(static_cast<uint8_t>(GameMsg::Cinematic), w, true);
                }
                for (const std::string& name : cinematicsPlaying)
                    if (!playing.count(name))
                    {
                        Log("кат-сцена: у меня закончилась %s", name.c_str());
                        skipVotes.clear();  // голоса за пропуск — только к идущей сцене
                        skipVotesAt = -1;
                        LogCharacterProbe(("закончилась " + name).c_str());
                        for (int delay : { 3, 15, 60 })
                            cinematicProbes.emplace_back(now + delay, std::to_string(delay) + " с после " + name);
                    }
                cinematicsPlaying = std::move(playing);
                // Сцена закончилась — ещё 5 с без спавнеров: игра после сцены сама ставит врагов (поражение от босса → его смерть)
                if (!cinematicsPlaying.empty()) cinematicQuietUntil = now + 5.0;
                enemies.SetSpawnersPaused(now < cinematicQuietUntil);
            }

            // --- костры: зажигание (восстановление) и очищение светоча (16.11: у хоста зажжён, у гостя нет — и после смерти хост
            // появлялся у старого костра). Оба — вызовы внутри блупринта (HandleBeaconRevitalize → Unlock, CleanseBeacon → Cleanse),
            // хуку не видны: раз в секунду смотрим состояние загруженных костров и рассылаем новое; первый взгляд — не изменение ---
            static const char* CampfireStateText(uint8_t state)
            {
                return (state & 3) == 3 ? "зажжён и очищен" : (state & 2) ? "очищен" : (state & 1) ? "зажжён" : "не зажжён";
            }

            void ApplyCampfire(AActor* area, const std::string& name, uint8_t state)
            {
                uint8_t need = state & ~LandingAreaState(area) & 3;
                if (!need)
                {
                    Log("костёр: %s — у меня уже %s", name.c_str(), CampfireStateText(state));
                    return;
                }
                campfireApplied[name] |= need;
                bool ok = true;
                if (need & 1) ok = UnlockLandingArea(area) && ok;
                if (need & 2) ok = CleanseLandingArea(area) && ok;
                Log("костёр: %s — повторяю у себя: %s%s", name.c_str(), CampfireStateText(need), ok ? "" : " (нет функции)");
            }

            void TickCampfires()
            {
                if (now - lastCampfireScan < 1.0) return;
                lastCampfireScan = now;
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld() || session->Players().size() < 2) return;
                uint32_t world = WorldHash();
                if (world != campfireWorld)
                {
                    campfireStates.clear();
                    campfireWorld = world;
                }
                for (AActor* area : LandingAreas(pawn))
                {
                    std::string name = area->GetName();
                    auto pending = pendingCampfires.find(name);
                    if (pending != pendingCampfires.end())
                    {
                        uint8_t state = pending->second;
                        pendingCampfires.erase(pending);
                        ApplyCampfire(area, name, state);
                    }
                    uint8_t state = LandingAreaState(area);
                    auto it = campfireStates.find(name);
                    if (it == campfireStates.end())
                    {
                        campfireStates[name] = state;
                        continue;
                    }
                    uint8_t added = state & ~it->second;
                    it->second = state;
                    if (!added) continue;
                    if ((campfireApplied[name] & added) == added)
                    {
                        Log("костёр: %s у меня %s — повтор по другому игроку", name.c_str(), CampfireStateText(added));
                        continue;
                    }
                    // Помощник и захватчик чужой мир не меняют: их костры хосту не передаются
                    if (!OwnStory()) continue;
                    Log("костёр: %s у меня %s — сообщаю", name.c_str(), CampfireStateText(added));
                    net::ByteWriter w;
                    w.Str(name);
                    w.U8(state);
                    session->Broadcast(static_cast<uint8_t>(GameMsg::Campfire), w, true);
                }
            }

            // --- разрушаемые предметы (16.11: гость разбил тележки, у хоста целы). Из хука: удар по предмету (SpartaApplyHit) —
            // разбился от моего удара → сообщаем; у остальных — CustomBreak того же актора (имя одно на всех ПК) ---
            bool replayingBreak = false;

            void OnBreakableHit(UObject* object, UFunction* function, void* params, bool brokenBefore)
            {
                if (replayingBreak || !session || !session->IsActive() || session->Players().size() < 2) return;
                if (brokenBefore || !BreakableBroken(static_cast<AActor*>(object))) return;
                APawn* own = LocalPawn();
                AActor** instigator = static_cast<AActor**>(FunctionParam(function, params, "Instigator"));
                AActor* who = instigator ? *instigator : nullptr;
                if (!own || !who || (who != own && who->Owner != own && who->Instigator != own)) return;  // разбил враг или фантом — у каждого свой
                auto* hit = static_cast<FHitResult*>(FunctionParam(function, params, "HitResult"));
                FVector at = hit ? FVector{ hit->ImpactPoint.X, hit->ImpactPoint.Y, hit->ImpactPoint.Z } : static_cast<AActor*>(object)->K2_GetActorLocation();
                std::string name = object->GetName();
                Log("разрушаемое: %s разбито моим ударом — сообщаю", name.c_str());
                net::ByteWriter w;
                w.Str(name);
                w.F32(static_cast<float>(at.X));
                w.F32(static_cast<float>(at.Y));
                w.F32(static_cast<float>(at.Z));
                session->Broadcast(static_cast<uint8_t>(GameMsg::Breakable), w, true);
            }

            // Удар по предмету хуку не виден (16.11 через Steam: ни одного SpartaApplyHit — вызов внутри блупринта оружия), поэтому
            // раз в секунду смотрим, какие загруженные предметы разбились; первый взгляд — не изменение. Ключ — индекс объекта
            // (имя спрашиваем только у разбившегося). Разбитое по другому игроку обратно не шлём
            double lastBreakableScan = 0;
            uint32_t breakableWorld = 0;
            std::map<int32_t, std::pair<AActor*, bool>> breakableStates;
            std::set<int32_t> brokenByRemote;  // индексы предметов, разбитых по сообщению другого игрока

            void TickBreakables()
            {
                if (now - lastBreakableScan < 1.0) return;
                lastBreakableScan = now;
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld() || session->Players().size() < 2) return;
                uint32_t world = WorldHash();
                if (world != breakableWorld)
                {
                    breakableStates.clear();
                    breakableWorld = world;
                }
                for (AActor* actor : Breakables(pawn))
                {
                    bool broken = BreakableBroken(actor);
                    auto it = breakableStates.find(actor->Index);
                    if (it == breakableStates.end() || it->second.first != actor)
                    {
                        breakableStates[actor->Index] = { actor, broken };
                        continue;
                    }
                    bool was = it->second.second;
                    it->second.second = broken;
                    if (!broken) brokenByRemote.erase(actor->Index);  // снова цел (отдых) — дальше снова свой
                    if (was || !broken || brokenByRemote.count(actor->Index)) continue;
                    std::string name = actor->GetName();
                    FVector at = actor->K2_GetActorLocation();
                    Log("разрушаемое: %s разбито у меня — сообщаю", name.c_str());
                    net::ByteWriter w;
                    w.Str(name);
                    w.F32(static_cast<float>(at.X));
                    w.F32(static_cast<float>(at.Y));
                    w.F32(static_cast<float>(at.Z));
                    session->Broadcast(static_cast<uint8_t>(GameMsg::Breakable), w, true);
                }
            }

            void OnRemoteBreakable(uint8_t fromId, const std::string& name, const float at[3])
            {
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld()) return;
                AActor* target = nullptr;
                for (AActor* candidate : Breakables(pawn))
                    if (candidate->GetName() == name) target = candidate;
                const char* skip = !target ? "у меня не загружено" : BreakableBroken(target) ? "у меня уже разбито" : nullptr;
                if (skip)
                {
                    Log("разрушаемое: %s разбито другим игроком — %s", name.c_str(), skip);
                    return;
                }
                // Кто бил — фантом этого игрока (по нему игра направляет разлёт), нет фантома — свой персонаж
                AActor* instigator = pawn;
                auto it = remotes.find(fromId);
                if (it != remotes.end() && it->second.puppet.Actor()) instigator = it->second.puppet.Actor();
                brokenByRemote.insert(target->Index);  // опрос не отправит его обратно
                replayingBreak = true;
                bool ok = BreakBreakable(target, instigator, at);
                replayingBreak = false;
                Log("разрушаемое: %s разбито другим игроком — %s", name.c_str(), ok ? "разбиваю у себя" : "нет функции CustomBreak");
            }

            void OnRemoteCampfire(const std::string& name, uint8_t state)
            {
                APawn* pawn = LocalPawn();
                AActor* area = nullptr;
                if (pawn && InPlayWorld())
                    for (AActor* candidate : LandingAreas(pawn))
                        if (candidate->GetName() == name) area = candidate;
                if (!area)
                {
                    pendingCampfires[name] |= state;
                    Log("костёр: %s у другого игрока %s — у меня не загружен, повторю, когда загрузится", name.c_str(), CampfireStateText(state));
                    return;
                }
                ApplyCampfire(area, name, state);
            }

            // --- пропуск кат-сцены голосованием (16.11): «пропустить» (OnSkipEvent от виджета WBP_SkipInput) у игрока — только голос;
            // хост считает голоса, все нажали — пропуск у всех. Имена сцен могут различаться (сцена, созданная игрой на ходу, —
            // TarGolem 16.11), поэтому пропускаем сцену с тем же именем, а нет такой — любую, что идёт у меня ---
            bool replayingSkip = false;
            std::set<uint8_t> skipVotes;
            double skipVotesAt = -1;

            void SendSkip(uint8_t to, const std::string& name, uint8_t kind)
            {
                net::ByteWriter w;
                w.Str(name);
                w.U8(kind);
                w.U8(static_cast<uint8_t>(skipVotes.size()));
                w.U8(static_cast<uint8_t>(session->IsHost() ? SkipVotesNeeded() : session->Players().size()));
                if (to == net::InvalidId) session->Broadcast(static_cast<uint8_t>(GameMsg::CinematicSkip), w, true);
                else session->Send(to, static_cast<uint8_t>(GameMsg::CinematicSkip), w, true);
            }

            void ShowSkipCount(size_t votes, size_t needed)
            {
                campHint = "Skip: " + std::to_string(votes) + "/" + std::to_string(needed) + " - waiting for the other players";
                campHintUntil = now + 6.0;
            }

            // Голосуют только живые: погибший сцену не видит и проголосовать не может (тестер 16.11: гость мёртв — пропуск у хоста
            // так и не набрал 2 из 2). Голос погибшего, отданный раньше, тоже не нужен
            size_t SkipVotesNeeded()
            {
                size_t needed = ownDown ? 0 : 1;
                for (auto& [id, remote] : remotes)
                    if (!remote.down) needed++;
                return needed > 0 ? needed : 1;
            }

            // Хост: голос игрока id
            void HostSkipVote(uint8_t id, const std::string& name)
            {
                if (skipVotesAt >= 0 && now - skipVotesAt > 120.0) skipVotes.clear();  // голоса старой сцены
                skipVotesAt = now;
                skipVotes.insert(id);
                std::erase_if(skipVotes, [&](uint8_t voter) { auto it = remotes.find(voter); return it != remotes.end() && it->second.down; });
                size_t needed = SkipVotesNeeded();
                Log("кат-сцена: пропуск — голос id %d, %zu из %zu", id, skipVotes.size(), needed);
                if (skipVotes.size() < needed)
                {
                    ShowSkipCount(skipVotes.size(), needed);
                    SendSkip(net::InvalidId, name, 2);
                    return;
                }
                SendSkip(net::InvalidId, name, 1);
                skipVotes.clear();
                skipVotesAt = -1;
                SkipCinematicHere(name);
            }

            void SkipCinematicHere(const std::string& name)
            {
                APawn* pawn = LocalPawn();
                if (!pawn || !InPlayWorld()) return;
                AActor* target = nullptr;
                for (AActor* player : CinematicPlayers(pawn))
                    if (CinematicPlaying(player) && (!target || player->GetName() == name)) target = player;
                UFunction* function = target ? target->Class->GetFunction("BP_CinematicPlayer_C", "OnSkipEvent") : nullptr;
                if (!function)
                {
                    Log("кат-сцена: пропуск всеми — у меня сцена не идёт");
                    return;
                }
                alignas(16) uint8_t params[64] = {};
                replayingSkip = true;
                target->ProcessEvent(function, params);
                replayingSkip = false;
                campHintUntil = 0;
                Log("кат-сцена: пропуск всеми — пропускаю %s", target->GetName().c_str());
            }

            // Из хука: игрок дожал «пропустить». true — оригинал не вызывать (голос отдан, ждём остальных)
            bool OnLocalSkip(UObject* player)
            {
                if (replayingSkip || !session || !session->IsActive() || session->Players().size() < 2) return false;
                std::string name = player->GetName();
                if (session->IsHost()) HostSkipVote(session->LocalId(), name);
                else
                {
                    Log("кат-сцена: пропуск — мой голос хосту (%s)", name.c_str());
                    ShowSkipCount(1, session->Players().size());
                    SendSkip(net::HostId, name, 0);
                }
                return true;
            }

            void OnRemoteSkip(uint8_t fromId, const std::string& name, uint8_t kind, uint8_t votes, uint8_t needed)
            {
                if (session->IsHost())
                {
                    if (kind == 0) HostSkipVote(fromId, name);
                    return;
                }
                if (fromId != net::HostId) return;
                if (kind == 1) SkipCinematicHere(name);
                else if (kind == 2) ShowSkipCount(votes, needed);
            }

            // Сцена хоста, пока я мёртв (16.11, тестер: гость погиб на TarGolem — финальная сцена с потерей оболочки рыцаря не
            // проигралась, сюжет у гостя не сдвинулся, играла музыка босса): показать, когда вернусь в мир живым
            struct PendingCinematic
            {
                std::string name;
                bool hasAt = false;
                float at[3] = {};
                double since = 0;
            };
            std::vector<PendingCinematic> pendingCinematics;

            void TickPendingCinematics()
            {
                if (pendingCinematics.empty() || ownDown || spectate.active || !LocalPawn() || !InPlayWorld()) return;
                std::vector<PendingCinematic> pending = std::move(pendingCinematics);
                pendingCinematics.clear();
                for (const PendingCinematic& p : pending)
                {
                    Log("кат-сцена: я снова в мире — показываю пропущенную %s (ждала %.0f с)", p.name.c_str(), now - p.since);
                    OnRemoteCinematic(p.name, p.hasAt, p.at);
                }
            }

            // Актор сцены по имени; нет такого (сцена, созданная на ходу, — имена у ПК разные, TarGolem 16.11) — ближайший к точке
            // актора хоста в 30 м, ещё не просмотренный
            AActor* FindCinematic(APawn* pawn, const std::string& name, bool hasAt, const float at[3])
            {
                AActor* nearest = nullptr;
                double best = 3000.0 * 3000.0;
                for (AActor* player : CinematicPlayers(pawn))
                {
                    if (player->GetName() == name) return player;
                    if (!hasAt) continue;
                    FVector p = player->K2_GetActorLocation();
                    double d = (p.X - at[0]) * (p.X - at[0]) + (p.Y - at[1]) * (p.Y - at[1]) + (p.Z - at[2]) * (p.Z - at[2]);
                    if (d < best && !CinematicWatched(player))
                    {
                        best = d;
                        nearest = player;
                    }
                }
                if (nearest) Log("кат-сцена: %s у меня нет — беру ближайшую к месту у хоста: %s (%.0f см)", name.c_str(), nearest->GetName().c_str(), sqrt(best));
                return nearest;
            }

            // Сцена хоста, которой у меня нет, потому что игра создаёт её на ходу из события у самого игрока: финальная сцена
            // TarGolem появляется, когда босс выбивает игрока из оболочки (у хоста выбило хоста — у гостя сцены не было,
            // оболочка рыцаря у гостя осталась; 17.11 через Steam). Повторяем причину: тот же удар этого врага, сильнее запаса
            // оболочки — игра у меня сама проводит сценарное выбивание и сцену. Только в оболочке: в истинном обличии такой удар убил бы
            PlayerHitMsg lastHitOnMe;
            bool lastHitOnMeValid = false;

            bool TryScriptedKnockout(const std::string& name)
            {
                APawn* pawn = LocalPawn();
                if (!pawn || !pawn->IsA(ASpartaCharacter::StaticClass()) || !lastHitOnMeValid) return false;
                // 18.11: последним по гостю бил не TarGolem — выбивание не повторялось. Берём ближайшую копию TarGolem в 60 м,
                // а удар — образцом последнего удара любого врага (класс удара и эффект; урон и реакцию ставим свои)
                ASpartaCharacter* copy = nullptr;
                if (UClass* golem = BlueprintClass("BP_TarGolem_C"))
                {
                    TArray<AActor*> found;
                    UGameplayStatics::GetAllActorsOfClass(pawn, golem, &found);
                    FVector own = pawn->K2_GetActorLocation();
                    double best = 6000.0 * 6000.0;
                    for (int i = 0; i < found.Num(); i++)
                    {
                        AActor* a = found[i];
                        if (!a || enemies.ClientIdOf(a) == 0) continue;
                        FVector p = a->K2_GetActorLocation();
                        double d = (p.X - own.X) * (p.X - own.X) + (p.Y - own.Y) * (p.Y - own.Y) + (p.Z - own.Z) * (p.Z - own.Z);
                        if (d < best)
                        {
                            best = d;
                            copy = static_cast<ASpartaCharacter*>(a);
                        }
                    }
                }
                if (!copy)
                {
                    Log("кат-сцена: %s у меня нет; сценарное выбивание не повторяю — копии TarGolem рядом нет", name.c_str());
                    return false;
                }
                auto* own = static_cast<ASpartaCharacter*>(pawn);
                USpartaHealthSet* set = own->HealthComponent ? own->HealthComponent->HealthSet : nullptr;
                if (!set || GameplayTagCount(pawn, "Character.State.Shell") == 0)
                {
                    Log("кат-сцена: %s у меня нет; сценарное выбивание не повторяю — я не в оболочке", name.c_str());
                    return false;
                }
                HitData hit = lastHitOnMe.hit;
                hit.damage = set->ShellHealth.CurrentValue + 50.0f;
                hit.rawDamage = hit.damage;
                hit.reaction = "Event.Reaction.Hit.Flyback";
                Log("кат-сцена: %s у меня нет — повторяю причину: удар %s по мне на %.0f (запас оболочки %.0f)", name.c_str(),
                    copy->GetName().c_str(), hit.damage, set->ShellHealth.CurrentValue);
                ApplyRemoteHit(pawn, copy, hit, false, true);
                return true;
            }

            void OnRemoteCinematic(const std::string& name, bool hasAt, const float at[3])
            {
                APawn* pawn = LocalPawn();
                const char* skip = nullptr;
                AActor* target = nullptr;
                if (!pawn || !InPlayWorld())
                    skip = "я не в мире";
                else if (ownDown || spectate.active)
                {
                    skip = "мой персонаж погиб — покажу, когда вернусь";
                    PendingCinematic p;
                    p.name = name;
                    p.hasAt = hasAt;
                    if (hasAt) std::copy(at, at + 3, p.at);
                    p.since = now;
                    pendingCinematics.push_back(p);
                }
                else
                {
                    target = FindCinematic(pawn, name, hasAt, at);
                    if (!target)
                        skip = TryScriptedKnockout(name) ? "у меня её нет — запускаю причину сцены" : "у меня такой сцены нет (не загружена или создаётся на ходу)";
                    else if (CinematicPlaying(target))
                        skip = "она у меня уже идёт";
                    else if (CinematicWatched(target))
                        skip = "у меня она уже просмотрена";
                }
                if (skip)
                {
                    Log("кат-сцена: хост начал %s — не запускаю: %s", name.c_str(), skip);
                    return;
                }
                cinematicStartedByHost[name] = now;
                bool ok = StartCinematic(target);
                Log("кат-сцена: хост начал %s — %s", name.c_str(), ok ? "запускаю у себя" : "нет функции запуска");
            }

            // Из хука ProcessEvent (событие костра RestEventFunction): true — отдых отложен, оригинал не вызывать
            bool InterceptRest(UObject* area, UFunction* function, void* params)
            {
                if (replayingCall || !session || !session->IsActive() || session->Players().size() < 2) return false;
                // Помощник и захватчик в чужом мире не отдыхают
                if (!OwnStory())
                {
                    Log("отдых: я %s — в чужом мире отдыхать нельзя", RoleName(localRole));
                    ShowCampHint("GhostNoRestText", GhostNoRestText);
                    return true;
                }
                // Хост без напарников (только помощники и захватчики): отдыхает сам, как в одиночной игре, а призраки уходят домой
                if (session->IsHost() && StoryPlayers() < 2)
                {
                    DismissGhosts(DismissReason::HostRested, false);
                    return false;
                }
                Capture(localRest, area, function, params, area->GetName());
                Log("отдых: %s — жду остальных игроков у этого костра", localRest.name.c_str());
                // Точка возрождения этого костра — погибшим: у них костёр может быть не загружен (см. StartRest)
                std::string point = LandingAreaUniqueId(static_cast<AActor*>(area));
                if (!point.empty())
                {
                    respawnPoints[localRest.name] = point;
                    net::ByteWriter w;
                    w.Str(localRest.name);
                    w.Str(point);
                    session->Broadcast(static_cast<uint8_t>(GameMsg::RespawnPoint), w, true);
                }
                SetRestReady(session->LocalId(), localRest.name);
                return true;
            }

            std::map<std::string, std::string> respawnPoints;
            bool bothDown = false;  // гость: были моменты, когда мертвы и я, и хост (тогда после возвращения — перенос к хосту)  // костёр → его точка возрождения (UniqueID), от отдыхающих

            // --- меню костра ведёт хост (v37): отдых общий, поэтому меню открыто у обоих; выйти из него, уйти в светоч или
            // переместиться — по хосту, иначе миры расходятся (меню хоста останавливает его врагов, перенос перезагружает мир
            // только у одного). Гостю пункты переноса и выход, пока хост в меню, закрыты — он идёт следом сам ---
            bool CampCoop() const { return session && session->IsActive() && OwnStory() && StoryPlayers() >= 2; }

            void ShowCampHint(const char* key, const char* text)
            {
                campHint = Cfg.Get(key, text);
                campHintUntil = now + 3.0;  // коротко: не мешать игре
            }

            void SendCampAction(const std::string& action, UObject* area, const std::string& arg, uint8_t input)
            {
                net::ByteWriter w;
                w.Str(action);
                w.Str(area ? area->GetName() : "");
                w.Str(arg);
                w.U8(input);
                session->Broadcast(static_cast<uint8_t>(GameMsg::CampAction), w, true);
                if (action != "Open" && action != "Close") campActionSentAt = now;
                Log("костёр: %s%s%s — сообщаю гостям", action.c_str(), arg.empty() ? "" : " → ", arg.c_str());
            }

            // Из хука, до вызова: пункт меню костра подтверждён (NavigableWidget, NavigableIndex, Input). true — не пускать
            bool OnLandingConfirm(UObject* menu, void* params)
            {
                if (campReplaying || !params || !CampCoop()) return false;
                UObject* widget = *static_cast<UObject**>(params);
                std::string id = widget ? NavigableId(widget) : "";
                uint8_t input = static_cast<uint8_t*>(params)[12];
                if (session->IsHost())
                {
                    // Быстрое перемещение и возврат в убежище хоста видны по способности перемещения (OnTravelAbility)
                    if (id == "Dungeon" && input == LandingConfirmInput) SendCampAction(id, GetObjectProperty(menu, "AssociatedLandingArea"), "", input);
                    return false;
                }
                bool travel = id == "Dungeon" || id == "FastTravel" || id == "HUB";
                if (input != LandingConfirmInput || (!travel && !(id == "Leave" && hostInCampMenu))) return false;
                Log("костёр: пункт %s — у гостя его ведёт хост, не пускаю", id.c_str());
                if (travel)
                    ShowCampHint("CampTravelText", CampTravelText);
                else
                    ShowCampHint("CampLeaveText", CampLeaveText);
                return true;
            }

            // Из хука: «назад» в меню костра. true — не пускать (гость, хост ещё в меню)
            bool OnLandingBack()
            {
                if (campReplaying || !CampCoop() || session->IsHost() || !hostInCampMenu) return false;
                Log("костёр: выход — вместе с хостом, жду его");
                ShowCampHint("CampLeaveText", CampLeaveText);
                return true;
            }

            // Из хука: BP_LandingAreaBase.OnMenuCloseStarted — хост вышел из меню (пунктом Leave или «назад»)
            void OnLandingMenuClose(UObject* area)
            {
                if (!CampCoop() || !session->IsHost()) return;
                if (now - campActionSentAt < 5.0) return;  // меню закрыл перенос — гости повторяют сам перенос
                SendCampAction("Close", area, "", LandingConfirmInput);
            }

            // Из хука: способность перемещения хоста (GA_Traversal_FastTravel_HUB: быстрое перемещение, возврат в убежище) —
            // точка возрождения уже выставлена меню, по ней гости перенесутся туда же
            void OnTravelAbility(UObject* ability)
            {
                // GA_Traversal_FastTravel_HUB (меню костра) и наследники: _LoseGloom — Mether's Breath, «вернуться в Marrow Keep»
                // из любого места (GA_Executable_ReturnHUB: точка возрождения = GetHUBPlayerStart, потом эта способность)
                if (!CampCoop() || ability->Class->GetName().rfind("GA_Traversal_FastTravel", 0) != 0) return;
                if (!session->IsHost())
                {
                    // Гостю перемещаться самому нельзя (пункты меню и Mether's Breath закрыты, OnGuestReturnHub); если всё же
                    // прошло — только в лог: после перезагрузки мира перенос к хосту вернёт его. Своё — под campReplaying
                    if (!campReplaying) Log("костёр: гость переместился сам (%s) — запрет не сработал", ability->Class->GetName().c_str());
                    return;
                }
                APawn* pawn = LocalPawn();
                std::string target = pawn ? RespawnPlayerStart(pawn) : "";
                if (target.empty() || target == "None")
                {
                    Log("костёр: перемещение хоста, но точки возрождения нет — гостям не сообщаю");
                    return;
                }
                SendCampAction("FastTravel", nullptr, target, 0);
            }

            // Mether's Breath (BP_Behavior_ReturnHUB: «вернуться в Marrow Keep» из любого места) гостю закрыт: он в мире хоста,
            // уйти один — разойтись мирами. Из хука: true — гость в сессии, предмет не применять (CanUse → нет, Execute — не пускать)
            bool BlockGuestReturnHub(bool execute)
            {
                if (!CampCoop() || session->IsHost()) return false;
                if (execute)
                {
                    Log("костёр: гость применяет Mether's Breath — в кооперативе нельзя, не пускаю");
                    ShowCampHint("CampTravelText", CampTravelText);
                }
                return true;
            }

            void OnRemoteCampAction(const std::string& action, const std::string& area, const std::string& arg, uint8_t input)
            {
                if (action == "Ready")
                {
                    restCount = arg;  // счётчик ожидания отдыха, на меню не влияет
                    return;
                }
                Log("костёр: хост — %s%s%s%s", action.c_str(), area.empty() ? "" : (" у " + area).c_str(),
                    arg.empty() ? "" : " → ", arg.c_str());
                if (action == "Open")
                {
                    hostInCampMenu = true;
                    return;
                }
                hostInCampMenu = false;
                if (action == "FastTravel" && (spectate.active || ownDown))
                {
                    // Погибший вернётся перезагрузкой у своего костра — пусть это будет точка, куда ушёл хост
                    APawn* pawn = LocalPawn();
                    bool set = pawn && SetRespawnPlayerStart(pawn, arg);
                    Log("костёр: погиб — точка возрождения %s %s", arg.c_str(), set ? "принята" : "не принята");
                    if (spectate.active) ScheduleDeathReplay();
                    return;
                }
                campPending = {};
                campPending.action = action;
                campPending.area = area;
                campPending.arg = arg;
                campPending.input = input;
                // Выход ждёт, пока гость закончит в подменю (прокачка и т.п.); вход в светоч без меню — по BeaconEnter
                campPending.deadline = now + (action == "Close" ? 120.0 : action == "FastTravel" ? 15.0 : 10.0);
            }

            // Из вызова своего контроллера (не изнутри тика: перенос перезагружает мир)
            void TryCampAction(UObject* outer)
            {
                APawn* pawn = LocalPawn();
                if (!pawn || outer != pawn->Controller || now < campPending.nextTry) return;
                campPending.nextTry = now + 0.2;
                UObject* menu = OpenLandingMenu();  // перебор всех объектов — без меню пробуем реже
                if (!menu) campPending.nextTry = now + 0.5;
                bool shown = menu && WidgetShown(menu);  // скрыто — открыто подменю (прокачка, снаряжение)
                if (campPending.action == "FastTravel")
                {
                    if (campPending.stage == 0 && menu)
                    {
                        if (!shown)
                        {
                            if (now < campPending.deadline - 5.0) return;  // открыто подменю — ждём, пока гость его закроет
                        }
                        else
                        {
                            campReplaying = true;
                            ConfirmLandingOption(menu, "Leave", LandingConfirmInput);
                            campReplaying = false;
                            campPending.stage = 1;
                            campPending.stageAt = now;
                            Log("костёр: перемещение вслед за хостом — сначала закрываю своё меню");
                            return;
                        }
                    }
                    else if (campPending.stage == 1 && menu && now - campPending.stageAt < 2.5)
                        return;  // меню гаснет (~1.5 с)
                    std::string target = campPending.arg;
                    campPending = {};
                    campReplaying = true;  // своя способность перемещения — не «ушёл сам» (OnTravelAbility)
                    bool started = FastTravelTo(pawn, target);
                    campReplaying = false;
                    Log("костёр: перемещаюсь вслед за хостом к %s (%s)", target.c_str(), started ? "начато" : "не вышло");
                    return;
                }
                if (now > campPending.deadline)
                {
                    Log("костёр: %s хоста не повторил — %s", campPending.action.c_str(), menu ? "меню занято подменю" : "моё меню не открыто");
                    campPending = {};
                    return;
                }
                if (menu && !shown && campPending.action == "Close" && campPending.stage == 0)
                {
                    campPending.stage = 1;  // один раз: хост ушёл, а гость в подменю — выйдет, когда закроет его
                    ShowCampHint("CampHostLeftText", CampHostLeftText);
                }
                if (!shown) return;  // меню ещё не открылось (отдых гостя чуть позже) или открыто подменю
                std::string id = campPending.action == "Close" ? "Leave" : campPending.action;
                campReplaying = true;
                bool ok = ConfirmLandingOption(menu, id, campPending.input);
                campReplaying = false;
                if (ok && id == "Dungeon") campDungeonAt = now;
                Log("костёр: пункт %s вслед за хостом — %s", id.c_str(), ok ? "нажат" : "нет такого пункта");
                campPending = {};
            }

            void FlushNet()
            {
                if (session) session->Flush();
            }

            void Tick(double time)
            {
                now = time;
                if (!Puppet::LiftBase) Puppet::LiftBase = [this](uint32_t id, double out[3]) { return lifts.BaseLocation(id, out, now); };
                TickPresence();
                TickDiscord();
                TickNoPause();
                TickFriendSearch();
                TickSteamJoin();
                TickSteamJoinMenu();
                TickStage = "TickMatchmaking";
                TickMatchmaking();
                TickStage = "TickMenu";
                TickMenu();
                if (!session) return;
                TickStage = "session->Update";
                session->Update(time);
                if (session->GetState() == net::Session::State::Connected) connectedGuest = true;
                CollectBegun = session->IsActive();
                if (!session->IsActive())
                {
                    BegunActors.clear();
                    return;
                }
                TickStage = "TickSaveBlock";
                TickSaveBlock();
                TickStage = "TickPvp";
                TickPvp();
                // Сила для подбора (мрак за игру, CumulativeGloom) — раз в мире: в лог, гость — хосту (при входе из меню сохранение ещё не загружено)
                if (!levelLogged && InPlayWorld())
                    if (int bosses = BossesDefeated(LocalPawn()); bosses >= 0)
                    {
                        levelLogged = true;
                        ownPowerCache = bosses;
                        Log("сила: мрак за игру %d, уровень %d (роль %s)", bosses, PlayerLevel(LocalPawn()), RoleName(RoleOf(session->LocalId())));
                        if (!session->IsHost())
                        {
                            net::ByteWriter w;
                            w.U32(static_cast<uint32_t>(bosses));
                            session->Send(net::HostId, static_cast<uint8_t>(GameMsg::PowerInfo), w, true);
                        }
                    }
                if (CheckLeftWorld())
                {
                    BegunActors.clear();
                    return;
                }
                if (bossDismissAt >= 0 && now >= bossDismissAt)
                {
                    bossDismissAt = -1;
                    DismissGhosts(DismissReason::BossDefeated, true);
                }
                if (goHomeAt >= 0 && now >= goHomeAt)
                {
                    goHomeAt = -1;
                    GoHome(goHomeWhy.c_str());
                }
                TickStage = "TickTeleport";
                TickTeleport();
                TickStage = "TickFallGuard";
                TickFallGuard();
                TickStage = "TickRest";
                TickRest();
                TickStage = "TickSpectate";
                TickSpectate();
                TickStage = "TickHint";
                TickHint();
                TickStage = "effects.Process";
                effects.Process(BegunActors, session->IsHost(), now, LocalPawn(), session->LocalId());
                if (!session->IsHost()) effects.TrackProjectiles(now);
                if (time - lastStateSent >= StateInterval)
                {
                    lastStateSent = time;
                    SendLocalState();
                }
                if (time - lastAppearanceCheck >= AppearanceCheckInterval)
                {
                    lastAppearanceCheck = time;
                    TickStage = "OwnAppearance";
                    AppearanceInfo appearance = OwnAppearance();
                    // Во время смерти оружие откреплено (сокет «None») — такой профиль не рассылаем: фантом терял оружие
                    bool detached = std::any_of(appearance.weapons.begin(), appearance.weapons.end(),
                        [](const WeaponInfo& w) { return w.socket == "None"; });
                    // Рассылать, только когда внешность простояла AppearanceSettle: в бою слои 4↔5 и оружие в руках (печать на
                    // добивании) менялись по 1–2 раза в секунду, и каждый раз фантом у других перецеплял все слои анимации посреди
                    // монтажа — добивание пропадало; через 2.4 с после такого у хоста вылетела игра (15.11, игра втроём)
                    bool settled = true;
                    if (!(appearance == pendingAppearance))
                    {
                        pendingAppearance = appearance;
                        pendingAppearanceSince = time;
                        settled = ownAppearance.mesh.empty() || appearance.mesh != ownAppearance.mesh;  // первая и смена оболочки — сразу
                    }
                    else
                        settled = time - pendingAppearanceSince >= AppearanceSettle;
                    if (!appearance.mesh.empty() && !detached && settled && !(appearance == ownAppearance))
                    {
                        ownAppearance = appearance;
                        ownAppearance.playerId = session->LocalId();
                        Log("своя внешность: %s, слоёв анимации %zu", appearance.mesh.c_str(), appearance.layers.size());
                        for (auto& layer : appearance.layers) Log("  слой %s", layer.c_str());
                        for (auto& w : appearance.weapons)
                        {
                            Log("  оружие %s, сокет %s%s%s%s%s", w.path.c_str(), w.socket.c_str(), w.inHand ? ", в руках" : "",
                                w.hidden ? ", скрыто" : "", w.additional ? ", дополнительное" : "",
                                w.meshHidden ? ", меш скрыт" : "");
                        }
                        SendAppearance(ownAppearance, net::InvalidId);
                    }
                }
                TickStage = "CheckOwnMontage";
                CheckOwnMontage();
                TickStage = "CheckOwnCues";
                CheckOwnCues();
                TickStage = "UpdatePuppets";
                UpdatePuppets();
                TickStage = "TickCinematics";
                TickCinematics();
                TickStage = "TickCampfires";
                TickCampfires();
                TickStage = "TickBreakables";
                TickBreakables();
                TickStage = "CheckSpawners";
                CheckSpawners();
                TickStage = "TickEnemies";
                TickEnemies();
                if (time - lastReport >= ReportInterval)
                {
                    lastReport = time;
                    ReportRemotes();
                }
            }

            void PrintStatus()
            {
                if (!session || session->GetState() == net::Session::State::Idle)
                {
                    Log("статус: вне сессии (Ctrl+F5 — создать, Ctrl+F6 — подключиться)");
                    return;
                }
                static const char* states[] = { "вне сессии", "хост", "подключение", "гость" };
                Log("статус: %s, транспорт %s, мой id %d", states[static_cast<int>(session->GetState())],
                    transport->Name(), session->LocalId());
                for (auto& peer : session->Peers())
                {
                    Log("  собеседник «%s» id %d %s, пинг %.0f мс, неподтверждённых %zu", peer.name.c_str(), peer.id,
                        peer.address.ToString().c_str(), peer.rttMs, peer.unacked);
                }
                ReportRemotes();
                enemies.PrintStatus();
            }

            // --- Session::Listener ---
            void OnSessionStarted(uint8_t localId) override
            {
                remotes.clear();
                lastStateSent = lastReport = now;
                teleportedWorld = 0;
                teleportRequested = false;
                readySince = -1;
                lastWorld = nullptr;
                wasInGameWorld = false;
                ownAppearance = {};  // разослать внешность заново при первой проверке
                lastMontage = previousMontage = nullptr;
                sentCues.clear();
                sentStateCues.clear();
                pendingBursts.clear();
                pendingStateCues.clear();
                localRest = {};
                replayRest = {};
                restReady.clear();
                spectate = {};
                replayDeath = {};
                ownDown = reviving = deathFlowAllowed = false;
                downPlayers.clear();
                shownHint.clear();
                PuppetAnimation = Cfg.GetInt("PuppetAnim", 1) != 0;
                enemies.SetAuditFault(Cfg.GetInt("AuditFault", 0) != 0);  // проверка сверки: хост намеренно шлёт неверное здоровье
                PuppetClassPath = Cfg.Get("PuppetClass", PuppetClassPath);
                bossDismissAt = -1;
                goHomeAt = -1;
                goHomeText.clear();
                saveBlockLogs = 0;
                levelLogged = false;
                if (session->IsHost()) localRole = Role::Partner;
                // Помощник и захватчик: с этой секунды мир не сохраняется (всё, что случится в чужом мире, пропадёт при возвращении)
                if (!OwnStory()) TickSaveBlock();
            }

            // Помощник / захватчик в сессии: держать запрет записи сохранений (загрузка уровня его снимает — проверка каждый тик)
            void TickSaveBlock()
            {
                if (OwnStory() || !session || !session->IsActive()) return;
                int result = KeepSavesBlocked(LocalPawn() ? static_cast<UObject*>(LocalPawn()) : static_cast<UObject*>(UWorld::GetWorld()));
                if (result == 1 && saveBlockLogs++ < 20) Log("сохранения: запись запрещена — я %s в чужом мире", RoleName(localRole));
                if (result < 0 && saveBlockLogs == 0)
                {
                    saveBlockLogs++;
                    Log("сохранения: подсистема сохранений не найдена — запрет записи не поставлен");
                }
            }

            void OnSessionEnded(const char* reason) override
            {
                remotes.clear();
                enemies.RestoreAnimationBudget(LocalPawn());
                enemies.RestoreCoopTuning(LocalPawn());
                enemies.Reset();
                allies.Reset();
                lifts.Reset();
                effects.Reset();  // гостю — вернуть врагам их ИИ
                effects.Reset();
                if (waitingGround) FinishTeleport(LocalPawn(), false);  // не оставить персонажа без движения
                // Отложенный отдых не повторяем: вне сессии игрок просто нажмёт ещё раз
                if (localRest.active) Log("отдых: сессия закончилась — ожидание у костра отменено");
                if (!shownHint.empty()) ShowScreenMessage(LocalPawn(), "");
                shownHint.clear();
                // Наблюдал — без сессии ждать некого: перезагрузиться у своего костра
                if (spectate.active)
                {
                    Log("смерть: сессия закончилась — возвращаюсь к своему костру");
                    replayDeath = std::move(spectate);
                    spectate = {};
                }
                // Помощник / захватчик, побывавший в чужом мире, — домой при любом конце сессии (босс, смерть хоста, отдых хоста,
                // выход). Запись была запрещена: перезагрузка вернёт мир с диска, а с ним и прежнее состояние персонажа
                else if (connectedGuest && localRole != Role::Partner)
                {
                    APawn* pawn = LocalPawn();
                    if (pawn && InPlayWorld() && !ownDown)
                    {
                        Log("сессия: я %s — через %.0f с возвращаюсь в свой мир (%s)", RoleName(localRole), HostLeftResetDelay, reason);
                        ShowScreenMessage(pawn, goHomeText.empty() ? GoHomeText : goHomeText);
                        hostLeftResetAt = now + HostLeftResetDelay;
                    }
                }
                // Гость, а хост ушёл (вышел, закрыл игру, пропала связь): как в Souls — домой. Мир гостя менялся по хосту
                // (враги, перенос к хосту) — перезагрузка у своего костра, как после смерти, но без её потерь
                else if (connectedGuest && (strstr(reason, "хост") || strstr(reason, "связь")))
                {
                    APawn* pawn = LocalPawn();
                    if (pawn && InPlayWorld())
                    {
                        Log("сессия: хост ушёл — через %.0f с возвращаюсь к своему костру", HostLeftResetDelay);
                        ShowScreenMessage(pawn, HostLeftText);
                        hostLeftResetAt = now + HostLeftResetDelay;
                    }
                }
                connectedGuest = false;
                ownDown = reviving = deathFlowAllowed = false;
                downPlayers.clear();
                localRest = {};
                replayRest = {};
                restReady.clear();
                campPending = {};
                hostInCampMenu = false;
                campHintUntil = -1;
                restCount.clear();
            }

            void OnPlayerJoined(uint8_t id, const std::string& name) override
            {
                if (id == session->LocalId()) return;
                remotes[id].name = name;
                // Помощник — союзный призрак, захватчик — враждебный (у всех, кроме него самого)
                Role role = RoleOf(id);
                remotes[id].puppet.SetGhost(role == Role::Helper ? Puppet::Ghost::Ally : role == Role::Invader ? Puppet::Ghost::Hostile : Puppet::Ghost::None);
                remotes[id].puppet.SetEnemy(HostileTo(id));
                if (role != Role::Partner && role != Role::Host) Log("сессия: «%s» (id %d) — %s", name.c_str(), id, RoleName(role));
                // Хост рассказывает новому гостю, как выглядят все остальные (гости друг друга напрямую не знают)
                if (!session->IsHost()) return;
                if (!ownAppearance.mesh.empty()) SendAppearance(ownAppearance, id);
                for (auto& [otherId, other] : remotes)
                    if (otherId != id && !other.appearance.mesh.empty()) SendAppearance(other.appearance, id);
                enemies.SendAllInfos(id);
                allies.SendAll(id, session->LocalId());
            }

            void OnPlayerLeft(uint8_t id) override
            {
                remotes.erase(id);
                allies.OwnerLeft(id);
                // Ушедший больше не держит отдых остальных
                if (session->IsHost())
                {
                    slots.OnLeft(id, now);  // ячейка захватчика — на перезарядку
                    restReady.erase(id);
                    BroadcastRestCount();
                    CheckRestGo();
                }
            }

            // --- удары (game\Hits) ---

            // До применения удара в своём мире. Гость: урон его персонажу наносит только хост (PlayerHit) — иначе удар
            // засчитался бы дважды, а свои враги без пары у хоста били бы гостя сами. Фантомов других игроков
            // в мире гостя никто не бьёт. Копии врагов под управлением хоста не бьют вообще никого, а сами от ударов
            // гостя не умирают: смерть присылает хост (с его анимацией смерти)
            HitVerdict FilterHit(const LocalHit& hit)
            {
                if (!session || !session->IsActive()) return HitVerdict::Allow;
                // Снаряд другого игрока — только для вида: его настоящий удар придёт сообщением
                if (effects.IsCosmetic(hit.causer)) return HitVerdict::Block;
                // Копия чужого союзника (Гриша другого игрока) — только вид: сама не бьёт и ударов не получает
                if (allies.IsCopy(hit.attacker) || allies.IsCopy(hit.target)) return HitVerdict::Block;
                // PvP: фантом другого игрока по мне сам не бьёт — его удар придёт сообщением PvpHit (засчитывает экран атакующего)
                APawn* self = LocalPawn();
                if (self && hit.target == self && hit.attacker && hit.attacker != self && PuppetOwner(hit.attacker) != net::InvalidId)
                    return HitVerdict::Block;
                // Мой удар по фантому врага (и его реакция парирования об себя) — применяется к фантому для вида; урон жертве — PvpHit
                if (uint8_t owner = PuppetOwner(hit.target); owner != net::InvalidId && HostileTo(owner) &&
                    (hit.attacker == self || hit.attacker == hit.target || allies.IsOwn(hit.attacker)))
                    return HitVerdict::AllowNoKill;
                // Эффекты врагов (облако, корни): удар засчитывает тот, в чьём мире жертва — по фантому не считаем
                if (session->IsHost())
                    return PuppetOwner(hit.target) != net::InvalidId && effects.IsSynced(hit.causer) ? HitVerdict::Block
                                                                                                   : HitVerdict::Allow;
                APawn* own = LocalPawn();
                if (own && hit.target == own && effects.IsSynced(hit.causer)) return HitVerdict::Allow;
                if (own && hit.target == own) return hit.attacker == own ? HitVerdict::Allow : HitVerdict::Block;
                if (PuppetOwner(hit.target) != net::InvalidId) return HitVerdict::Block;
                // Копия врага бьёт сама себя — так игра применяет реакцию на парирование (Event.Reaction.Parried).
                // Пропускаем: копия покажет её сразу, а хост узнает в OnLocalHit
                if (hit.attacker == hit.target && enemies.ClientIdOf(hit.target) != 0) return HitVerdict::AllowNoKill;
                if (enemies.ClientIdOf(hit.attacker) != 0) return HitVerdict::Block;
                if (effects.IsSynced(hit.causer) || effects.IsSynced(hit.attacker)) return HitVerdict::Block;
                // Своё добивание кончилось, а копия ещё доигрывает монтаж жертвы (хост убьёт врага в его конце, ~6 с): новый удар
                // сбивал монтаж обычной реакцией — добивание пропадало, враг стоял с 1 здоровья (15.11, игра втроём, враг 276)
                // 18.11: только для своего добивания (8 с после него). Раньше блок был для любой жертвы добивания — гость не мог
                // бить врага, лежащего после добивания хоста. Лежащего поднимала лишь моя реакция — её теперь снимает EnemySync
                // (монтаж жертвы хоста возвращается копии)
                if (enemies.ClientIdOf(hit.target) != 0 && enemies.ClientIdOf(hit.target) == enemies.lastOwnRiposteId && now - enemies.lastOwnRiposteAt < 8.0 &&
                    hit.target->IsA(ACharacter::StaticClass()) && MontageNameHas(static_cast<ACharacter*>(hit.target), "Riposte") &&
                    !(own && own->IsA(ACharacter::StaticClass()) && MontageNameHas(static_cast<ACharacter*>(own), "Riposte")))
                    return HitVerdict::Block;
                if (enemies.ClientIdOf(hit.target) != 0) return HitVerdict::AllowNoKill;
                return HitVerdict::Allow;
            }

            // После применения удара в своём мире — рассказать другим
            void OnLocalHit(const LocalHit& hit, const HitData& data, float before, float after)
            {
                if (!session || !session->IsActive()) return;
                if (OnLocalPvpHit(hit, data)) return;
                if (session->IsHost())
                {
                    // Враг ударил фантома гостя — удар получает настоящий персонаж гостя, фантом не умирает
                    uint8_t victim = PuppetOwner(hit.target);
                    if (enemies.HostIdOf(hit.attacker) != 0)
                    {
                        if (victim != net::InvalidId) enemies.AggroNoteHit(false);
                        else if (hit.target == LocalPawn()) enemies.AggroNoteHit(true);
                    }
                    if (victim != net::InvalidId)
                    {
                        PlayerHitMsg msg;
                        msg.enemyId = enemies.HostIdOf(hit.attacker);
                        msg.hit = data;
                        // У фантома (призываемой оболочки) модификатор входящего урона: каждый удар = 1.0.
                        // Гостю — урон самой атаки, его защиту игра применит у него
                        if (data.rawDamage >= 0) msg.hit.damage = data.rawDamage;
                        if (data.rawPoise >= 0) msg.hit.poise = data.rawPoise;
                        if (data.rawBreak >= 0) msg.hit.breakDamage = data.rawBreak;
                        net::ByteWriter w;
                        msg.Write(w);
                        session->Send(victim, static_cast<uint8_t>(GameMsg::PlayerHit), w, true);
                        remotes[victim].puppet.RestoreHealth();
                        return;
                    }
                    // Удар по врагу (хостом, NPC, другим врагом) — гости повторяют его на своих копиях
                    if (uint16_t id = enemies.HostIdOf(hit.target))
                    {
                        EnemyHitMsg msg;
                        msg.enemyId = id;
                        msg.attacker = hit.attacker && hit.attacker == LocalPawn() ? net::HostId : net::InvalidId;
                        msg.hit = data;
                        net::ByteWriter w;
                        msg.Write(w);
                        session->Broadcast(static_cast<uint8_t>(GameMsg::EnemyHit), w, true);
                    }
                    return;
                }
                // Гость ударил копию врага — настоящий урон наносит хост
                uint16_t id = enemies.ClientIdOf(hit.target);
                if (id && hit.attacker == hit.target)
                {
                    if (data.reaction.find("Parried") == std::string::npos) return;
                    // Погибший не парирует: 15.11 (лог тестера) после смерти в захвате копия рыцаря дважды «парировалась» об себя
                    if (ownDown || spectate.active) return;
                    Log("парирование: гость парировал врага %d — сообщаю хосту", id);
                    net::ByteWriter w;
                    w.U16(id);
                    session->Send(net::HostId, static_cast<uint8_t>(GameMsg::EnemyParried), w, true);
                    return;
                }
                // Свой союзник (Гриша) бьёт копию врага — для хоста это удар гостя: раньше он оставался только у гостя, и снимок
                // хоста его отменял (скачки здоровья на 35–50)
                if (id && hit.attacker && (hit.attacker == LocalPawn() || allies.IsOwn(hit.attacker)))
                {
                    EnemyHitMsg msg;
                    msg.enemyId = id;
                    msg.attacker = session->LocalId();
                    msg.hit = data;
                    net::ByteWriter w;
                    msg.Write(w);
                    session->Send(net::HostId, static_cast<uint8_t>(GameMsg::EnemyHit), w, true);
                    enemies.ClientHitSent(session->LocalId(), now);
                }
            }

            // ---- PvP (0.1.7, этап 2) ----

            // Сообщение PvP адресату: хост — напрямую, гость — через хоста (гости друг друга не знают)
            void SendPvp(uint8_t to, GameMsg type, const net::ByteWriter& w)
            {
                if (session->IsHost()) session->Send(to, static_cast<uint8_t>(type), w, true);
                else session->Send(net::HostId, static_cast<uint8_t>(type), w, true);
            }

            // Мой удар попал по фантому врага — урон получит его настоящий персонаж; фантом парировал меня об себя — нет, это я
            // парировал его: реакцию получает атакующий. true — удар PvP (дальше не разбирать)
            bool OnLocalPvpHit(const LocalHit& hit, const HitData& data)
            {
                uint8_t owner = PuppetOwner(hit.target);
                if (owner == net::InvalidId || !HostileTo(owner)) return false;
                if (hit.attacker == hit.target)
                {
                    if (data.reaction.find("Parried") == std::string::npos) return true;
                    if (ownDown || spectate.active) return true;
                    Log("PvP: я парировал удар «%s» (id %d) — сообщаю ему", remotes[owner].name.c_str(), owner);
                    net::ByteWriter w;
                    w.U8(owner);
                    w.U8(session->LocalId());
                    w.F32(0.0f);
                    w.U8(0);
                    SendPvp(owner, GameMsg::PvpParried, w);
                    return true;
                }
                if (hit.attacker != LocalPawn() && !allies.IsOwn(hit.attacker)) return true;
                PvpHitMsg msg;
                msg.victim = owner;
                msg.attacker = session->LocalId();
                msg.hit = data;
                // У фантома (призыва) свой модификатор входящего урона — жертве шлём урон самой атаки, защиту применит её игра
                if (data.rawDamage >= 0) msg.hit.damage = data.rawDamage;
                if (data.rawPoise >= 0) msg.hit.poise = data.rawPoise;
                if (data.rawBreak >= 0) msg.hit.breakDamage = data.rawBreak;
                net::ByteWriter w;
                msg.Write(w);
                SendPvp(owner, GameMsg::PvpHit, w);
                remotes[owner].puppet.RestoreHealth();
                if (riposteTarget == owner) riposteHitSeen = true;  // урон добивания нанесла сама анимация
                else
                {
                    lastPvpHit = msg.hit;
                    haveLastPvpHit = true;
                }
                Log("PvP: мой удар по «%s» (id %d): урон %.1f, реакция %s", remotes[owner].name.c_str(), owner, msg.hit.damage, data.reaction.c_str());
                return true;
            }

            // Удар другого игрока по мне: как удар врага (PlayerHit) — неуязвимость рывка и отставание фантома решаю я
            void ApplyPvpHit(const PvpHitMsg& msg)
            {
                APawn* own = LocalPawn();
                const char* name = remotes.count(msg.attacker) ? remotes[msg.attacker].name.c_str() : "?";
                if (!own || ownDown || spectate.active) return;
                if (!cinematicsPlaying.empty())
                {
                    Log("PvP: удар «%s» не прошёл — у меня кат-сцена", name);
                    return;
                }
                ASpartaCharacter* attacker = PuppetActor(msg.attacker);
                double distance = -1;
                if (attacker)
                {
                    FVector a = attacker->K2_GetActorLocation(), b = own->K2_GetActorLocation();
                    distance = sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
                }
                double sinceDash = now - lastOwnDash;
                // Меня добивают: парная анимация даёт неуязвимость, но удар добивания должен пройти
                bool riposted = now < pvpRiposteUntil && msg.attacker == pvpRiposteBy;
                if (riposted)
                {
                    // Урон — сразу, в момент укола (20.11: «урон проходит только после анимации вставания»): удар через систему игры во время
                    // парной анимации не проходит (неуязвимость), поэтому здоровье снимаем напрямую, но не до нуля. Смертельный остаток — после
                    // анимации обычным ударом, чтобы смерть прошла по правилам игры
                    USpartaHealthComponent* hc = own->IsA(ASpartaCharacter::StaticClass()) ? static_cast<ASpartaCharacter*>(own)->HealthComponent : nullptr;
                    float health = hc ? Health(hc) : -1.0f;
                    float now_ = health > 0 ? (std::max)(1.0f, health - msg.hit.damage) : health;
                    if (hc && health > 0) SetHealth(hc, now_);
                    float rest = health > 0 ? msg.hit.damage - (health - now_) : msg.hit.damage;
                    Log("PvP: удар добивания «%s» по мне: урон %.1f — здоровье %.1f → %.1f%s", name, msg.hit.damage, health, now_,
                        rest > 0.01f ? ", смертельный остаток — после анимации" : "");
                    if (rest > 0.01f)
                    {
                        if (riposteDamagePending <= 0) riposteHitTemplate = msg.hit;
                        riposteDamagePending += rest;
                    }
                    return;
                }
                if (dodgeVeto && GameplayTagCount(own, "GameplayEffect.Immunity.Damage") > 0)
                {
                    Log("PvP: удар «%s» отменила неуязвимость (рывок %.2f с назад, до фантома %.0f см)", name, sinceDash, distance);
                    return;
                }
                if (dodgeVeto && sinceDash <= DodgeVetoWindow && attacker && distance >= DodgeVetoDistance)
                {
                    Log("PvP: удар «%s» отменил рывок (%.2f с назад, до фантома %.0f см)", name, sinceDash, distance);
                    return;
                }
                // Идеальный блок (парирование): способность блока сама шлёт атакующему «Event.Hit.Parried» и снимает его шкалу пробоя
                // (GA_ActiveBlock.HandlePerfectBlock → DealBreakDamage). Атакующий здесь — фантом, поэтому смотрим его шкалу до и после
                float breakBefore = BreakResistanceOf(attacker);
                // Парирование — только из блока: шкала фантома снижалась и без него (20.11, автотест — хост стоял, а «парировал» 6 раз)
                std::string ownTags = OwnedTagsText(own);
                // Парирование — только идеальный блок: окно GA_ActiveBlock (эффект с тегом State.ActiveBlock.PerfectBlock, его же проверяет
                // IsPerfectBlockWindow). Шкала пробоя фантома снижается и от обычного блока, и вовсе без блока (20.11) — по ней не судим
                bool blocking = GameplayTagCount(own, "State.ActiveBlock.PerfectBlock") > 0 ||
                    (" " + ownTags + " ").find(" State.ActiveBlock.PerfectBlock ") != std::string::npos;
                bool hadPerfectCue = false;
                for (const std::string& tag : ActiveCueTags(own)) hadPerfectCue |= tag.find("PerfectBlock") != std::string::npos;
                ApplyRemoteHit(own, attacker, msg.hit, false, true);
                float breakAfter = BreakResistanceOf(attacker);
                bool perfectCue = false;
                for (const std::string& tag : ActiveCueTags(own)) perfectCue |= tag.find("PerfectBlock") != std::string::npos;
                bool parried = blocking;
                (void)perfectCue;
                (void)hadPerfectCue;
                // Автотест (-ms2pvpfakestun): каждый 4-й удар — будто идеальный блок сломал шкалу (проверка оглушения и добивания без человека)
                static const bool fakeStun = wcsstr(GetCommandLineW(), L"-ms2pvpfakestun") != nullptr;
                static int fakeCount = 0;
                if (fakeStun && ++fakeCount % 4 == 0)
                {
                    parried = blocking = true;
                    breakAfter = 0;
                    Log("PvP: автотест — удар считаю сломавшим шкалу");
                }
                Log("PvP: удар «%s» по мне: урон %.1f, реакция %s, до фантома %.0f см | пробой фантома %.1f → %.1f, идеальный блок %s",
                    name, msg.hit.damage, msg.hit.reaction.c_str(), distance, breakBefore, breakAfter, parried ? "да" : "нет");
                if (!parried) return;
                bool broken = breakAfter >= 0 && breakAfter <= 0.01f;
                net::ByteWriter w;
                w.U8(msg.attacker);
                w.U8(session->LocalId());
                w.F32(breakBefore >= 0 && breakAfter >= 0 ? breakBefore - breakAfter : 0.0f);
                w.U8(broken ? 1 : 0);
                SendPvp(msg.attacker, GameMsg::PvpParried, w);
                // Шкала сломана — атакующий оглушён: окно добивания (удар рядом с ним — парное добивание, TryPvpRiposte)
                if (broken && remotes.count(msg.attacker))
                {
                    remotes[msg.attacker].stunnedUntil = now + PvpStunWindow;
                    Log("PvP: шкала «%s» сломана — оглушён, можно добить %.0f с", name, PvpStunWindow);
                    ShowCampHint("PvpRiposteHint", PvpRiposteHint);
                }
            }

            // ---- PvP: оглушение и добивание (20.11) ----
            // Добивание игрока: в игре его нет, но у всех людей (оболочки, бригады, культисты) один скелет SKEL_Human_Skeleton —
            // берём добивание бригада-пехотинца (выбор пользователя 20.11 по картинке: пехотинец с вилами; «втыкает оружием в горло и
            // откидывает пинком»): AM_Shells_InfSeal_Riposte_Brig_01 — у жертвы укол 0.10 с, пинок 0.90 с, падение 1.06 с.
            // Добивающему — «_Shell», жертве — «_Brig». Бригад-«танк» и культистка (первые версии) не подошли
            static constexpr const char* RiposteInstigatorMontage =
                "/Game/Sparta/Characters/Shells/_Shared/Animation/Parry/AM_Shells_InfSeal_Riposte_Brig_01_Shell.AM_Shells_InfSeal_Riposte_Brig_01_Shell";
            static constexpr const char* RiposteVictimMontage =
                "/Game/Sparta/Characters/Shells/_Shared/Animation/Parry/AM_Shells_InfSeal_Riposte_Brig_01_Brig.AM_Shells_InfSeal_Riposte_Brig_01_Brig";
            static constexpr double RiposteKickAt = 0.2;      // с от начала: укол (0.10 с у жертвы) — урон, если анимация сама его не нанесла
            static constexpr double PvpStunWindow = 4.0;      // с: сколько оглушённого можно добить
            static constexpr double RiposteDistance = 350.0;  // см
            static constexpr float RiposteDamageScale = 3.0f; // урон добивания, если анимация сама урона не нанесла: последний удар × 3
            static constexpr const char* PvpRiposteHint = "Enemy staggered - attack to riposte";
            uint8_t riposteTarget = net::InvalidId;
            double riposteDamageAt = -1;
            bool riposteHitSeen = false;
            HitData lastPvpHit;           // последний мой удар по игроку — образец для урона добивания
            bool haveLastPvpHit = false;
            double pvpRiposteUntil = -1;  // меня добивают: урон проходит сквозь неуязвимость парной анимации
            uint8_t pvpRiposteBy = net::InvalidId;
            // Урон добивания копится и наносится после анимации жертвы, в тике: 20.11 удар посреди парной анимации ронял игру
            // (исключение в коде игры, мод выключился)
            float riposteDamagePending = 0;
            HitData riposteHitTemplate;
            double riposteApplyAt = -1;

            // Из хука: моя способность атаки началась — рядом оглушённый враг-игрок → добивание вместо удара
            void OnOwnAttackStarted()
            {
                if (!session || !session->IsActive() || ownDown) return;
                APawn* own = LocalPawn();
                if (!own) return;
                FVector b = own->K2_GetActorLocation();
                for (auto& [id, remote] : remotes)
                {
                    if (remote.stunnedUntil < now || !HostileTo(id)) continue;
                    ACharacter* phantom = remote.puppet.Actor();
                    if (!phantom) continue;
                    FVector a = phantom->K2_GetActorLocation();
                    double distance = sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y));
                    if (distance > RiposteDistance) continue;
                    TryPvpRiposte(id, phantom, distance);
                    return;
                }
            }

            void TryPvpRiposte(uint8_t id, ACharacter* phantom, double distance)
            {
                remotes[id].stunnedUntil = -1;
                UObject* instigatorMontage = LoadAsset(RiposteInstigatorMontage);
                UObject* victimMontage = LoadAsset(RiposteVictimMontage);
                if (!instigatorMontage || !victimMontage)
                {
                    Log("PvP: добивание — нет анимаций (%s, %s)", instigatorMontage ? "есть" : "нет", victimMontage ? "есть" : "нет");
                    return;
                }
                RestoreBreakResistance(phantom);
                bool ok = TriggerPairedAnimation(LocalPawn(), phantom, instigatorMontage, victimMontage);
                Log("PvP: добиваю «%s» (до него %.0f см): парная анимация %s", remotes[id].name.c_str(), distance, ok ? "запущена" : "не запустилась");
                if (!ok) return;
                riposteTarget = id;
                riposteHitSeen = false;
                riposteDamageAt = now + RiposteKickAt;
                net::ByteWriter w;
                w.U8(id);
                w.U8(session->LocalId());
                w.Str(RiposteVictimMontage);
                SendPvp(id, GameMsg::PvpRiposte, w);
            }

            // Каждый тик: окно оглушения кончилось — шкала фантома снова полная; урон добивания, если анимация его не нанесла
            void TickPvp()
            {
                // Меня добили: накопленный урон — после анимации жертвы, одним ударом без реакции (пинок уже откинул)
                if (riposteApplyAt >= 0 && now >= riposteApplyAt)
                {
                    APawn* own = LocalPawn();
                    // Пока на мне неуязвимость (парная анимация ещё держит), удар через систему игры ронял её: эффект урона не создаётся,
                    // а код игры его разыменовывает (20.11, исключение в 0x5B626C8). Ждём, но не дольше 5 с
                    // И пока идёт сама анимация жертвы: 20.11 удар в её середине (неуязвимости уже не было, реакция пустая) снова уронил игру
                    bool inRiposte = own && own->IsA(ACharacter::StaticClass()) && MontageNameHas(static_cast<ACharacter*>(own), "Riposte");
                    if (own && (inRiposte || GameplayTagCount(own, "GameplayEffect.Immunity.Damage") > 0) && now < riposteApplyAt + 12.0) return;
                    if (inRiposte || (own && GameplayTagCount(own, "GameplayEffect.Immunity.Damage") > 0))
                    {
                        Log("PvP: урон добивания не нанесён — анимация жертвы или неуязвимость держатся дольше 12 с");
                        riposteApplyAt = -1;
                        riposteDamagePending = 0;
                        return;
                    }
                    riposteApplyAt = -1;
                    if (own && !ownDown && riposteDamagePending > 0 && GameplayTagCount(own, "GameplayEffect.Immunity.Damage") == 0)
                    {
                        HitData hit = riposteHitTemplate;
                        hit.damage = riposteDamagePending;
                        hit.reaction.clear();  // не Hit.Ignore — с ней игра падала (20.11, дважды)
                        hit.extras.clear();
                        Log("PvP: урон добивания по мне после анимации: %.1f", hit.damage);
                        ApplyRemoteHit(own, PuppetActor(pvpRiposteBy), hit, false, true);
                    }
                    riposteDamagePending = 0;
                }
                for (auto& [id, remote] : remotes)
                    if (remote.stunnedUntil >= 0 && now > remote.stunnedUntil)
                    {
                        remote.stunnedUntil = -1;
                        if (ACharacter* phantom = remote.puppet.Actor()) RestoreBreakResistance(phantom);
                        Log("PvP: «%s» больше не оглушён", remote.name.c_str());
                    }
                if (riposteTarget == net::InvalidId || now < riposteDamageAt) return;
                uint8_t target = riposteTarget;
                riposteTarget = net::InvalidId;
                if (riposteHitSeen || !remotes.count(target)) return;
                PvpHitMsg msg;
                msg.victim = target;
                msg.attacker = session->LocalId();
                if (haveLastPvpHit) msg.hit = lastPvpHit;
                msg.hit.damage = (haveLastPvpHit && lastPvpHit.damage > 0 ? lastPvpHit.damage : 30.0f) * RiposteDamageScale;
                // Реакцию Hit.Ignore не ставить: удары с ней дважды роняли игру у жертвы (20.11, 0x5B626C8)
                msg.hit.reaction.clear();
                msg.hit.extras.clear();
                net::ByteWriter w;
                msg.Write(w);
                SendPvp(target, GameMsg::PvpHit, w);
                Log("PvP: добивание «%s» — анимация урона не нанесла, шлю урон %.1f", remotes[target].name.c_str(), msg.hit.damage);
            }

            bool HandlePvpMessage(uint8_t fromId, uint8_t type, net::ByteReader& payload)
            {
                if (type == static_cast<uint8_t>(GameMsg::PvpHit))
                {
                    PvpHitMsg msg;
                    if (!msg.Read(payload)) return true;
                    if (session->IsHost())
                    {
                        if (fromId != net::HostId) msg.attacker = fromId;
                        if (msg.victim != session->LocalId())
                        {
                            net::ByteWriter w;
                            msg.Write(w);
                            session->Send(msg.victim, type, w, true);
                            return true;
                        }
                    }
                    if (msg.victim == session->LocalId()) ApplyPvpHit(msg);
                    return true;
                }
                if (type == static_cast<uint8_t>(GameMsg::PvpParried))
                {
                    uint8_t target = payload.U8(), by = payload.U8();
                    if (!payload.Ok()) return true;
                    float breakDamage = payload.F32();
                    bool broken = payload.U8() != 0;
                    if (!payload.Ok()) breakDamage = 0, broken = false;
                    if (session->IsHost())
                    {
                        if (fromId != net::HostId) by = fromId;
                        if (target != session->LocalId())
                        {
                            net::ByteWriter w;
                            w.U8(target);
                            w.U8(by);
                            w.F32(breakDamage);
                            w.U8(broken ? 1 : 0);
                            session->Send(target, type, w, true);
                            return true;
                        }
                    }
                    if (target != session->LocalId()) return true;
                    APawn* own = LocalPawn();
                    Log("PvP: «%s» парировал мой удар (шкала пробоя −%.1f%s)", remotes.count(by) ? remotes[by].name.c_str() : "?", breakDamage,
                        broken ? ", шкала сломана" : "");
                    if (!own) return true;
                    // Отдача — как у важных NPC убежища: Хранительница оболочек на удар отталкивает ударившего (BP_NPC_ShellKeeper.ReactionToHit:
                    // ApplyRadialPayload с Event.Reaction.Hit.Heavy) — выбор пользователя 20.11 (ParriedStun «не та»); шкала сломана — оглушение
                    // (Event.Reaction.Stun.Equipped.Standard, монтаж ParriedStun), меня можно добить. Одно событие реакцию не запускало (захватчик
                    // бил дальше) — реакция приходит нулевым ударом через систему ударов игры, как удары врагов: она сама выбирает монтаж
                    std::string reaction = broken ? "Event.Reaction.Stun.Equipped.Standard" : "Event.Reaction.Hit.Heavy";
                    pvpLockedUntil = now + (broken ? PvpStunWindow : 1.5);
                    SendHitEvent(own, "Event.Hit.Parried", PuppetActor(by), nullptr);
                    if (haveLastPvpHit && GameplayTagCount(own, "GameplayEffect.Immunity.Damage") == 0)
                    {
                        HitData recoil = lastPvpHit;
                        recoil.damage = recoil.poise = recoil.breakDamage = 0;
                        recoil.dealt = 0;
                        recoil.reaction = reaction;
                        recoil.extras.clear();
                        recoil.tags.clear();
                        // Отталкивает от блокирующего
                        if (ASpartaCharacter* blocker = PuppetActor(by))
                        {
                            FVector p = blocker->K2_GetActorLocation();
                            recoil.from[0] = static_cast<float>(p.X);
                            recoil.from[1] = static_cast<float>(p.Y);
                            recoil.from[2] = static_cast<float>(p.Z);
                        }
                        ApplyRemoteHit(own, PuppetActor(by), recoil, false, true);
                    }
                    else
                        SendGameplayEvent(own, reaction);
                    return true;
                }
                if (type == static_cast<uint8_t>(GameMsg::PvpRiposte))
                {
                    uint8_t victim = payload.U8(), by = payload.U8();
                    std::string montagePath = payload.Str();
                    if (!payload.Ok()) return true;
                    if (session->IsHost())
                    {
                        if (fromId != net::HostId) by = fromId;
                        if (victim != session->LocalId())
                        {
                            net::ByteWriter w;
                            w.U8(victim);
                            w.U8(by);
                            w.Str(montagePath);
                            session->Send(victim, type, w, true);
                            return true;
                        }
                    }
                    if (victim != session->LocalId()) return true;
                    APawn* own = LocalPawn();
                    ASpartaCharacter* attacker = PuppetActor(by);
                    UObject* montage = LoadAsset(montagePath);
                    bool ok = own && attacker && montage && TriggerPairedParticipantOnly(attacker, own, montage);
                    pvpRiposteBy = by;
                    pvpRiposteUntil = now + (montage ? MontageLength(montage) : 8.0) + 1.0;
                    riposteDamagePending = 0;
                    riposteApplyAt = now + RiposteKickAt + 0.3;  // после пинка; дальше ждёт, пока сойдёт неуязвимость парной анимации
                    Log("PvP: «%s» добивает меня: анимация жертвы %s", remotes.count(by) ? remotes[by].name.c_str() : "?", ok ? "запущена" : "не запустилась");
                    return true;
                }
                return false;
            }

            bool HandleHitMessage(uint8_t fromId, uint8_t type, net::ByteReader& payload)
            {
                if (HandlePvpMessage(fromId, type, payload)) return true;
                if (type == static_cast<uint8_t>(GameMsg::EnemyHit))
                {
                    EnemyHitMsg msg;
                    if (!msg.Read(payload)) return true;
                    if (session->IsHost())
                    {
                        // Удар гостя по врагу: наносим его от имени фантома гостя и пересылаем остальным гостям
                        msg.attacker = fromId;
                        // Смертельный удар при добивании: смерть — после монтажа жертвы, иначе её сразу сменит обычная смерть
                        ASpartaAICharacter* enemy = enemies.HostActorOf(msg.enemyId);
                        bool defer = enemy && enemy->HealthComponent && enemies.HostIsRiposting(msg.enemyId) &&
                            enemy->Class->GetName() != "BP_TarGolem_C" &&
                            msg.hit.dealt >= Health(enemy->HealthComponent);
                        ApplyRemoteHit(enemy, PuppetActor(fromId), msg.hit, true, !defer);
                        if (defer) enemies.HostDeferKill(msg.enemyId);
                        enemies.HostGuestHitApplied(fromId);
                        net::ByteWriter w;
                        msg.Write(w);
                        session->Broadcast(type, w, true, fromId);
                    }
                    else if (msg.attacker != session->LocalId())
                    {
                        ApplyRemoteHit(enemies.ClientActorOf(msg.enemyId), PuppetActor(msg.attacker), msg.hit, true, false);
                    }
                    return true;
                }
                if (type == static_cast<uint8_t>(GameMsg::EnemyRiposte) && session->IsHost())
                {
                    uint16_t id = payload.U16();
                    MontageEvent event;
                    if (event.Read(payload)) enemies.HostStartRiposte(id, event, PuppetActor(fromId), now);
                    return true;
                }
                if (type == static_cast<uint8_t>(GameMsg::EnemyParried) && session->IsHost())
                {
                    uint16_t id = payload.U16();
                    AActor* enemy = payload.Ok() ? enemies.HostActorOf(id) : nullptr;
                    Log("парирование: гость %d парировал врага %d (%s)", fromId, id, enemy ? enemy->GetName().c_str() : "нет такого");
                    if (enemy) SendHitEvent(enemy, "Event.Hit.Parried", PuppetActor(fromId), nullptr);
                    return true;
                }
                if (type == static_cast<uint8_t>(GameMsg::EnemyGrab) && !session->IsHost())
                {
                    ClientGrab(payload);
                    return true;
                }
                if (type == static_cast<uint8_t>(GameMsg::PlayerHit) && !session->IsHost())
                {
                    PlayerHitMsg msg;
                    if (msg.Read(payload))
                    {
                        ASpartaCharacter* copy = enemies.ClientActorOf(msg.enemyId);
                        // Попадание решает хост по фантому, а фантом отстаёт на пинг и неуязвимости рывка не имеет, а ApplyRemoteHit идёт мимо её проверки.
                        // Здоровье гостя считает сам гость, поэтому отмена рассинхрона не создаёт.
                        // 1. Неуязвимость рывка (GA_DashBase.OnDashStarted: GE на 0.33 с, тег ниже; тест 06.11: удары через 0-0.17 с после рывка проходили).
                        // 2. Рывок кончился, но гость уже далеко (рывок, через 0.4-0.6 с удар, копия врага в 583-650 см; без рывка в ударах не дальше 293 см)
                        if (dodgeVeto)
                        {
                            APawn* own = LocalPawn();
                            double sinceDash = now - lastOwnDash;
                            double distance = -1;
                            if (own && copy)
                            {
                                FVector a = copy->K2_GetActorLocation(), b = own->K2_GetActorLocation();
                                distance = sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
                            }
                            // Захват: на время парной анимации игра сама даёт жертве Immunity.Damage, а удары держащего врага должны проходить
                            // (прогон 08.11 19:45: все 7 ударов захвата отменены как «неуязвимость»)
                            bool grabbedBy = msg.enemyId == grabEnemy && own && grabMontage && ActiveMontageOf(own) == grabMontage;
                            if (own && !grabbedBy && GameplayTagCount(own, "GameplayEffect.Immunity.Damage") > 0)
                            {
                                Log("неуязвимость отменила удар: враг %d, копия в %.0f см, рывок %.2f с назад", msg.enemyId, distance, sinceDash);
                                lastVetoEnemy = msg.enemyId;
                                lastVetoAt = now;
                                return true;
                            }
                            if (!grabbedBy && sinceDash <= DodgeVetoWindow && copy && distance >= DodgeVetoDistance)
                            {
                                Log("рывок отменил удар: враг %d, копия в %.0f см, рывок %.2f с назад", msg.enemyId, distance, sinceDash);
                                lastVetoEnemy = msg.enemyId;
                                lastVetoAt = now;
                                return true;
                            }
                            if (sinceDash <= DodgeVetoWindow) Log("удар прошёл после рывка: враг %d, копия в %.0f см, рывок %.2f с назад", msg.enemyId, distance, sinceDash);
                        }
                        // Разведка 16.11 (со слов пользователя-гостя: удары по нему, когда у врага нет анимации атаки): что копия делает
                        // в момент удара — нет копии / далеко / монтажа нет (удар от эффекта или копия не повторила атаку хоста)
                        if (APawn* own = LocalPawn())
                        {
                            UObject* montage = copy ? ActiveMontageOf(copy) : nullptr;
                            double distance = -1;
                            if (copy)
                            {
                                FVector a = copy->K2_GetActorLocation(), b = own->K2_GetActorLocation();
                                distance = sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z));
                            }
                            // и что у меня снимают удары: здоровье или запас оболочки (полоска союзника у других — 18.11 всё ещё «всегда полная»)
                            USpartaHealthSet* set = own->IsA(ASpartaCharacter::StaticClass()) && static_cast<ASpartaCharacter*>(own)->HealthComponent
                                ? static_cast<ASpartaCharacter*>(own)->HealthComponent->HealthSet : nullptr;
                            Log("удар врага по мне: враг %d %s, копия в %.0f см, монтаж копии %s | у меня здоровье %.0f/%.0f, оболочка %.0f/%.0f, тег оболочки %d",
                                msg.enemyId, copy ? copy->Class->GetName().c_str() : "(копии нет)", distance, montage ? montage->GetName().c_str() : "нет",
                                set ? set->Health.CurrentValue : -1.0f, set ? set->MaxHealth.CurrentValue : -1.0f,
                                set ? set->ShellHealth.CurrentValue : -1.0f, set ? set->MaxShellHealth.CurrentValue : -1.0f,
                                GameplayTagCount(own, "Character.State.Shell"));
                        }
                        lastHitOnMe = msg;  // образец удара врага — для сценарного выбивания (см. TryScriptedKnockout)
                        lastHitOnMeValid = true;
                        ApplyRemoteHit(LocalPawn(), copy, msg.hit, false, true);
                    }
                    return true;
                }
                return false;
            }

            uint8_t PuppetOwner(const AActor* actor)
            {
                if (!actor) return net::InvalidId;
                for (auto& [id, remote] : remotes)
                    if (remote.puppet.Actor() == actor) return id;
                return net::InvalidId;
            }

            // ---- Захваты (08.11) ----
            // Враги не хватали фантома: BTD_CheckEnemyType и способность (CheckForOtherPossibleTarget) требуют GetCharacterID цели из
            // списка игроков, а у BP_Shell_Summon этой функции нет. Хост: проверка дерева — подменой итога, способность — флагом
            // CheckPossibleEnemyType у экземпляра (тогда проверяются только теги-исключения). Захват удался — у врага по событию
            // Event.Animation.Paired.Instigator запускается GA_PairedAnimation (через ProcessEvent): гостю EnemyGrab, гость вызывает
            // TriggerPairedAnimation для копии врага и своего персонажа

            static bool ClassDerivesFrom(UClass* cls, const char* name)
            {
                static std::map<std::pair<UClass*, std::string>, bool> cache;
                auto key = std::make_pair(cls, std::string(name));
                auto it = cache.find(key);
                if (it != cache.end()) return it->second;
                bool found = false;
                for (UStruct* s = cls; s && !found; s = s->SuperStruct) found = s->GetName() == name;
                cache[key] = found;
                return found;
            }

            // Хост, после проверки дерева поведения
            void HostConditionChecked(UObject* decorator, void* params)
            {
                if (!session || !session->IsActive() || !session->IsHost() || !decorator->Class) return;
                auto* check = static_cast<Params::BTDecorator_BlueprintBase_PerformConditionCheckAI*>(params);
                // «Игрок в зоне спавна врага» игра считает по игроку-хосту. В общем дереве BT_Base все четыре узла с этой проверкой —
                // «уход домой» (условие: игрок НЕ в зоне, враг не в кадре, прямой видимости игрока нет). У врага рядом с гостем вдали
                // от хоста условия сходились каждый тик: дерево бросало текущее действие ради ухода, уход запрещён тегом «не убирать» —
                // и действие стартовало заново (ComeUp у HeadTree по 7 раз в секунду, PreAggro_Idle у рыцаря; след 11.11 07:58).
                // Для таких врагов игрок в зоне есть — гость
                if (!check->ReturnValue && check->ControlledPawn && ClassDerivesFrom(decorator->Class, "BTD_PlayerInSpawnTrigger_C") &&
                    enemies.HostKeptNearPhantom(check->ControlledPawn))
                {
                    check->ReturnValue = true;
                    spawnTriggerOverrides++;
                    return;
                }
                if (!ClassDerivesFrom(decorator->Class, "BTD_CheckEnemyType_C")) return;
                if (check->ReturnValue || !check->ControlledPawn || !check->ControlledPawn->IsA(ASpartaAICharacter::StaticClass())) return;
                AActor* target = static_cast<ASpartaAICharacter*>(check->ControlledPawn)->CurrentTarget;
                if (PuppetOwner(target) == net::InvalidId) return;
                check->ReturnValue = true;
            }

            // Хост, перед вызовом: запуск способности захвата и запуск парной анимации у врага
            void HostGrabCall(UObject* object, UFunction* function, void* params, bool activate)
            {
                if (!session || !session->IsActive() || !session->IsHost() || !object->Class) return;
                AActor* enemy = object->Outer && object->Outer->IsA(ASpartaAICharacter::StaticClass()) ? static_cast<AActor*>(object->Outer) : nullptr;
                if (!enemy) return;
                if (activate)
                {
                    if (!ClassDerivesFrom(object->Class, "GA_Attack_Base_Melee_GrabAttack_C")) return;
                    AActor* target = static_cast<ASpartaAICharacter*>(enemy)->CurrentTarget;
                    bool onPhantom = PuppetOwner(target) != net::InvalidId;
                    SetBoolProperty(object, "CheckPossibleEnemyType", !onPhantom);  // экземпляр общий для всех целей этого врага
                    if (onPhantom)
                    {
                        grabAbilities[enemy] = object;
                        if (grabLogs++ < 40) Log("захват: %s начинает %s по фантому", enemy->GetName().c_str(), object->Class->GetName().c_str());
                    }
                    return;
                }
                if (!ClassDerivesFrom(object->Class, "GA_PairedAnimation_C") || !params) return;
                auto* event = static_cast<FGameplayEventData*>(params);  // K2_ActivateAbilityFromEvent: EventData — первый параметр
                if (event->EventTag.TagName.ToString() != "Event.Animation.Paired.Instigator") return;
                AActor* victim = PuppetOwner(event->Target) != net::InvalidId ? event->Target : PuppetOwner(event->Instigator) != net::InvalidId ? event->Instigator : nullptr;
                uint8_t guest = PuppetOwner(victim);
                if (guest == net::InvalidId) return;
                uint16_t id = enemies.HostIdOf(enemy);
                UObject* instigatorMontage = event->OptionalObject ? GetObjectProperty(event->OptionalObject, "Montage") : nullptr;
                auto it = grabAbilities.find(enemy);
                UObject* participantMontage = it != grabAbilities.end() ? GetObjectProperty(it->second, "PairedParticipantAnim") : nullptr;
                Log("захват: %s (враг %d) схватил фантома гостя %d — монтаж врага %s, жертвы %s", enemy->GetName().c_str(), id, guest,
                    instigatorMontage ? instigatorMontage->GetName().c_str() : "нет", participantMontage ? participantMontage->GetName().c_str() : "нет");
                if (!id || !instigatorMontage || !participantMontage) return;
                net::ByteWriter w;
                w.U16(id);
                w.Str(PackPath(PathName(instigatorMontage)));
                w.Str(PackPath(PathName(participantMontage)));
                session->Send(guest, static_cast<uint8_t>(GameMsg::EnemyGrab), w, true);
            }

            // Указатель на союзника (просьба пользователя 09.11: далеко отошедшего напарника не найти): над фантомом метка «имя, расстояние» —
            // компонент-виджет в экранном пространстве, движок сам ставит его над актором на любом расстоянии. AHUD::ReceiveDrawHUD в этой
            // игре не вызывается (HUD есть, bShowHUD 1 — интерфейс на UMG). Ближе AllyLabelMinDistance метка спрятана
            // Разведка (09.11): враг уходит в (0,0,0) из EndPlay своего спавнера (BP_Spawner.ReceiveEndPlay → TryDespawnEnemy). Какие спавнеры
            // выходят из мира, почему (EEndPlayReason: 0 уничтожен, 1 смена уровня, 3 убран из мира — выгрузка ячейки/слоя) и в какой ячейке
            void NoteSpawnerEndPlay(UObject* spawner, void* params)
            {
                if (!session || !session->IsActive() || !session->IsHost() || spawnerEndLogs >= 80) return;
                if (!spawner->IsA(AActor::StaticClass()) || !ClassDerivesFrom(spawner->Class, "BP_Spawner_C")) return;
                auto* actor = static_cast<AActor*>(spawner);
                uint8_t reason = params ? *static_cast<uint8_t*>(params) : 255;
                FVector at = actor->K2_GetActorLocation();
                APawn* own = LocalPawn();
                FVector o = own ? own->K2_GetActorLocation() : FVector{};
                double toMe = sqrt((at.X - o.X) * (at.X - o.X) + (at.Y - o.Y) * (at.Y - o.Y)) / 100.0, toPhantom = -1;
                for (auto& [id, remote] : remotes)
                    if (ACharacter* puppet = remote.puppet.Actor())
                    {
                        FVector p = puppet->K2_GetActorLocation();
                        double d = sqrt((at.X - p.X) * (at.X - p.X) + (at.Y - p.Y) * (at.Y - p.Y)) / 100.0;
                        if (toPhantom < 0 || d < toPhantom) toPhantom = d;
                    }
                UObject* level = actor->Outer;
                UObject* cell = level && level->Outer ? level->Outer->Outer : nullptr;
                spawnerEndLogs++;
                Log("спавнер вышел из мира: %s, причина %d, в %.0f м от меня и в %.0f м от фантома, ячейка %s, в (%.0f %.0f)", actor->GetName().c_str(), reason,
                    toMe, toPhantom, cell ? cell->GetName().c_str() : "нет", at.X, at.Y);
            }

            // Разведка (10.11, дёрганье врагов у фантома): враги с тегом AI.Options.DisableLeashAndDespawn — не пытается ли игра раз за разом
            // запускать «поводок» (GA_AllEnemies_Retreat / RetreatAndDespawn, обе отказывают при теге). Счёт вызовов функций этих способностей:
            // первые вызовы — в лог с владельцем, итоги — раз в 5 с (TickLeashSummary)
            void NoteLeashCall(UObject* object, UFunction* function)
            {
                if (!session || !session->IsActive() || !session->IsHost() || !object->Class) return;
                auto found = leashClasses.find(object->Class);
                if (found == leashClasses.end())
                {
                    // + выход HeadTree из-под земли: у далёкого от хоста врага ComeUp начинается и сразу кончается (ручная игра 10.11 07:35)
                    std::string cls = object->Class->GetName();
                    found = leashClasses.emplace(object->Class, cls.find("AllEnemies_Retreat") != std::string::npos ||
                        cls.find("GA_HeadTree_ComeUp") != std::string::npos || cls.find("GA_HeadTree_GoUnderground") != std::string::npos).first;
                }
                if (!found->second) return;
                std::string fn = function->GetName();
                // Разведка 11.11: ComeUp у далёкого от хоста HeadTree отменяется через 30–100 мс и стартует снова (автотест far,
                // цель при этом не меняется). Версия: враг стоит на границе расстояния одного из декораторов дерева (340 / 800 / 1500)
                // либо FightTarget в памяти дерева — не тот, что CurrentTarget. Расстояния и цели в момент запуска и отмены
                if (comeUpLogs < 60 && object->Outer && object->Outer->IsA(ASpartaAICharacter::StaticClass()) &&
                    object->Class->GetName().find("GA_HeadTree_ComeUp") != std::string::npos &&
                    (fn == "K2_ActivateAbility" || fn.rfind("OnCancelled", 0) == 0 || fn.rfind("OnCompleted", 0) == 0))
                {
                    comeUpLogs++;
                    auto* enemy = static_cast<ASpartaAICharacter*>(object->Outer);
                    FVector at = enemy->K2_GetActorLocation();
                    auto describe = [&](UObject* target) -> std::string {
                        if (!target || !target->IsA(AActor::StaticClass())) return "нет";
                        FVector t = static_cast<AActor*>(target)->K2_GetActorLocation();
                        double flat = sqrt((t.X - at.X) * (t.X - at.X) + (t.Y - at.Y) * (t.Y - at.Y));
                        char text[160];
                        sprintf_s(text, "%s в %.0f см по земле, %.0f по высоте", target->Class->GetName().c_str(), flat, t.Z - at.Z);
                        return text;
                    };
                    Log("выход HeadTree: %s у %s — цель %s; FightTarget %s; задача дерева %s", fn.substr(0, 18).c_str(), enemy->GetName().c_str(),
                        describe(enemy->CurrentTarget).c_str(), describe(BlackboardActor(enemy, "FightTarget")).c_str(), ActiveBTTask(enemy).c_str());
                    // Прогон 07:34: расстояние (650–830 см) и цель в норме, но высота врага между запуском и отменой каждый раз
                    // отличается на 5 см — проверить режим движения (падение?) и теги состояния
                    FVector v = enemy->GetVelocity();
                    UAnimInstance* enemyAnim = enemy->Mesh ? enemy->Mesh->GetAnimInstance() : nullptr;
                    UAnimMontage* active = enemyAnim ? enemyAnim->GetCurrentActiveMontage() : nullptr;
                    Log("      высота %.1f, скорость по высоте %.0f, режим движения %d, монтаж %s, теги:%s", at.Z, v.Z,
                        enemy->CharacterMovement ? static_cast<int>(enemy->CharacterMovement->MovementMode) : -1,
                        active ? active->GetName().c_str() : "нет", OwnedTagsText(enemy).c_str());
                }
                // Кто отменяет: стек игрового потока в момент OnCancelled (адреса в exe — дальше tools\ghidra\DecompileRva.java) и
                // след всех вызовов UFunction у этого врага, его контроллера и дерева на 0.6 с вперёд (до следующей отмены)
                if (fn.rfind("OnCancelled", 0) == 0 && object->Outer && object->Outer->IsA(ASpartaAICharacter::StaticClass()) &&
                    object->Class->GetName().find("GA_HeadTree_ComeUp") != std::string::npos && enemyTraces < 3 && now >= enemyTraceUntil)
                {
                    enemyTraces++;
                    traceEnemy = object->Outer;
                    traceController = static_cast<ASpartaAICharacter*>(object->Outer)->Controller;
                    enemyTraceUntil = now + 0.6;
                    enemyTraceLines = 0;
                    void* frames[48];
                    USHORT count = CaptureStackBackTrace(0, 48, frames, nullptr);
                    auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                    std::string stack;
                    for (USHORT i = 0; i < count; i++)
                    {
                        auto address = reinterpret_cast<uintptr_t>(frames[i]);
                        HMODULE module = nullptr;
                        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(frames[i]), &module);
                        char text[40];
                        if (reinterpret_cast<uintptr_t>(module) == base) sprintf_s(text, " exe+0x%llX", static_cast<unsigned long long>(address - base));
                        else sprintf_s(text, " [%s]", module ? "dll" : "?");
                        stack += text;
                    }
                    Log("след отмены ComeUp %d у %s, стек:%s", enemyTraces, object->Outer->GetName().c_str(), stack.c_str());
                }
                leashCounts[object->Class->GetName() + "." + fn]++;
                if (leashLogs < 120)
                {
                    leashLogs++;
                    Log("поводок: %s.%s, владелец %s", object->GetName().c_str(), fn.c_str(), object->Outer ? object->Outer->GetName().c_str() : "нет");
                }
            }

            bool EnemyTraceActive() const { return traceEnemy && now < enemyTraceUntil && enemyTraceLines < 160; }

            // Из хука: вызов относится к врагу под следом (сам враг, его контроллер или объект внутри них — способности, дерево)?
            // result: −1 — до вызова, 0/1 — итог проверки декоратора после вызова
            void NoteEnemyTrace(UObject* object, UFunction* function, void* params, int result)
            {
                bool related = false;
                UObject* each = object;
                for (int depth = 0; depth < 6 && each && !related; depth++, each = each->Outer)
                    related = each == traceEnemy || each == traceController;
                if (!related && result >= 0 && params)
                    related = static_cast<Params::BTDecorator_BlueprintBase_PerformConditionCheckAI*>(params)->ControlledPawn == traceEnemy;
                if (!related) return;
                enemyTraceLines++;
                if (result >= 0)
                    Log("  след: проверка %s = %d", object->Class->GetName().c_str(), result);
                else
                    Log("  след: %s.%s (%s)", object->Class->GetName().c_str(), function->GetName().c_str(), object->GetName().c_str());
            }

            void TickLeashSummary(double now)
            {
                if (now - lastSpawnTriggerLog >= 15.0 && spawnTriggerOverrides)
                {
                    lastSpawnTriggerLog = now;
                    Log("враги (хост): «игрок в зоне спавна» = да для врагов у гостя — %d раз за 15 с", spawnTriggerOverrides);
                    spawnTriggerOverrides = 0;
                }
                if (now - lastLeashSummary < 5.0 || leashCounts.empty()) return;
                lastLeashSummary = now;
                std::string text;
                for (auto& [name, count] : leashCounts)
                    text += " " + name + "=" + std::to_string(count);
                Log("поводок за 5 с:%s", text.c_str());
                leashCounts.clear();
            }

            // Для сверки с отладочной картой (Ctrl+F2): где фантомы в мировых координатах в этот момент
            // Разведка 16.11: после кат-сцены TarGolem у обоих белый материал и нет бега/ходьбы фантома — снимок своего персонажа
            // и фантомов (в начале и конце сцены, через 3/15/60 с после, и по Ctrl+F8 — точка отсчёта до сцены)
            void LogCharacterProbe(const char* why)
            {
                APawn* pawn = LocalPawn();
                if (pawn && pawn->IsA(ACharacter::StaticClass()))
                    Log("разведка сцены (%s): свой — %s", why, CharacterProbeText(static_cast<ACharacter*>(pawn)).c_str());
                for (auto& [id, remote] : remotes)
                    if (ACharacter* puppet = remote.puppet.Actor())
                        Log("разведка сцены (%s): фантом «%s» — %s", why, remote.name.c_str(), CharacterProbeText(puppet).c_str());
            }

            void LogPuppetPositions()
            {
                for (auto& [id, remote] : remotes)
                    if (ACharacter* puppet = remote.puppet.Actor())
                    {
                        FVector p = puppet->K2_GetActorLocation();
                        Log("отладочная карта: фантом «%s» (%s) в (%.0f %.0f %.0f)", remote.name.c_str(), puppet->GetName().c_str(), p.X, p.Y, p.Z);
                    }
            }

            // Панель союзников справа на экране (просьба пользователя 09.11, вместо метки над головой): имя, здоровье, расстояние, погиб ли.
            // Здоровье — из PlayerState союзника (v28). AHUD::ReceiveDrawHUD в этой игре не вызывается — виджет UMG (ShowSidePanel)
            static bool AllyOnScreen(APawn* own, ACharacter* ally)
            {
                if (!own->Controller || !own->Controller->IsA(APlayerController::StaticClass())) return false;
                auto* controller = static_cast<APlayerController*>(own->Controller);
                FVector chest = ally->K2_GetActorLocation();
                chest.Z += 50.0;
                FVector2D screen{};
                if (!controller->ProjectWorldLocationToScreen(chest, &screen, true)) return false;
                int32 sx = 0, sy = 0;
                controller->GetViewportSize(&sx, &sy);
                if (screen.X < 0 || screen.Y < 0 || screen.X > sx || screen.Y > sy) return false;
                return controller->LineOfSightTo(ally, FVector{}, false);
            }

            void TickAllyPanel(double now)
            {
                if (now - lastAllyLabels < 0.5) return;
                lastAllyLabels = now;
                APawn* own = LocalPawn();
                std::vector<AllyPanelRow> rows;
                std::string text;  // всё, что на панели, — для проверки «изменилось ли»
                if (own && session && session->IsActive())
                {
                    FVector ownPos = own->K2_GetActorLocation();
                    for (auto& [id, remote] : remotes)
                    {
                        if (remote.received < 0) continue;
                        std::string line = remote.name;
                        char part[96];
                        float health = -1.0f;
                        if (remote.down)
                            line += "   погиб";
                        else if (remote.state.health >= 0 && remote.state.maxHealth > 0)
                            health = remote.state.health / remote.state.maxHealth;
                        if (ACharacter* ally = remote.puppet.Actor())
                        {
                            FVector p = ally->K2_GetActorLocation();
                            double dist = sqrt((p.X - ownPos.X) * (p.X - ownPos.X) + (p.Y - ownPos.Y) * (p.Y - ownPos.Y) + (p.Z - ownPos.Z) * (p.Z - ownPos.Z));
                            // Союзник в зоне видимости (просьба пользователя 10.11) — строку прячем: ближе AllyPanelHideDistance, точка
                            // союзника внутри окна и камера видит его (LineOfSightTo). WasRecentlyRendered не годится: верен и от одной тени
                            // (автотест 10.11 — союзник за спиной, панель спрятана). Две проверки подряд (1 с), чтобы не мигала
                            bool visible = !remote.down && dist < AllyPanelHideDistance && AllyOnScreen(own, ally);
                            if (visible)
                                remote.visibleChecks = remote.visibleChecks < 0 ? 1 : remote.visibleChecks + 1;
                            else
                                remote.visibleChecks = remote.visibleChecks > 0 ? -1 : remote.visibleChecks - 1;
                            if (remote.visibleChecks >= 2) remote.panelHidden = true;
                            if (remote.visibleChecks <= -2) remote.panelHidden = false;
                            snprintf(part, sizeof(part), "   %.0f м", dist / 100.0);
                            line += part;
                        }
                        else
                        {
                            line += "   не в этом мире";
                            remote.panelHidden = false;
                            remote.visibleChecks = 0;
                        }
                        rows.push_back({ line, health, remote.panelHidden, remote.name, remote.down ? nullptr : remote.puppet.Actor() });
                        snprintf(part, sizeof(part), " [%.0f%%]%s\n", health * 100.0f, remote.panelHidden ? " спрятана" : "");
                        text += line + part;
                    }
                }
                if (text == shownAllyPanel) return;
                shownAllyPanel = text;
                ShowAllyPanel(own, rows);
                if (!text.empty() && allyMarkerLogs++ < 3) Log("панель союзников: %s", text.c_str());
            }

            // Разведка (08.11): при захвате у хоста появлялись белые «копии» гостя. Какие акторы появляются возле фантома
            void NoteActorNearPuppet(AActor* spawned)
            {
                if (!session || !session->IsActive() || nearPuppetLogs >= 80) return;
                FVector p = spawned->K2_GetActorLocation();
                for (auto& [id, remote] : remotes)
                {
                    ACharacter* puppet = remote.puppet.Actor();
                    if (!puppet || puppet == spawned) continue;
                    FVector q = puppet->K2_GetActorLocation();
                    double d = sqrt((p.X - q.X) * (p.X - q.X) + (p.Y - q.Y) * (p.Y - q.Y) + (p.Z - q.Z) * (p.Z - q.Z));
                    if (d > 1000.0) continue;
                    nearPuppetLogs++;
                    UObject* owner = spawned->Owner;
                    Log("рядом с фантомом %d появился %s (%s), владелец %s, в %.0f см, монтаж фантома %s", id, spawned->GetName().c_str(),
                        spawned->Class->GetName().c_str(), owner ? owner->GetName().c_str() : "нет", d,
                        ActiveMontageOf(puppet) ? ActiveMontageOf(puppet)->GetName().c_str() : "нет");
                    return;
                }
            }

            // Гость: враг хоста схватил мой фантом — та же парная анимация у копии врага и у меня
            void ClientGrab(net::ByteReader& payload)
            {
                uint16_t id = payload.U16();
                std::string instigatorPath = UnpackPath(payload.Str()), participantPath = UnpackPath(payload.Str());
                if (!payload.Ok()) return;
                ASpartaCharacter* copy = enemies.ClientActorOf(id);
                APawn* own = LocalPawn();
                // Удар захвата отменён рывком/неуязвимостью — гость увернулся, захвата у него нет
                if (lastVetoEnemy == id && now - lastVetoAt < 1.5)
                {
                    Log("захват: враг %d — удар захвата был отменён рывком, захват не повторяю", id);
                    return;
                }
                UObject* instigatorMontage = LoadAsset(instigatorPath), *participantMontage = LoadAsset(participantPath);
                Log("захват: враг %d схватил меня — копия %s, монтажи %s / %s", id, copy ? copy->GetName().c_str() : "нет",
                    instigatorMontage ? instigatorMontage->GetName().c_str() : "не загрузился", participantMontage ? participantMontage->GetName().c_str() : "не загрузился");
                if (!copy || !own || !instigatorMontage || !participantMontage) return;
                // Разведка (08.11 20:13): копия слизня захват не начала, у копии TarredVestige работало — состояние копии до запуска
                Log("захват: копия до запуска — спрятана %d, смерть %d, теги:%s", copy->bHidden,
                    copy->HealthComponent ? static_cast<int>(DeathState(copy->HealthComponent)) : -1, OwnedTagsText(copy).c_str());
                TriggerPairedAnimation(copy, own, instigatorMontage, participantMontage);
                Log("захват: копия после запуска — State.Animation.Paired %d, теги:%s", GameplayTagCount(copy, "State.Animation.Paired"), OwnedTagsText(copy).c_str());
                grabEnemy = id;
                grabMontage = participantMontage;
                // Разведка: своя GA_PairedAnimation прерывалась через 4 мс, а монтаж жертвы через 8 мс ещё играл — дважды запущен?
                auto active = [](ACharacter* character) {
                    UAnimInstance* anim = character && character->Mesh ? character->Mesh->GetAnimInstance() : nullptr;
                    UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
                    char text[160];
                    snprintf(text, sizeof(text), "%s (%.2f)", montage ? montage->GetName().c_str() : "нет", montage ? anim->Montage_GetPosition(montage) : 0.0f);
                    return std::string(text);
                };
                Log("захват: сразу после запуска — у меня %s, у копии %s", active(static_cast<ACharacter*>(own)).c_str(), active(copy).c_str());
            }

            ASpartaCharacter* PuppetActor(uint8_t id)
            {
                auto it = remotes.find(id);
                ACharacter* actor = it != remotes.end() ? it->second.puppet.Actor() : nullptr;
                return actor && actor->IsA(ASpartaCharacter::StaticClass()) ? static_cast<ASpartaCharacter*>(actor) : nullptr;
            }

            void OnMessage(uint8_t fromId, uint8_t type, net::ByteReader& payload) override
            {
                if (HandleHitMessage(fromId, type, payload)) return;
                if (!session->IsHost() && fromId == net::HostId && HandleEnemyMessage(type, payload)) return;
                if (type == static_cast<uint8_t>(GameMsg::PowerInfo))
                {
                    uint32_t power = payload.U32();
                    if (payload.Ok() && session->IsHost())
                    {
                        remotePower[fromId] = power;
                        Log("сила: у «%s» (id %d) мрак за игру %d", remotes[fromId].name.c_str(), fromId, power);
                    }
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::Dismiss))
                {
                    auto reason = static_cast<DismissReason>(payload.U8());
                    if (payload.Ok() && !session->IsHost() && fromId == net::HostId && !OwnStory()) GoHome(DismissText(reason));
                    return;
                }
                // Помощнику и захватчику — без сюжета хоста и его отдыха: точки возрождения, меню костра и общий отдых не для них
                // (кат-сцены показываем: запись сохранений у них запрещена, последствия сцены пропадут при возвращении домой)
                if (!OwnStory() && (type == static_cast<uint8_t>(GameMsg::RespawnPoint) || type == static_cast<uint8_t>(GameMsg::CampAction) ||
                                    type == static_cast<uint8_t>(GameMsg::RestGo) || type == static_cast<uint8_t>(GameMsg::PullToHost) ||
                                    type == static_cast<uint8_t>(GameMsg::DeathRelease)))
                    return;
                if (type == static_cast<uint8_t>(GameMsg::Appearance))
                {
                    AppearanceInfo info;
                    if (!info.Read(payload)) return;
                    if (session->IsHost())
                    {
                        info.playerId = fromId;
                        SendAppearance(info, net::InvalidId, fromId);  // переслать остальным гостям
                    }
                    if (info.playerId == session->LocalId()) return;
                    Remote& remote = remotes[info.playerId];
                    remote.appearance = info;
                    remote.puppet.SetAppearance(info);
                    Log("внешность «%s» (id %d): %s, слоёв анимации %zu", remote.name.c_str(), info.playerId,
                        info.mesh.c_str(), info.layers.size());
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::Montage))
                {
                    MontageEvent event;
                    if (!event.Read(payload)) return;
                    if (session->IsHost())
                    {
                        event.playerId = fromId;
                        net::ByteWriter w;
                        event.Write(w);
                        session->Broadcast(type, w, true, fromId);
                    }
                    if (event.playerId == session->LocalId()) return;
                    remotes[event.playerId].puppet.AddMontage(event);
                    if (event.play)
                    {
                        lastRemoteMontage = now;
                        NoteRemoteCameraStates(event.path);
                    }
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::BeaconEnter))
                {
                    std::string name = payload.Str();
                    if (!payload.Ok() || name.empty()) return;
                    if (session->IsHost())
                    {
                        net::ByteWriter w;
                        w.Str(name);
                        session->Broadcast(type, w, true, fromId);  // остальным гостям
                    }
                    OnRemoteBeaconEnter(name);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::RespawnPoint))
                {
                    std::string area = payload.Str(), point = payload.Str();
                    if (!payload.Ok() || area.empty() || point.empty()) return;
                    respawnPoints[area] = point;
                    if (session->IsHost())
                    {
                        net::ByteWriter w;
                        w.Str(area);
                        w.Str(point);
                        session->Broadcast(type, w, true, fromId);
                    }
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::CinematicSkip))
                {
                    std::string name = payload.Str();
                    uint8_t kind = payload.U8(), votes = payload.U8(), needed = payload.U8();
                    if (!payload.Ok()) return;
                    OnRemoteSkip(fromId, name, kind, votes, needed);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::Breakable))
                {
                    std::string name = payload.Str();
                    float at[3] = { payload.F32(), payload.F32(), payload.F32() };
                    if (!payload.Ok() || name.empty()) return;
                    if (session->IsHost())
                    {
                        net::ByteWriter w;
                        w.Str(name);
                        for (float v : at) w.F32(v);
                        session->Broadcast(type, w, true, fromId);  // остальным гостям
                    }
                    OnRemoteBreakable(fromId, name, at);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::Campfire))
                {
                    std::string name = payload.Str();
                    uint8_t state = payload.U8();
                    if (!payload.Ok() || name.empty()) return;
                    if (session->IsHost())
                    {
                        net::ByteWriter w;
                        w.Str(name);
                        w.U8(state);
                        session->Broadcast(type, w, true, fromId);  // остальным гостям
                    }
                    OnRemoteCampfire(name, state);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::CampAction))
                {
                    std::string action = payload.Str(), area = payload.Str(), arg = payload.Str();
                    uint8_t input = payload.U8();
                    if (!payload.Ok() || session->IsHost() || fromId != net::HostId || action.empty()) return;
                    OnRemoteCampAction(action, area, arg, input);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::Cinematic))
                {
                    std::string name = payload.Str();
                    if (!payload.Ok() || name.empty() || session->IsHost() || fromId != net::HostId) return;
                    // С test8 — ещё точка актора сцены (у хоста test7 и раньше её нет: чтение не удастся — точки нет)
                    float at[3] = { payload.F32(), payload.F32(), payload.F32() };
                    OnRemoteCinematic(name, payload.Ok(), at);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::Interact))
                {
                    std::string name = payload.Str();
                    if (!payload.Ok() || name.empty()) return;
                    if (session->IsHost())
                    {
                        net::ByteWriter w;
                        w.Str(name);
                        session->Broadcast(type, w, true, fromId);  // остальным гостям
                    }
                    OnRemoteInteract(name);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::LiftMove))
                {
                    std::string name = payload.Str();
                    bool fromTop = payload.U8() != 0;
                    if (!payload.Ok()) return;
                    if (session->IsHost())
                    {
                        net::ByteWriter w;
                        w.Str(name);
                        w.U8(fromTop ? 1 : 0);
                        session->Broadcast(type, w, true, fromId);  // остальным гостям
                    }
                    lifts.OnMove(name, fromTop, now);
                    return;
                }
                if (type >= static_cast<uint8_t>(GameMsg::AllySpawn) && type <= static_cast<uint8_t>(GameMsg::AllyLook))
                {
                    // Хост пересылает сообщения о союзнике гостя остальным гостям как есть
                    if (session->IsHost())
                    {
                        net::ByteWriter relay;
                        relay.Raw(payload.Rest(), payload.Remaining());
                        session->Broadcast(type, relay, type != static_cast<uint8_t>(GameMsg::AllyState), fromId);
                    }
                    if (type == static_cast<uint8_t>(GameMsg::AllySpawn))
                    {
                        AllySpawnMsg msg;
                        if (msg.Read(payload) && msg.owner != session->LocalId()) allies.OnSpawn(msg, now);
                    }
                    else if (type == static_cast<uint8_t>(GameMsg::AllyState))
                    {
                        AllyStateMsg msg;
                        if (msg.Read(payload) && msg.owner != session->LocalId()) allies.OnState(msg, now);
                    }
                    else if (type == static_cast<uint8_t>(GameMsg::AllyLook))
                    {
                        AllyLookMsg msg;
                        if (msg.Read(payload) && msg.owner != session->LocalId()) allies.OnLook(msg);
                    }
                    else
                    {
                        uint8_t owner = payload.U8(), id = payload.U8();
                        if (!payload.Ok() || owner == session->LocalId()) return;
                        if (type == static_cast<uint8_t>(GameMsg::AllyGone))
                            allies.OnGone(owner, id);
                        else if (MontageEvent event; event.Read(payload))
                            allies.OnMontage(owner, id, event);
                    }
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::PlayerProjectile))
                {
                    PlayerProjectileMsg msg;
                    if (!msg.Read(payload)) return;
                    if (session->IsHost())
                    {
                        msg.playerId = fromId;
                        net::ByteWriter w;
                        msg.Write(w);
                        session->Broadcast(type, w, false, fromId);
                    }
                    if (msg.playerId != session->LocalId() && !waitingGround) effects.OnPlayerProjectile(msg, LocalPawn());
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::GameplayCue))
                {
                    uint8_t playerId = payload.U8();
                    auto kind = static_cast<CueKind>(payload.U8());
                    std::string tag = payload.Str();
                    if (!payload.Ok()) return;
                    if (session->IsHost())
                    {
                        playerId = fromId;
                        WriteCue(kind, tag, playerId, fromId);
                    }
                    if (playerId != session->LocalId()) remotes[playerId].puppet.AddCue(kind, tag);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::RestRequest))
                {
                    std::string area = payload.Str();
                    if (!payload.Ok() || !session->IsHost()) return;
                    Log("отдых: «%s» (id %d) %s", remotes[fromId].name.c_str(), fromId,
                        area.empty() ? "отменил ожидание" : ("ждёт у " + area).c_str());
                    SetRestReady(fromId, area);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::RestGo))
                {
                    std::string area = payload.Str();
                    if (payload.Ok() && !session->IsHost() && fromId == net::HostId) StartRest(area);
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::DownState))
                {
                    uint8_t id = payload.U8();
                    bool down = payload.U8() != 0;
                    if (!payload.Ok()) return;
                    if (session->IsHost())
                    {
                        Log("смерть: «%s» (id %d) %s", remotes[fromId].name.c_str(), fromId, down ? "погиб" : "снова в мире");
                        SetDown(fromId, down);
                    }
                    else if (fromId == net::HostId && id != session->LocalId())
                    {
                        SetRemoteDown(id, down);
                        // Хост погиб — помощник уходит домой (как призрак в Souls); захватчик — тоже: он победил. Не сразу: мгновенный
                        // уход обрывал фантома у хоста посреди движения (19.11, со слов пользователя «модель зависла»)
                        if (id == net::HostId && down && !OwnStory() && goHomeAt < 0)
                        {
                            goHomeWhy = localRole == Role::Invader ? "хост погиб — победа" : DismissText(DismissReason::HostDied);
                            goHomeAt = now + (localRole == Role::Invader ? InvaderVictoryDelay : HelperLeaveDelay);
                            Log("сессия: %s — вернусь в свой мир через %.0f с", goHomeWhy.c_str(), goHomeAt - now);
                        }
                    }
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::DeathRelease))
                {
                    if (!session->IsHost() && fromId == net::HostId) ReleaseDeath();
                    return;
                }
                if (type == static_cast<uint8_t>(GameMsg::PullToHost))
                {
                    // Хост вернулся после смерти у своего костра — гость к нему
                    // Только если погибали оба (хост вернулся у своего костра, гость — у своего). Если гость жив и хост вернулся
                    // через его отдых, они и так у одного костра — никаких переносов (18.11, пользователь)
                    if (!session->IsHost() && fromId == net::HostId && !ownDown && bothDown)
                    {
                        teleportRequested = true;
                        bothDown = false;
                    }
                    return;
                }
                if (type != static_cast<uint8_t>(GameMsg::PlayerState)) return;
                PlayerState state;
                if (!state.Read(payload)) return;
                if (session->IsHost())
                {
                    state.playerId = fromId;  // гость не может выдать себя за другого
                    net::ByteWriter w;
                    state.Write(w);
                    session->Broadcast(type, w, false, fromId);
                }
                if (state.playerId == session->LocalId()) return;
                Remote& remote = remotes[state.playerId];
                if (remote.received >= 0 && !TimeNewer(state.time, remote.state.time)) return;  // устаревший
                remote.state = state;
                remote.received = now;
                remote.puppet.AddSnapshot(state, now);
            }

        private:
            struct Remote
            {
                std::string name;
                AppearanceInfo appearance;
                PlayerState state;
                double received = -1;
                bool down = false;  // погиб: фантом доигрывает смерть (PhantomDeathLinger) и убирается
                double downSince = 0;
                int visibleChecks = 0;  // панель: подряд проверок «фантом на экране и близко» (+) / «не виден» (−)
                bool panelHidden = false;
                double stunnedUntil = -1;  // PvP: я сломал его шкалу пробоя — до этого времени его можно добить
                StopTrace stopTrace;
                Puppet puppet;  // фантом в своём мире; разрушается вместе с записью
            };

            // Отложенное событие костра — повторяется, когда отдыхают все
            struct PendingRest
            {
                bool active = false;
                AActor* area = nullptr;
                int32_t index = 0;
                UFunction* function = nullptr;
                std::vector<uint8_t> params;  // копия параметров события (делегат взаимодействия)
                std::string name;             // имя актора костра — одинаковое в обоих мирах (размещён в уровне)
            };

            // area пусто — игрок отменил ожидание. Решает хост
            void SetRestReady(uint8_t id, const std::string& area)
            {
                if (!session->IsHost())
                {
                    net::ByteWriter w;
                    w.Str(area);
                    session->Send(net::HostId, static_cast<uint8_t>(GameMsg::RestRequest), w, true);
                    return;
                }
                if (area.empty())
                    restReady.erase(id);
                else
                    restReady[id] = area;
                BroadcastRestCount();
                CheckRestGo();
            }

            // Хост: сколько живых игроков уже ждут отдыха у костра — в подсказку ожидания всем («… 1/2»)
            void BroadcastRestCount()
            {
                if (!session || !session->IsHost()) return;
                std::string area = localRest.active ? localRest.name : restReady.empty() ? "" : restReady.begin()->second;
                int ready = 0, total = 0;
                for (auto& [id, name] : session->Players())
                {
                    if (downPlayers.count(id) || !StoryRole(RoleOf(id))) continue;
                    total++;
                    auto it = restReady.find(id);
                    if (it != restReady.end() && it->second == area) ready++;
                }
                std::string count = area.empty() || total < 2 ? "" : std::to_string(ready) + "/" + std::to_string(total);
                if (count == restCount) return;
                restCount = count;
                net::ByteWriter w;
                w.Str("Ready");
                w.Str(area);
                w.Str(count);
                w.U8(0);
                session->Broadcast(static_cast<uint8_t>(GameMsg::CampAction), w, true);
            }

            // Хост: все живые игроки сессии ждут у одного костра — отдыхаем (погибшие наблюдают и вернутся при отдыхе)
            void CheckRestGo()
            {
                if (restReady.empty()) return;
                const std::string& area = restReady.begin()->second;
                for (auto& [id, name] : session->Players())
                {
                    if (downPlayers.count(id) || !StoryRole(RoleOf(id))) continue;
                    auto it = restReady.find(id);
                    if (it == restReady.end() || it->second != area) return;
                }
                std::string go = area;
                restReady.clear();
                restCount.clear();  // следующее ожидание начнётся с нового счёта
                Log("отдых: все у %s — отдыхаем", go.c_str());
                DismissGhosts(DismissReason::HostRested, false);
                net::ByteWriter w;
                w.Str(go);
                session->Broadcast(static_cast<uint8_t>(GameMsg::RestGo), w, true);
                StartRest(go);
            }

            // Повторить своё отложенное событие костра — меню, сохранение, возрождение врагов, как в одиночной игре
            void StartRest(const std::string& area)
            {
                // Погибший наблюдал — напарник отдыхает: перезагрузиться у своего костра (потом телепорт к хосту)
                if (spectate.active)
                {
                    // Возрождаться у этого костра, а не у своего последнего (18.11: хост умер, гость отдохнул у нового костра в хабе —
                    // хост появился у старого, а гостя мод потом пытался перенести к нему). Костёр загружен — его SetPlayerStart, как при
                    // отдыхе; нет — точка, которую прислал отдыхающий (сообщение RespawnPoint)
                    APawn* pawn = LocalPawn();
                    AActor* areaActor = nullptr;
                    if (pawn)
                        for (AActor* candidate : LandingAreas(pawn))
                            if (candidate->GetName() == area) areaActor = candidate;
                    auto known = respawnPoints.find(area);
                    bool set = areaActor ? SetLandingAreaRespawn(areaActor)
                        : known != respawnPoints.end() && pawn && SetRespawnPlayerStart(pawn, known->second);
                    Log("смерть: напарник отдыхает у %s — возвращаюсь туда (точка возрождения %s)", area.c_str(),
                        set ? (areaActor ? "по костру" : known->second.c_str()) : "НЕ поставлена — появлюсь у своего костра");
                    ScheduleDeathReplay();
                    return;
                }
                if (!localRest.active || localRest.name != area || !IsAlive(localRest.area, localRest.index))
                {
                    Log("отдых: команда отдыхать у %s, но я там не жду", area.c_str());
                    localRest = {};
                    return;
                }
                // Не отсюда: тик вызывается изнутри ProcessEvent случайного объекта, а отдых уничтожает и пересоздаёт
                // врагов — если этот объект враг, игра вернётся в уничтоженный (вылет гостя 03.11). Повтор — в
                // TryReplayRest, когда ProcessEvent придёт к объекту, которого отдых не тронет
                replayRest = std::move(localRest);
                localRest = {};
                replayRestSince = now;
                spawnersInside.clear();  // отдых возрождает врагов: спавнеры снова можно запускать
                enemies.Rested();
                Log("отдых: отдыхаю у %s (жду безопасного вызова)", area.c_str());
            }

        public:
            // Из хука ProcessEvent, вне тика: outer — объект, чей ProcessEvent сейчас начнётся. Объект отложенного
            // вызова (костёр, экран смерти), свой персонаж и его контроллер при отдыхе не уничтожаются — изнутри их
            // вызова повторить событие безопасно
            bool ReplayPending() const
            {
                return replayRest.active || replayDeath.active || (hostLeftResetAt >= 0 && now >= hostLeftResetAt) || campPending.deadline >= 0;
            }

            void TryReplay(UObject* outer)
            {
                if (campPending.deadline >= 0) TryCampAction(outer);
                if (replayRest.active)
                {
                    // Хост отдохнул — его меню костра открыто: гостям выходить только вместе с ним
                    if (TryReplayOne(replayRest, outer, "отдых") && session && session->IsHost() && CampCoop())
                        SendCampAction("Open", nullptr, "", 0);
                }
                if (replayDeath.active) TryReplayOne(replayDeath, outer, "смерть");
                if (hostLeftResetAt >= 0 && now >= hostLeftResetAt)
                {
                    APawn* pawn = LocalPawn();
                    if (!pawn || !InPlayWorld() || (session && session->IsActive()))
                    {
                        hostLeftResetAt = -1;  // вышел в меню или снова в сессии — возвращаться не нужно
                        return;
                    }
                    if (outer != pawn->Controller) return;  // контроллер при сбросе мира не уничтожается
                    hostLeftResetAt = -1;
                    ShowScreenMessage(pawn, "");
                    Log("сессия: хост ушёл — сброс мира (%s)", BeginWorldReset(pawn) ? "начат" : "подсистема не найдена");
                }
            }

            // --- смерть: погибший наблюдает за напарником, пока тот не отдохнёт у костра (тогда оба там) ---

            // Из хука: экран смерти, игрок выбрал «вернуться» (дальше — перезагрузка мира у костра). true — отложено
            bool InterceptDeathSelection(UObject* screen, UFunction* function, void* params)
            {
                std::string cls = screen->Class->GetName();
                bool intercept = !replayingCall && !deathFlowAllowed && session && session->IsActive() &&
                    session->Players().size() >= 2 && cls == "WBP_DeathScreen_C";
                Log("смерть: %s.%s — %s", cls.c_str(), function->GetName().c_str(), intercept ? "перехват"
                    : replayingCall ? "повтор" : deathFlowAllowed ? "погибли все, не мешаю" : "вне сессии / не тот класс");
                if (!intercept) return false;
                MarkOwnDown();
                // Я был последним живым из хоста и напарников (MarkOwnDown → «погибли все»): обычная смерть, не наблюдение.
                // 19.11 хост с одним захватчиком погиб и остался наблюдать без возврата
                if (deathFlowAllowed) return false;
                Capture(spectate, screen, function, params, "экран смерти");
                SetWidgetVisible(screen, false);
                PrepareSpectateCamera(LocalPawn());
                lastViewTargetApplied = -1;
                Log("смерть: перезагрузка отложена — наблюдаю за напарником, пока он не отдохнёт у костра");
                return true;
            }

            // Из хука: на экране смерти кончился эффект. Дальше игра либо сама идёт к CreateLoadingScreen, либо, если есть выбор места
            // возрождения (HasSelection), открывает меню и ждёт игрока, а камера стоит (тест 06.11). Не даём дойти до меню, перезагрузку откладываем
            bool InterceptDeathEffect(UObject* screen)
            {
                if (replayingCall || deathFlowAllowed || spectate.active || !session || !session->IsActive() || session->Players().size() < 2 ||
                    screen->Class->GetName() != "WBP_DeathScreen_C")
                    return false;
                UFunction* loading = screen->Class->GetFunction("WBP_DeathScreen_C", "CreateLoadingScreen");
                if (!loading)
                {
                    Log("смерть: нет CreateLoadingScreen — остаётся обычный экран смерти");
                    return false;
                }
                // Смерть могла прийти мимо OnDeathStarted: напарник считал нас живым и ждал у костра (тест 06.11)
                MarkOwnDown();
                if (deathFlowAllowed) return false;  // последний живой — обычная смерть (см. InterceptDeathSelection)
                Capture(spectate, screen, loading, nullptr, "экран смерти");
                SetWidgetVisible(screen, false);
                PrepareSpectateCamera(LocalPawn());
                lastViewTargetApplied = -1;
                Log("смерть: экран смерти без меню — наблюдаю за напарником, пока он не отдохнёт у костра");
                return true;
            }

            // Из хука: SpartaCharacter.OnDeathStarted
            void OnCharacterDeathStarted(UObject* character)
            {
                if (!session || !session->IsActive() || character != LocalPawn()) return;
                MarkOwnDown();
            }

            void MarkOwnDown()
            {
                if (ownDown) return;
                ownDown = true;
                // Возвращение — по появлению нового персонажа, каким бы путём ни прошла перезагрузка (иначе
                // напарник так и считал бы погибшим: фантом спрятан, удары по нему не проходят — тест 03.11)
                reviving = true;
                reviveFromPawn = LocalPawn();
                reviveSeen = -1;
                Log("смерть: мой персонаж погиб");
                SendDown(true);
                // Помощник / захватчик в чужом мире не ждёт возвращения — смерть отправляет его домой (запись сохранений запрещена:
                // потери смерти не сохранятся, перезагрузка вернёт мир с диска)
                if (!OwnStory())
                {
                    deathFlowAllowed = true;
                    GoHome("я погиб в чужом мире");
                }
            }

            bool OwnDown() const { return ownDown; }

            // Фантом вошёл в сферу спавнера близости. Иначе спавнер срабатывал только у того, кто подошёл сам: у хоста
            // врага нет, а у гостя он есть (или наоборот). Запускаем у обоих — пары находятся по ключу
            void OnSpawnerOverlap(UObject* spawner, AActor* other)
            {
                if (!session || !session->IsActive() || PuppetOwner(other) == net::InvalidId) return;
                if (!spawnersInside.insert({ spawner, spawner->Index }).second) return;
                Log("спавнер %s: вошёл фантом — запускаю", spawner->GetName().c_str());
                TriggerSpawner(spawner);
            }

            // Событие пересечения от фантома не приходит (ни разу за тесты 05.11): проверяем сферу спавнера по расстоянию.
            // Массив выделяет движок, SDK его не освобождает — поэтому не чаще раза в 2 с
            void CheckSpawners()
            {
                if (now - lastSpawnerCheck < 2.0) return;
                lastSpawnerCheck = now;
                APawn* own = LocalPawn();
                UClass* cls = ABP_Spawner_Proximity_C::StaticClass();
                if (!own || !cls) return;
                std::vector<FVector> phantoms;
                for (auto& [id, remote] : remotes)
                    if (ACharacter* phantom = remote.puppet.Actor()) phantoms.push_back(phantom->K2_GetActorLocation());
                if (phantoms.empty()) return;
                auto inRange = [](const FVector& a, const FVector& b, double radius) {
                    return (a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y) + (a.Z - b.Z) * (a.Z - b.Z) <= radius * radius;
                };
                FVector ownPos = own->K2_GetActorLocation();
                TArray<AActor*> actors;
                UGameplayStatics::GetAllActorsOfClass(own, cls, &actors);
                double nearest = -1;
                // Гость: у хоста враг есть, а у нас нет — запустить спавнер у его точки, иначе бьёт невидимка (тест 05.11:
                // 4 ключа из 24 без своего врага)
                constexpr double KeySpawnerDistance = 1500.0, KeyNearPlayer = 15000.0;
                std::vector<std::array<double, 3>> freeKeys;
                if (!session->IsHost()) freeKeys = enemies.ClientFreeKeys();
                std::erase_if(freeKeys, [&](const std::array<double, 3>& key) {
                    return !inRange(FVector{ key[0], key[1], key[2] }, ownPos, KeyNearPlayer);
                });
                for (int i = 0; i < actors.Num(); i++)
                {
                    auto* spawner = static_cast<ABP_Spawner_Proximity_C*>(actors[i]);
                    if (!spawner || !spawner->PlayerTrigger) continue;
                    double radius = spawner->PlayerTrigger->GetScaledSphereRadius();
                    FVector pos = spawner->K2_GetActorLocation();
                    bool phantomNear = false;
                    for (const FVector& p : phantoms)
                    {
                        phantomNear = phantomNear || inRange(pos, p, radius);
                        double d = sqrt((pos.X - p.X) * (pos.X - p.X) + (pos.Y - p.Y) * (pos.Y - p.Y)) / 100.0;
                        if (nearest < 0 || d < nearest) nearest = d;
                    }
                    bool ownNear = inRange(pos, ownPos, radius);
                    std::pair<UObject*, int32_t> key{ spawner, spawner->Index };
                    if (!ownNear)
                        for (const auto& freeKey : freeKeys)
                            if (inRange(pos, FVector{ freeKey[0], freeKey[1], freeKey[2] }, KeySpawnerDistance))
                                phantomNear = true;
                    if (!phantomNear && !ownNear) continue;
                    // Один раз до отдыха: повторные запуски плодили у гостя лишних врагов без ключа хоста (тест 05.11)
                    if (!spawnersInside.insert(key).second || !phantomNear || ownNear) continue;  // своего запускает сама игра
                    Log("спавнер %s: фантом в сфере (%.0f м) — запускаю", spawner->GetName().c_str(), radius / 100.0);
                    TriggerSpawner(spawner);
                }
                if (now - lastSpawnerReport >= 10.0)
                {
                    lastSpawnerReport = now;
                    Log("спавнеры: загружено %d, ближайший к фантому %.1f м, ключей без врага рядом %zu", actors.Num(), nearest, freeKeys.size());
                }
            }

            // Камера наблюдения. Камеру игры строят её состояния (CameraState_*) вокруг точки GetCameraPivot — своего
            // персонажа; SetViewTarget на неё не влиял (тест 03.11). Хук подменяет ответ положением фантома напарника.
            // Без вызовов UFunction (мы внутри ProcessEvent): положение корневого компонента — у капсулы без родителя
            // относительное = мировое
            bool SpectatePivot(FVector& out) const
            {
                if (!spectate.active) return false;
                ACharacter* target = SpectateTarget();
                if (!target || !target->RootComponent) return false;
                out = target->RootComponent->RelativeLocation;
                return true;
            }

            // Гость: копии врагов под управлением хоста не реагируют на смерть гостя
            // (SpartaAIController.OnPlayerDeath → HandleDeaggro → OnDeaggro: прятались обратно, напр. скелет в болото)
            bool IsHostControlledEnemy(UObject* object)
            {
                if (!session || !session->IsActive() || !object->IsA(AActor::StaticClass())) return false;
                AActor* actor = static_cast<AActor*>(object);
                if (actor->IsA(AController::StaticClass())) actor = static_cast<AController*>(actor)->Pawn;
                if (!actor) return false;
                if (!session->IsHost()) return enemies.ClientIdOf(actor) != 0;
                // Хост погиб, напарник жив: родная реакция врагов на смерть игрока выводила их из боя, хотя цель ещё есть (тест 06.11)
                if (!ownDown || enemies.HostIdOf(actor) == 0) return false;
                for (auto& [id, remote] : remotes)
                    if (remote.puppet.Actor() && !remote.down) return true;
                return false;
            }

        private:
            void Capture(PendingRest& call, UObject* object, UFunction* function, void* params, const std::string& name)
            {
                call.area = static_cast<AActor*>(object);
                call.index = object->Index;
                call.function = function;
                auto* bytes = static_cast<const uint8_t*>(params);
                call.params.assign(bytes, bytes ? bytes + function->Size : bytes);  // Size функции — её параметры
                call.name = name;
                call.active = true;
            }

            bool TryReplayOne(PendingRest& call, UObject* outer, const char* what)
            {
                if (!IsAlive(call.area, call.index))
                {
                    Log("%s: %s пропал до повтора", what, call.name.c_str());
                    call = {};
                    return false;
                }
                APawn* pawn = LocalPawn();
                if (outer != call.area && outer != pawn && !(pawn && outer == pawn->Controller)) return false;
                PendingRest replay = std::move(call);
                call = {};
                Log("%s: повтор события изнутри %s через %.2f с", what, outer->Class->GetName().c_str(), now - replayRestSince);
                replayingCall = true;
                ProcessEventOrig(replay.area, replay.function, replay.params.empty() ? nullptr : replay.params.data());
                replayingCall = false;
                return true;
            }

            // Повторить отложенный выбор на экране смерти — перезагрузка у своего костра; после неё — телепорт к хосту
            void ScheduleDeathReplay()
            {
                if (spectate.active)
                {
                    replayDeath = std::move(spectate);
                    spectate = {};
                    replayRestSince = now;
                }
            }

            // Свой «погиб / снова жив» — хосту; хост рассылает всем (фантом погибшего прячется)
            void SendDown(bool down)
            {
                if (session->IsHost())
                {
                    SetDown(session->LocalId(), down);
                    return;
                }
                net::ByteWriter w;
                w.U8(session->LocalId());
                w.U8(down ? 1 : 0);
                session->Send(net::HostId, static_cast<uint8_t>(GameMsg::DownState), w, true);
            }

            void SetRemoteDown(uint8_t id, bool down)
            {
                Remote& remote = remotes[id];
                if (down && !remote.down) remote.downSince = now;
                remote.down = down;
            }

            // Хост: учесть и разослать. Погибли все — обычная смерть у всех (DeathRelease)
            void SetDown(uint8_t id, bool down)
            {
                if (down)
                    downPlayers.insert(id);
                else
                    downPlayers.erase(id);
                net::ByteWriter w;
                w.U8(id);
                w.U8(down ? 1 : 0);
                session->Broadcast(static_cast<uint8_t>(GameMsg::DownState), w, true);
                if (id != session->LocalId()) SetRemoteDown(id, down);
                // Считаются только хост и напарники: помощник и захватчик хоста не «держат» — он не ждёт их отдыха, а они уходят домой
                bool all = !downPlayers.empty();
                for (auto& [playerId, name] : session->Players())
                    if (StoryRole(RoleOf(playerId)) && !downPlayers.count(playerId)) all = false;
                if (all)
                {
                    Log("смерть: погибли все — обычная смерть у всех");
                    downPlayers.clear();
                    session->Broadcast(static_cast<uint8_t>(GameMsg::DeathRelease), net::ByteWriter(), true);
                    ReleaseDeath();
                    return;
                }
                CheckRestGo();  // погибший больше не держит отдых живых
            }

            // Погибли все: отложенный выбор — повторить, ещё не выбравшим — не мешать
            void ReleaseDeath()
            {
                deathFlowAllowed = true;
                ScheduleDeathReplay();
            }

            // Наблюдение (камера на фантоме живого), подсказка, фантомы погибших спрятаны, возвращение после перезагрузки
            void TickSpectate()
            {
                APawn* pawn = LocalPawn();
                if (spectate.active && now - lastViewTargetApplied >= 1.0)
                {
                    lastViewTargetApplied = now;
                    ACharacter* target = SpectateTarget();
                    if (target != spectateTarget) Log("смерть: камера → %s", target ? target->GetName().c_str() : "нет живого фантома");
                    spectateTarget = target;
                }
                if (spectate.active)
                {
                    TickSpectateSwitch();
                    TickSpectateLook(pawn);
                }
                // Добивание на фантоме включает у нашей камеры CameraState_Animation, и она застревала (тест 05.11).
                // Своя анимация не страдает: живому убираем, только пока у него нет своего монтажа
                if ((spectate.active || (!lastMontage && lastRemoteMontage >= 0 && now - lastRemoteMontage < RemoteCameraWindow)) &&
                    now - lastCameraCleanup >= 0.1)
                {
                    lastCameraCleanup = now;
                    RemoveAnimationCameraState(pawn);
                }
                // Монтаж на фантоме (Kneel — Attack_Far, выбивание — ShellTransform) включает своё состояние у нашей камеры, и оно застревало
                // (тест 06.11). Только пока идёт такой монтаж: те же состояния камера включает и своим действиям. Каждый тик: иначе камера заметно сдвинется
                std::vector<std::pair<UClass*, int32_t>> activeRemoteStates;
                for (const RemoteCameraState& state : remoteCameraStates)
                    if (now < state.until) activeRemoteStates.emplace_back(state.cls, state.index);
                // Запасной путь (метки фантома теперь «только для персонажа игрока»): пока свой персонаж сам в монтаже или в падении,
                // ничего не снимаем — срывали его собственное состояние камеры (прыжок с обрыва: камера оставалась наверху, 15.11)
                if (!spectate.active && pawn)
                {
                    UCharacterMovementComponent* movement = Movement(pawn);
                    if (ActiveMontageOf(pawn) || (movement && movement->MovementMode == EMovementMode::MOVE_Falling))
                        activeRemoteStates.clear();
                }
                if (!activeRemoteStates.empty())
                {
                    for (const std::string& name : RemoveRemoteCameraStates(pawn, activeRemoteStates, !spectate.active))
                    {
                        static int logs = 0;
                        if (logs++ < 30) Log("камера: убрано состояние от монтажа фантома: %s", name.c_str());
                    }
                }
                if (reviving && pawn && pawn != reviveFromPawn)
                {
                    if (reviveSeen < 0) reviveSeen = now;
                    if (now - reviveSeen >= ReviveSettle)
                    {
                        reviving = false;
                        ownDown = false;
                        deathFlowAllowed = false;
                        Log("смерть: снова в мире");
                        SendDown(false);
                        if (session->IsHost())
                            session->Broadcast(static_cast<uint8_t>(GameMsg::PullToHost), net::ByteWriter(), true);
                        else if (bothDown)
                        {
                            teleportRequested = true;  // погибали оба: я у своего костра, хост у своего — к нему (когда он вернётся)
                            bothDown = false;
                        }
                        else
                            Log("смерть: вернулся через отдых напарника — переноса нет");
                    }
                }
            }

            // Поворот камеры в наблюдении: у мёртвого персонажа ввод поворота игра не обрабатывает. Раз в кадр: мышь
            // сдвинута, а поворот контроллера нет — поворачиваем сами
            void TickSpectateLook(APawn* pawn)
            {
                constexpr float Sensitivity = 0.35f, MaxPitch = 70.0f;
                if (!pawn || !pawn->Controller || !pawn->Controller->IsA(APlayerController::StaticClass())) return;
                auto* controller = static_cast<APlayerController*>(pawn->Controller);
                int64_t frame = UKismetSystemLibrary::GetFrameCount();
                if (frame == spectateLookFrame) return;
                spectateLookFrame = frame;
                float dx = 0, dy = 0;
                controller->GetInputMouseDelta(&dx, &dy);
                // Геймпад: правый стик (хост 15.11 играл с геймпада — камера наблюдения не поворачивалась и застряла, глядя вниз).
                // Мышь даёт сдвиг за кадр, стик — наклон: переводим в те же единицы, ~180°/с при полном наклоне
                constexpr float StickDegreesPerSecond = 180.0f, StickDeadZone = 0.15f;
                float sx = 0, sy = 0;
                RightStick(controller, sx, sy);
                if (fabsf(sx) > StickDeadZone || fabsf(sy) > StickDeadZone)
                {
                    float dt = WorldDeltaSeconds(controller);
                    if (dt <= 0.0f || dt > 0.1f) dt = 0.016f;
                    if (fabsf(sx) > StickDeadZone) dx += sx * StickDegreesPerSecond * dt / Sensitivity;
                    if (fabsf(sy) > StickDeadZone) dy += sy * StickDegreesPerSecond * dt / Sensitivity;
                }
                FRotator rotation = controller->ControlRotation;
                bool moved = fabs(rotation.Yaw - spectateLastYaw) > 0.001 || fabs(rotation.Pitch - spectateLastPitch) > 0.001;
                if ((dx != 0 || dy != 0) && !moved)
                {
                    rotation.Yaw += dx * Sensitivity;
                    double pitch = rotation.Pitch > 180.0 ? rotation.Pitch - 360.0 : rotation.Pitch;
                    pitch += dy * Sensitivity;
                    rotation.Pitch = pitch < -MaxPitch ? -MaxPitch : pitch > MaxPitch ? MaxPitch : pitch;
                    controller->SetControlRotation(rotation);
                }
                spectateLastYaw = rotation.Yaw;
                spectateLastPitch = rotation.Pitch;
            }

            // За кем можно наблюдать: живые союзники с фантомом в нашем мире, по порядку id
            std::vector<uint8_t> SpectateCandidates() const
            {
                std::vector<uint8_t> ids;
                for (auto& [id, remote] : remotes)
                    if (!remote.down && const_cast<Puppet&>(remote.puppet).Actor()) ids.push_back(id);
                return ids;
            }

            // Выбранный союзник (переключение ЛКМ/ПКМ, просьба пользователя 15.11), а если он погиб или ушёл — первый живой
            ACharacter* SpectateTarget() const
            {
                if (auto it = remotes.find(spectateId); it != remotes.end() && !it->second.down)
                    if (ACharacter* actor = const_cast<Puppet&>(it->second.puppet).Actor()) return actor;
                for (auto& [id, remote] : remotes)
                    if (!remote.down)
                        if (ACharacter* actor = const_cast<Puppet&>(remote.puppet).Actor()) return actor;
                return nullptr;
            }

            uint8_t SpectateTargetId() const
            {
                ACharacter* target = SpectateTarget();
                for (auto& [id, remote] : remotes)
                    if (target && const_cast<Puppet&>(remote.puppet).Actor() == target) return id;
                return net::InvalidId;
            }

            // В наблюдении: ЛКМ — следующий союзник, ПКМ — предыдущий (окну в фокусе; персонаж погиб, кнопки ему не нужны)
            void TickSpectateSwitch()
            {
                DWORD pid = 0;
                GetWindowThreadProcessId(GetForegroundWindow(), &pid);
                bool focused = pid == GetCurrentProcessId();
                // Мышь — напрямую, геймпад — через ввод игры (LB — предыдущий, RB — следующий)
                APawn* own = LocalPawn();
                auto* controller = own && own->Controller && own->Controller->IsA(APlayerController::StaticClass())
                    ? static_cast<APlayerController*>(own->Controller) : nullptr;
                bool left = (focused && (GetAsyncKeyState(VK_LBUTTON) & 0x8000)) || InputKeyDown(controller, "Gamepad_RightShoulder");
                bool right = (focused && (GetAsyncKeyState(VK_RBUTTON) & 0x8000)) || InputKeyDown(controller, "Gamepad_LeftShoulder");
                bool next = left && !spectateLeftDown, previous = right && !spectateRightDown;
                spectateLeftDown = left;
                spectateRightDown = right;
                if (!next && !previous) return;
                std::vector<uint8_t> ids = SpectateCandidates();
                if (ids.size() < 2) return;
                auto at = std::find(ids.begin(), ids.end(), SpectateTargetId());
                size_t index = at == ids.end() ? 0 : static_cast<size_t>(at - ids.begin());
                index = next ? (index + 1) % ids.size() : (index + ids.size() - 1) % ids.size();
                spectateId = ids[index];
                lastViewTargetApplied = -1;  // камера — сразу
                Log("смерть: наблюдаю за «%s» (id %d)", remotes[spectateId].name.c_str(), spectateId);
            }

            // Подсказка наблюдения: две короткие строки — одна длинная обрезалась (пользователь, 2K, 15.11)
            std::string SpectateHint()
            {
                uint8_t id = SpectateTargetId();
                std::string line = id != net::InvalidId ? "Spectating " + remotes[id].name : "Spectating";
                if (SpectateCandidates().size() >= 2) line += Cfg.Get("SpectateSwitchText", SpectateSwitchText);
                return line + "\n" + Cfg.Get("SpectateText", SpectateText);
            }

            // Подсказка на экране: наблюдение или ожидание отдыха
            void TickHint()
            {
                TickAllyPanel(now);
                FadeAllyPanel(now - lastPanelFade);
                lastPanelFade = now;
                TickLeashSummary(now);
                std::string hint = spectate.active ? SpectateHint()
                    : localRest.active ? Cfg.Get("RestWaitText", RestWaitText) + (restCount.empty() ? "" : " " + restCount)
                    : now < campHintUntil ? campHint : "";
                if (hint == shownHint) return;
                shownHint = hint;
                ShowScreenMessage(LocalPawn(), hint);
            }

            // Отошёл от костра (или костёр выгружен) — ожидание отменяется
            void TickRest()
            {
                if (!localRest.active) return;
                APawn* pawn = LocalPawn();
                bool gone = !IsAlive(localRest.area, localRest.index);
                if (!gone && pawn)
                {
                    FVector a = pawn->K2_GetActorLocation(), b = localRest.area->K2_GetActorLocation();
                    double dx = a.X - b.X, dy = a.Y - b.Y, dz = a.Z - b.Z;
                    gone = dx * dx + dy * dy + dz * dz > RestCancelDistance * RestCancelDistance;
                }
                if (!gone) return;
                Log("отдых: отошёл от %s — ожидание отменено", localRest.name.c_str());
                localRest = {};
                SetRestReady(session->LocalId(), "");
            }

            // to = InvalidId — всем (кроме except), иначе одному
            void SendAppearance(const AppearanceInfo& info, uint8_t to, uint8_t except = net::InvalidId)
            {
                net::ByteWriter w;
                info.Write(w);
                uint8_t type = static_cast<uint8_t>(GameMsg::Appearance);
                if (to == net::InvalidId)
                    session->Broadcast(type, w, true, except);
                else
                    session->Send(to, type, w, true);
            }

            // Действия своего персонажа (атаки, перекаты, лечение...) — это монтажи анимации. Каждый тик сверяем текущий
            // монтаж: новый или начатый заново (позиция откатилась) — рассылаем начало, пропал — конец
            void CheckOwnMontage()
            {
                USkeletalMeshComponent* mesh = OwnMesh();
                UAnimInstance* anim = mesh ? mesh->GetAnimInstance() : nullptr;
                UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
                // Монтаж мог быть запущен на связанном слое анимации, а не на основном экземпляре
                if (mesh && !montage)
                    for (int i = 0; i < mesh->LinkedInstances.Num() && !montage; i++)
                        if (UAnimInstance* linked = mesh->LinkedInstances[i])
                            if (UAnimMontage* found = linked->GetCurrentActiveMontage())
                            {
                                anim = linked;
                                montage = found;
                            }
                // Два монтажа сразу (петля блока и реакция на удар в другом слоте): «текущий» у движка скачет между ними
                // каждый кадр — 30 надёжных рассылок за 0.35 с, фантом у других дёргался (лог гостя 11.11 00:03:17). Пока
                // объявленный монтаж ещё играет, возврат к предыдущему не рассылаем
                if (montage && lastMontage && montage != lastMontage && montage == previousMontage && now - lastMontageChange < 2.0 &&
                    anim->Montage_IsPlaying(lastMontage))
                    return;
                float position = montage ? anim->Montage_GetPosition(montage) : 0.0f;
                bool restarted = montage && montage == lastMontage && position + 0.05f < lastMontagePosition;
                if (montage != lastMontage)
                {
                    previousMontage = lastMontage;
                    lastMontageChange = now;
                }
                if (montage != lastMontage || restarted)
                {
                    static int montageLogs = 0;
                    if (montage && montageLogs++ < 200)
                        Log("монтаж свой: %s, %s", montage->GetName().c_str(), anim == mesh->GetAnimInstance() ? "основной" : "на слое");
                    if (montage && montage->GetName().find("_Dash_") != std::string::npos) lastOwnDash = now;
                    MontageEvent event;
                    event.playerId = session->LocalId();
                    event.time = static_cast<uint32_t>(now * 1000.0);
                    event.play = montage != nullptr;
                    if (montage)
                    {
                        event.path = PathName(montage);
                        event.position = position;
                        event.rate = anim->Montage_GetPlayRate(montage);
                    }
                    net::ByteWriter w;
                    event.Write(w);
                    session->Broadcast(static_cast<uint8_t>(GameMsg::Montage), w, true);
                }
                lastMontage = montage;
                lastMontagePosition = position;
            }

            void WriteCue(CueKind kind, const std::string& tag, uint8_t playerId, uint8_t except = net::InvalidId)
            {
                net::ByteWriter w;
                w.U8(playerId);
                w.U8(static_cast<uint8_t>(kind));
                w.Str(tag);
                session->Broadcast(static_cast<uint8_t>(GameMsg::GameplayCue), w, true, except);
            }

            static std::string BurstTag(UObject* notify)
            {
                if (notify->IsA(UGameplayCueNotify_Static::StaticClass()))
                    return static_cast<UGameplayCueNotify_Static*>(notify)->GameplayCueTag.TagName.ToString();
                if (notify->IsA(AGameplayCueNotify_BurstLatent::StaticClass()))
                    return static_cast<AGameplayCueNotify_BurstLatent*>(notify)->GameplayCueTag.TagName.ToString();
                return "";  // зацикленные эффекты передаются опросом (CheckOwnCues)
            }

            // Какие состояния камеры включит монтаж фантома — их потом убираем со своей камеры
            void NoteRemoteCameraStates(const std::string& path)
            {
                UObject* montage = LoadAsset(path);
                if (int changed = MarkCameraNotifiesPlayerOnly(montage))
                {
                    static int logs = 0;
                    if (logs++ < 40) Log("камера: метки камеры монтажа фантома — только для своего персонажа (%d): %s", changed, path.c_str());
                }
                double until = now + MontageLength(montage) + 1.0;  // + запас: фантом проигрывает монтаж с задержкой интерполяции
                for (UClass* state : MontageCameraStates(montage))
                {
                    auto known = std::find_if(remoteCameraStates.begin(), remoteCameraStates.end(), [&](const RemoteCameraState& s) { return s.cls == state; });
                    if (known != remoteCameraStates.end())
                    {
                        known->until = until;
                        continue;
                    }
                    remoteCameraStates.push_back({ state, state->Index, until });
                    Log("камера: монтаж фантома включает у нас %s (%s)", state->GetName().c_str(), path.c_str());
                }
            }

            // Эффекты, меняющие игру самого получателя, а не вид персонажа: замедление времени, тряска камеры. Замедление от
            // парирования хоста замедляло и гостя, а его анимации потом ломались до перезагрузки (тест 05.11)
            static bool IsLocalOnlyCue(const std::string& tag)
            {
                // Shell.Severed — глобальное замедление времени (GC_ShellEffect_Severed), Shell.Transform — тряска камеры игрока
                for (const char* part : { "SlowMotion", "Camera", "HitStop", "TimeDilation", ".UI.", "Stinger", "Shell.Severed", "Shell.Transform" })
                    if (tag.find(part) != std::string::npos) return true;
                return false;
            }

        public:
            // Из хука ProcessEvent: только запомнить, отправка — в тике
            void OnCueBurst(UObject* notify, AActor* target)
            {
                if (!session || !session->IsActive() || !target) return;
                std::string tag = BurstTag(notify);
                if (tag.empty()) return;
                if (PuppetOwner(target) != net::InvalidId)
                {
                    static int logs = 0;
                    if (logs++ < 40) Log("эффект сработал на фантоме: %s", tag.c_str());
                }
                pendingBursts.emplace_back(target, std::move(tag));
            }

            // Длительные эффекты от GameplayEffect (отравление: GE_PoisonStack → GC_State_Poison) не попадают в
            // ActiveGameplayCues — их видно только по K2_HandleGameplayCue. Из хука: запомнить, отправка — в тике
            void OnCueEvent(UObject* notify, void* params)
            {
                if (!session || !session->IsActive() || !notify->IsA(AGameplayCueNotify_Actor::StaticClass())) return;
                auto* target = *static_cast<AActor**>(params);
                auto type = *(static_cast<uint8_t*>(params) + 8);  // EGameplayCueEvent: 0 начало, 1 идёт, 2 разово, 3 конец
                if (!target || (type != 0 && type != 3)) return;
                // Разведка 11.11 (пользователь: отравление у другого игрока видно не полностью): дошло ли состояние до фантома —
                // у отправителя в логе «эффект свой (начало состояния)», здесь должна быть парная строка
                if (PuppetOwner(target) != net::InvalidId)
                {
                    static int logs = 0;
                    if (logs++ < 40)
                        Log("состояние на фантоме (%s): %s, актор эффекта %s", type == 0 ? "начало" : "конец",
                            static_cast<AGameplayCueNotify_Actor*>(notify)->GameplayCueTag.TagName.ToString().c_str(), notify->Class->GetName().c_str());
                    if (target->IsA(ACharacter::StaticClass())) pendingPhantomStates.push_back({ notify, notify->Index, target, target->Index, type == 0 });
                }
                pendingStateCues.emplace_back(target, static_cast<AGameplayCueNotify_Actor*>(notify)->GameplayCueTag.TagName.ToString(), type == 0);
            }

            // Из хука, до вызова: AN_CameraShake в монтаже фантома трясёт нашу камеру
            bool BlockPhantomShake(UObject* notify, USkeletalMeshComponent* mesh)
            {
                if (!session || !session->IsActive() || !mesh || PuppetOwner(mesh->GetOwner()) == net::InvalidId) return false;
                return notify->Class->GetName() == "AN_CameraShake_C";
            }

            // Из хука, до вызова: монтаж на фантоме (добивание) запускает эффекты и у нас. Замедление и камеру — не пускать
            bool BlockPhantomCue(UObject* notify, AActor* target)
            {
                if (!session || !session->IsActive() || PuppetOwner(target) == net::InvalidId) return false;
                std::string tag = BurstTag(notify);
                if (!IsLocalOnlyCue(tag)) return false;
                static int logs = 0;
                if (logs++ < 30) Log("эффект фантома не пропущен: %s", tag.c_str());
                return true;
            }

        private:
            // Эффекты своего персонажа → фантомы у других. Смерть не передаём: её фантом доигрывает сам
            void CheckOwnCues()
            {
                APawn* pawn = LocalPawn();
                auto logCue = [&](const char* what, const std::string& tag) {
                    static int logs = 0;
                    if (logs++ < 100) Log("эффект свой (%s): %s", what, tag.c_str());
                };
                // Эффект состояния на фантоме игра применяет не до конца — доделываем (вне хука: здесь вызовы функций игры)
                for (const PhantomState& state : pendingPhantomStates)
                {
                    if (stateCueBroken || !IsAlive(state.cue, state.cueIndex) || !IsAlive(state.target, state.targetIndex)) continue;
                    std::string done;
                    if (!TryCompleteState(state.cue, static_cast<ACharacter*>(state.target), state.begin, &done))
                    {
                        stateCueBroken = true;  // до перезапуска игры: эффект на фантоме останется неполным, зато мод работает
                        Log("состояние на фантоме: ИСКЛЮЧЕНИЕ при доделке %s (%s) — доделку выключаю; шаг: %s; %s",
                            state.begin ? "начала" : "конца", state.cue->Class->GetName().c_str(), StateCueStage, ExceptionPlace().c_str());
                        continue;
                    }
                    static int logs = 0;
                    if (logs++ < 40) Log("состояние на фантоме, доделано (%s): %s", state.begin ? "начало" : "конец", done.c_str());
                }
                pendingPhantomStates.clear();
                for (auto& [target, tag] : pendingBursts)
                {
                    if (target != pawn || tag.empty() || tag == "None" || tag.find("Death") != std::string::npos || IsLocalOnlyCue(tag)) continue;
                    logCue("всплеск", tag);
                    WriteCue(CueKind::Execute, tag, session->LocalId());
                }
                pendingBursts.clear();
                for (auto& [target, tag, active] : pendingStateCues)
                {
                    if (target != pawn || tag.empty() || tag == "None" || tag.find("Death") != std::string::npos || IsLocalOnlyCue(tag)) continue;
                    if (active ? !sentStateCues.insert(tag).second : sentStateCues.erase(tag) == 0) continue;
                    logCue(active ? "начало состояния" : "конец состояния", tag);
                    WriteCue(active ? CueKind::Add : CueKind::Remove, tag, session->LocalId());
                }
                pendingStateCues.clear();
                if (now - lastCueCheck < 0.25) return;
                lastCueCheck = now;
                std::set<std::string> current;
                for (std::string& tag : ActiveCueTags(pawn))
                    if (tag.find("Death") == std::string::npos && !IsLocalOnlyCue(tag)) current.insert(std::move(tag));
                for (const std::string& tag : current)
                    if (!sentCues.count(tag))
                    {
                        logCue("начало", tag);
                        WriteCue(CueKind::Add, tag, session->LocalId());
                    }
                for (const std::string& tag : sentCues)
                    if (!current.count(tag))
                    {
                        logCue("конец", tag);
                        WriteCue(CueKind::Remove, tag, session->LocalId());
                    }
                sentCues = std::move(current);
            }

            // Фантом есть, только пока оба игрока в одном мире и у нас есть свой персонаж (образец для меша)
            void UpdatePuppets()
            {
                APawn* pawn = LocalPawn();
                uint32_t world = WorldHash();
                for (auto& [id, remote] : remotes)
                {
                    // Погибший наблюдает — его фантома нет совсем (спрятанного враги хоста всё равно «добивали»), но сперва
                    // фантом доигрывает смерть: персонаж растворяется примерно за столько же
                    bool gone = remote.down && now - remote.downSince >= PhantomDeathLinger;
                    if (pawn && remote.received >= 0 && remote.state.worldHash == world && !waitingGround && !gone)
                        remote.puppet.Update(pawn, now);
                    else
                        remote.puppet.Destroy();
                    TraceStop(remote.puppet.Actor(), "фантом", remote.stopTrace, now);
                }
                if (pawn && pawn->IsA(ACharacter::StaticClass())) TraceStop(static_cast<ACharacter*>(pawn), "свой", ownStopTrace, now);
            }

            bool CreateSession()
            {
                Cfg.Load(ConfigPath);  // перечитываем: config.txt можно править, не перезапуская игру
                session.reset();       // деструктор сессии прощается с собеседниками
                transport.reset();
                remotes.clear();
                enemies.Reset();
                effects.Reset();
                enemies.ResetHitCounters();
                dodgeVeto = Cfg.GetInt("DodgeVeto", 1) != 0;
                enemies.SetCoopTuning(Cfg.GetInt("CoopEnemyHealth", 150), Cfg.GetInt("CoopTickets", 1));
                std::string kind = Cfg.Get("Transport", "udp");
                // Вход по кнопке Steam — всегда через Steam, что бы ни стояло в config.txt
                steamTransport = _stricmp(kind.c_str(), "steam") == 0 || forceSteam;
                forceSteam = false;
                if (steamTransport)
                    transport = std::make_unique<net::SteamTransport>();
                else
                    transport = std::make_unique<net::UdpTransport>(static_cast<uint16_t>(Cfg.GetInt("UdpPort", 27777)));

                // Имитация плохой сети (тесты): параметр запуска важнее config.txt
                auto simOption = [](const wchar_t* option, const char* key) {
                    const wchar_t* found = wcsstr(GetCommandLineW(), option);
                    int value = found ? _wtoi(found + wcslen(option)) : Cfg.GetInt(key, 0);
                    return (std::max)(value, 0);
                };
                net::SimSettings sim;
                sim.pingMs = simOption(L"-ms2simping=", "SimPing");
                sim.jitterMs = simOption(L"-ms2simjitter=", "SimJitter");
                sim.lossPercent = simOption(L"-ms2simloss=", "SimLoss");
                if (sim.Active())
                {
                    Log("имитация сети: пинг %d мс, разброс %d мс, потери %d%%", sim.pingMs, sim.jitterMs, sim.lossPercent);
                    transport = std::make_unique<net::SimTransport>(std::move(transport), sim, GetTickCount() ^ GetCurrentProcessId());
                }
                session = std::make_unique<net::Session>(*transport, *this);
                return true;
            }

            std::string LocalName()
            {
                std::string name = Cfg.Get("PlayerName");
                // Транспорта нет вне сессии (знак кладут без неё: 20.11 вылет мода на пустом указателе)
                if (name.empty()) name = transport ? transport->LocalName() : net::SteamTransport::PersonaName();
                return name.empty() ? "Игрок" : name;
            }

            void SendLocalState()
            {
                APawn* pawn = LocalPawn();
                if (!pawn) return;
                FVector location = pawn->K2_GetActorLocation();
                FRotator rotation = pawn->K2_GetActorRotation();
                FVector velocity = pawn->GetVelocity();

                PlayerState state;
                state.playerId = session->LocalId();
                state.time = static_cast<uint32_t>(now * 1000.0);
                state.worldHash = WorldHash();
                state.pos[0] = static_cast<float>(location.X);
                state.pos[1] = static_cast<float>(location.Y);
                state.pos[2] = static_cast<float>(location.Z);
                state.yaw = static_cast<float>(rotation.Yaw);
                state.vel[0] = static_cast<float>(velocity.X);
                state.vel[1] = static_cast<float>(velocity.Y);
                state.vel[2] = static_cast<float>(velocity.Z);
                if (pawn->IsA(ACharacter::StaticClass()))
                    if (UCharacterMovementComponent* movement = static_cast<ACharacter*>(pawn)->CharacterMovement)
                    {
                        FVector accel = movement->GetCurrentAcceleration();
                        state.accel[0] = static_cast<float>(accel.X);
                        state.accel[1] = static_cast<float>(accel.Y);
                        state.accel[2] = static_cast<float>(accel.Z);
                        state.maxSpeed = movement->GetMaxSpeed();
                        state.gaitFlags = LocomotionFlags(static_cast<ACharacter*>(pawn));
                        state.liftId = lifts.BaseOf(static_cast<ACharacter*>(pawn), state.liftRel);
                    }
                if (pawn->IsA(ASpartaCharacter::StaticClass()))
                    if (USpartaHealthComponent* health = static_cast<ASpartaCharacter*>(pawn)->HealthComponent)
                    {
                        state.health = Health(health);
                        state.maxHealth = MaxHealth(health);
                        // В оболочке удары снимают её запас (HealthSet.ShellHealth), а Health стоит полным — полоска союзника у других
                        // всегда была полной (17.11, через Steam). В оболочке шлём её запас, в истинном обличии — здоровье
                        USpartaHealthSet* set = health->HealthSet;
                        if (set && set->MaxShellHealth.CurrentValue > 0.0f && GameplayTagCount(pawn, "Character.State.Shell") > 0)
                        {
                            state.health = set->ShellHealth.CurrentValue;
                            state.maxHealth = set->MaxShellHealth.CurrentValue;
                        }
                    }
                net::ByteWriter w;
                state.Write(w);
                session->Broadcast(static_cast<uint8_t>(GameMsg::PlayerState), w, false);
            }

            // Как в Souls: ушёл из мира в главное меню — вышел из сессии (хост — сессия кончается для всех).
            // В меню сессию создавать и подключаться можно: правило срабатывает, только если перед этим был мир
            // Враги: хост рассылает своих, гость ведёт своих по данным хоста
            void TickEnemies()
            {
                APawn* pawn = LocalPawn();
                if (!waitingGround) allies.Tick(now, pawn, session->LocalId());  // свои союзники (Гриша) и копии чужих
                if (!waitingGround) lifts.Tick(now, pawn);
                if (!session->IsHost())
                {
                    enemies.ClientTick(now, pawn);
                    return;
                }
                // Где игроки этого мира: свой персонаж и гости в нём — враги рядом с ними рассылаются
                std::vector<std::array<double, 3>> players;
                if (pawn)
                {
                    FVector p = pawn->K2_GetActorLocation();
                    players.push_back({ p.X, p.Y, p.Z });
                }
                uint32_t world = WorldHash();
                for (auto& [id, remote] : remotes)
                    if (remote.received >= 0 && remote.state.worldHash == world)
                        players.push_back({ remote.state.pos[0], remote.state.pos[1], remote.state.pos[2] });
                std::vector<AActor*> targets;
                if (pawn && !ownDown) targets.push_back(pawn);
                // Захватчика враги хоста не трогают (он для них свой) — ни в целях, ни в «ближайшем игроке»
                for (auto& [id, remote] : remotes)
                    if (!remote.down && RoleOf(id) != Role::Invader)
                        if (ACharacter* phantom = remote.puppet.Actor()) targets.push_back(phantom);
                enemies.HostTick(now, pawn, players, targets);
            }

            bool HandleEnemyMessage(uint8_t type, net::ByteReader& payload)
            {
                switch (static_cast<GameMsg>(type))
                {
                case GameMsg::EnemyInfo:
                {
                    EnemyInfoMsg info;
                    if (info.Read(payload)) enemies.OnInfo(info);
                    return true;
                }
                case GameMsg::EnemyState:
                {
                    EnemyStateMsg state;
                    if (state.Read(payload)) enemies.OnState(state, now);
                    return true;
                }
                case GameMsg::EnemyMontage:
                {
                    uint16_t id = payload.U16();
                    MontageEvent event;
                    if (event.Read(payload)) enemies.OnMontage(id, event);
                    return true;
                }
                case GameMsg::EnemyWeapons:
                {
                    uint16_t id = payload.U16();
                    uint32_t mask = payload.U32();
                    if (payload.Ok()) enemies.OnWeapons(id, mask);
                    return true;
                }
                case GameMsg::EnemyIdle:
                {
                    uint16_t id = payload.U16();
                    std::string path = UnpackPath(payload.Str());
                    if (payload.Ok()) enemies.OnIdle(id, path);
                    return true;
                }
                case GameMsg::EnemyAudit:
                    enemies.OnAudit(payload);
                    return true;
                case GameMsg::EnemyGone:
                    enemies.OnGone(payload.U16());
                    return true;
                case GameMsg::EnemyDead:
                {
                    EnemyInfoMsg key;
                    if (key.Read(payload)) enemies.OnDead(key);
                    return true;
                }
                case GameMsg::EnemyReset:
                    Log("враги: хост сменил мир — ключи врагов сброшены");
                    enemies.Reset();
                    effects.Reset();
                    return true;
                case GameMsg::EffectSpawn:
                {
                    EffectSpawnMsg msg;
                    if (msg.Read(payload) && !waitingGround) effects.OnSpawn(msg, LocalPawn(), now);
                    return true;
                }
                default:
                    return false;
                }
            }

            bool CheckLeftWorld()
            {
                UWorld* world = UWorld::GetWorld();
                if (!world || world == lastWorld) return false;
                lastWorld = world;
                // Враги прошлого мира уничтожены вместе с ним. Гость ключи хоста не теряет: получает их ещё в меню
                if (session->IsHost())
                    enemies.HostWorldChanged();
                else
                    enemies.ClientWorldChanged();
                allies.WorldChanged();
                lifts.WorldChanged();
                bool menu = world->GetName() == MainMenuWorld;
                bool leaving = menu && wasInGameWorld;
                wasInGameWorld = !menu;
                if (!leaving) return false;
                Leave(session->IsHost() ? "хост вышел в главное меню" : "выход в главное меню");
                return true;
            }

            // Гость переносится к хосту, как только оба в одном мире: один раз на мир (после подключения или
            // загрузки мира) и по запросу. Только после конца загрузки: перенос во время загрузочного экрана
            // оставлял гостя на нём навсегда (загрузка ждёт область у точки сохранения, а персонажа там уже нет).
            // Земля у хоста может быть ещё не подгружена (World Partition) — на время ожидания движение выключено,
            // иначе персонаж провалится
            void TickTeleport()
            {
                if (session->IsHost()) return;
                if (noGroundMessageUntil >= 0 && now > noGroundMessageUntil)
                {
                    noGroundMessageUntil = -1;
                    if (shownHint.empty()) ShowScreenMessage(LocalPawn(), "");  // подсказку отдыха/наблюдения не трогаем
                }
                if (waitingGround)
                {
                    ContinueTeleport();
                    return;
                }
                auto host = remotes.find(net::HostId);
                if (host == remotes.end() || host->second.received < 0) return;
                uint32_t world = WorldHash();
                APawn* pawn = LocalPawn();
                // Хост погиб (погибли все) — ждём, пока он сам не вернётся у костра: иначе гость, перезагрузившись первым,
                // переносился к месту гибели хоста, а хост потом появлялся у костра (17.11, со слов пользователя)
                if (host->second.down && ownDown) bothDown = true;
                if (host->second.down || ownDown)
                {
                    if (readySince != -3) Log("телепорт к хосту: %s — жду", ownDown ? "я ещё не вернулся" : "хост погиб");
                    readySince = -3;
                    return;
                }
                if (readySince == -3) readySince = -1;
                bool wanted = pawn && world != 0 && host->second.state.worldHash == world &&
                    (teleportRequested || teleportedWorld != world);
                if (!wanted || !WorldStreamingCompleted(pawn))
                {
                    if (wanted && readySince != -2)
                    {
                        Log("телепорт к хосту: жду конца загрузки мира");
                        readySince = -2;  // -2 — ждём загрузку (чтобы написать в лог один раз)
                    }
                    else if (!wanted)
                    {
                        readySince = -1;
                    }
                    return;
                }
                if (readySince < 0) readySince = now;  // загрузка закончилась только что
                if (now - readySince < TeleportSettle) return;  // загрузка должна держаться завершённой
                teleportedWorld = world;
                teleportRequested = false;
                readySince = -1;
                // Помощник по знаку — на место знака (он сам там стоял в своём мире: земля есть), а не к хосту
                if (localRole == Role::Helper && summonSpotValid && summonSpotWorld == world)
                {
                    summonSpotValid = false;
                    pawn->K2_SetActorLocation(summonSpot, false, nullptr, true);
                    pawn->K2_SetActorRotation(FRotator{ 0.0, summonSpotYaw, 0.0 }, true);
                    Log("помощник: появляюсь у своего знака (%.0f %.0f %.0f)", summonSpot.X, summonSpot.Y, summonSpot.Z);
                    return;
                }
                StartTeleport(pawn, host->second.state);
            }

            // --- страховка от падения в пустоту: у гостя бывает не подгружен пол там, куда его перенесла сессия (светоч, лифт —
            // тестеры 0.1.3, 15.11). Долго падает, ниже последней опоры на 20+ м, под ним 50 м пусто — назад на последнюю опору;
            // её пол тоже пропал — висим там без движения, пока он не подгрузится (до 60 с, потом перенос к хосту) ---
            static bool GroundBelow(APawn* pawn, const FVector& from, double depth)
            {
                FVector to = from;
                to.Z -= depth;
                TArray<AActor*> ignore;
                FHitResult hit{};
                return UKismetSystemLibrary::LineTraceSingle(pawn, from, to, ETraceTypeQuery::TraceTypeQuery1, false, ignore,
                    EDrawDebugTrace::None, &hit, true, FLinearColor{}, FLinearColor{}, 0.0f);
            }

            void TickFallGuard()
            {
                APawn* pawn = LocalPawn();
                UCharacterMovementComponent* movement = pawn ? Movement(pawn) : nullptr;
                if (!movement || waitingGround || ownDown || spectate.active)
                {
                    fallSince = -1;
                    fallHoldSince = -1;
                    return;
                }
                FVector p = pawn->K2_GetActorLocation();
                if (fallHoldSince >= 0)
                {
                    FVector above = safeSpot;
                    above.Z += 100.0;
                    if (GroundBelow(pawn, above, 400.0))
                    {
                        pawn->K2_SetActorLocation(above, false, nullptr, true);
                        movement->Velocity = FVector{};
                        movement->SetMovementMode(EMovementMode::MOVE_Walking, 0);
                        Log("падение: пол под опорой подгрузился через %.1f с — движение включено", now - fallHoldSince);
                        fallHoldSince = -1;
                    }
                    else if (now - fallHoldSince > 60.0)
                    {
                        fallHoldSince = -1;
                        movement->SetMovementMode(EMovementMode::MOVE_Walking, 0);
                        if (!session->IsHost()) teleportRequested = true;
                        Log("падение: пол под опорой не появился за 60 с — %s", session->IsHost() ? "движение включено" : "переношусь к хосту");
                    }
                    else
                    {
                        pawn->K2_SetActorLocation(above, false, nullptr, true);  // висим над опорой
                    }
                    return;
                }
                if (movement->MovementMode == EMovementMode::MOVE_Walking || movement->MovementMode == EMovementMode::MOVE_NavWalking)
                {
                    safeSpot = p;
                    safeWorld = WorldHash();
                    haveSafeSpot = true;
                    fallSince = -1;
                    return;
                }
                if (movement->MovementMode != EMovementMode::MOVE_Falling)
                {
                    fallSince = -1;
                    return;
                }
                if (fallSince < 0) fallSince = now;
                // Монтаж — сценарное падение (прыжок в светоч по сплайну, перемещение): не мешаем
                if (ActiveMontageOf(pawn))
                {
                    fallSince = now;
                    return;
                }
                if (now - fallSince < 2.5 || !haveSafeSpot || safeWorld != WorldHash() || safeSpot.Z - p.Z < 2000.0 || GroundBelow(pawn, p, 5000.0))
                    return;
                // Мир вокруг загружен — это настоящая пропасть игры, а не недогруженный участок: падение как в одиночной игре
                // (15.11 BaFFlaX прыгнул в пропасть, страховка его вернула, а смертельная зона на дне всё равно убила)
                if (WorldStreamingCompleted(pawn))
                {
                    fallSince = now;
                    return;
                }
                fallSince = -1;
                movement->DisableMovement();
                // Скорость падения обнулить: иначе при включении движения игра считала приземление с прежней скоростью — 15.11 гостя
                // вернули на опору после 65 м падения, и через 1.3 с он погиб
                movement->Velocity = FVector{};
                FVector above = safeSpot;
                above.Z += 100.0;
                pawn->K2_SetActorLocation(above, false, nullptr, true);
                fallHoldSince = now;
                Log("падение в пустоту: (%.0f, %.0f, %.0f), под ним 50 м пусто — назад на опору (%.0f, %.0f, %.0f)",
                    p.X, p.Y, p.Z, safeSpot.X, safeSpot.Y, safeSpot.Z);
            }

            void StartTeleport(APawn* pawn, const PlayerState& host)
            {
                // Куда вернуть, если у хоста нет пола (лифт хоста уехал вниз, а у нас он наверху — гость падал в пустоту, тест 13.11).
                // Только место на земле: при повторе из падения прежнее надёжное место остаётся
                auto* movement = Movement(pawn);
                if (!haveTeleportFrom || teleportFromWorld != WorldHash() || (movement && movement->MovementMode == EMovementMode::MOVE_Walking))
                {
                    teleportFromWorld = WorldHash();
                    teleportFrom = pawn->K2_GetActorLocation();
                    teleportFromRotation = pawn->K2_GetActorRotation();
                    haveTeleportFrom = true;
                }
                teleportHost = { host.pos[0], host.pos[1], host.pos[2] };
                teleportHostYaw = host.yaw;
                // Пока область не подгружена — висим позади хоста; точное место выбирает ContinueTeleport
                teleportTarget = TeleportPoint(180.0);
                teleportRotation = { 0.0, host.yaw, 0.0 };
                // Захватчик не появляется у хоста за спиной (20.11): ждёт загрузку в стороне, на кольце 70–100 м
                if (localRole == Role::Invader)
                {
                    double angle = RandomUnit() * 6.28318530718, distance = (InvaderMinDistance + InvaderMaxDistance) / 2;
                    teleportTarget = { teleportHost.X + cos(angle) * distance, teleportHost.Y + sin(angle) * distance, teleportHost.Z + 2000.0 };
                }
                if (auto* movement = Movement(pawn)) movement->DisableMovement();
                HoldAtTarget(pawn);
                pawn->K2_SetActorRotation(teleportRotation, true);
                waitingGround = true;
                groundWaitStarted = now;
                Log("телепорт к хосту: (%.0f, %.0f, %.0f), жду землю", teleportTarget.X, teleportTarget.Y, teleportTarget.Z);
            }

            FVector TeleportPoint(double side) const
            {
                double yaw = (teleportHostYaw + side) * 3.14159265358979 / 180.0;
                return { teleportHost.X + cos(yaw) * TeleportDistance, teleportHost.Y + sin(yaw) * TeleportDistance, teleportHost.Z };
            }

            // Место рядом с хостом: путь от него свободен, есть земля, капсула ни во что не упирается. Перед хостом часто препятствие:
            // у костра он смотрит на костёр, и гость застревал в нём (тест 06.11), поэтому сначала позади и по бокам
            bool FindTeleportSpot(APawn* pawn, FVector& spot, double& chosenSide)
            {
                double radius = 40.0, halfHeight = 90.0;
                if (pawn->IsA(ACharacter::StaticClass()) && static_cast<ACharacter*>(pawn)->CapsuleComponent)
                {
                    radius = static_cast<ACharacter*>(pawn)->CapsuleComponent->GetScaledCapsuleRadius();
                    halfHeight = static_cast<ACharacter*>(pawn)->CapsuleComponent->GetScaledCapsuleHalfHeight();
                }
                TArray<AActor*> ignore;
                bool haveFallback = false;
                for (double side : { 180.0, 90.0, -90.0, 0.0 })
                {
                    FVector point = TeleportPoint(side);
                    FVector top = point, bottom = point;
                    top.Z += 300.0;
                    bottom.Z -= 3000.0;
                    FHitResult ground{};
                    if (!UKismetSystemLibrary::LineTraceSingle(pawn, top, bottom, ETraceTypeQuery::TraceTypeQuery1, false, ignore,
                            EDrawDebugTrace::None, &ground, true, FLinearColor{}, FLinearColor{}, 0.0f))
                        continue;
                    FVector onGround{ ground.ImpactPoint.X, ground.ImpactPoint.Y, ground.ImpactPoint.Z + halfHeight + 5.0 };
                    if (!haveFallback)
                    {
                        haveFallback = true;  // свободного места нет — лучше первое с землёй, чем висеть
                        spot = onGround;
                        chosenSide = side;
                    }
                    FHitResult blocked{};
                    if (UKismetSystemLibrary::LineTraceSingle(pawn, teleportHost, point, ETraceTypeQuery::TraceTypeQuery1, false, ignore,
                            EDrawDebugTrace::None, &blocked, true, FLinearColor{}, FLinearColor{}, 0.0f))
                        continue;
                    FVector above = onGround;
                    above.Z += 1.0;
                    if (UKismetSystemLibrary::CapsuleTraceSingle(pawn, above, onGround, radius, halfHeight, ETraceTypeQuery::TraceTypeQuery1, false, ignore,
                            EDrawDebugTrace::None, &blocked, true, FLinearColor{}, FLinearColor{}, 0.0f))
                        continue;
                    spot = onGround;
                    chosenSide = side;
                    return true;
                }
                return haveFallback;
            }

            static double RandomUnit()
            {
                static std::mt19937 random(static_cast<unsigned>(GetTickCount64()));
                return std::uniform_real_distribution<double>(0.0, 1.0)(random);
            }

            // Захватчик: случайное место в 70–100 м от хоста, куда ходят враги (навигационная сетка) — не на крыше и не в скале;
            // есть земля, капсула свободна. 16 попыток за кадр
            bool FindInvaderSpot(APawn* pawn, FVector& spot, double& distance)
            {
                double radius = 40.0, halfHeight = 90.0;
                if (pawn->IsA(ACharacter::StaticClass()) && static_cast<ACharacter*>(pawn)->CapsuleComponent)
                {
                    radius = static_cast<ACharacter*>(pawn)->CapsuleComponent->GetScaledCapsuleRadius();
                    halfHeight = static_cast<ACharacter*>(pawn)->CapsuleComponent->GetScaledCapsuleHalfHeight();
                }
                TArray<AActor*> ignore;
                for (int attempt = 0; attempt < 16; attempt++)
                {
                    double angle = RandomUnit() * 6.28318530718;
                    double d = InvaderMinDistance + RandomUnit() * (InvaderMaxDistance - InvaderMinDistance);
                    double want[3] = { teleportHost.X + cos(angle) * d, teleportHost.Y + sin(angle) * d, teleportHost.Z };
                    double extent[3] = { 300.0, 300.0, 5000.0 }, found[3];
                    if (!ProjectToNavigation(pawn, want, extent, found)) continue;
                    FVector p{ found[0], found[1], found[2] };
                    double dx = p.X - teleportHost.X, dy = p.Y - teleportHost.Y;
                    double flat = sqrt(dx * dx + dy * dy);
                    if (flat < InvaderMinDistance - 500.0 || flat > InvaderMaxDistance + 500.0) continue;
                    FVector top = p, bottom = p;
                    top.Z += 200.0;
                    bottom.Z -= 500.0;
                    FHitResult ground{};
                    if (!UKismetSystemLibrary::LineTraceSingle(pawn, top, bottom, ETraceTypeQuery::TraceTypeQuery1, false, ignore,
                            EDrawDebugTrace::None, &ground, true, FLinearColor{}, FLinearColor{}, 0.0f))
                        continue;
                    FVector onGround{ ground.ImpactPoint.X, ground.ImpactPoint.Y, ground.ImpactPoint.Z + halfHeight + 5.0 };
                    FVector above = onGround;
                    above.Z += 1.0;
                    FHitResult blocked{};
                    if (UKismetSystemLibrary::CapsuleTraceSingle(pawn, above, onGround, radius, halfHeight, ETraceTypeQuery::TraceTypeQuery1, false, ignore,
                            EDrawDebugTrace::None, &blocked, true, FLinearColor{}, FLinearColor{}, 0.0f))
                        continue;
                    spot = onGround;
                    distance = flat;
                    return true;
                }
                return false;
            }

            void HoldAtTarget(APawn* pawn)
            {
                FVector above = teleportTarget;
                above.Z += 100.0;
                pawn->K2_SetActorLocation(above, false, nullptr, true);
            }

            void ContinueTeleport()
            {
                APawn* pawn = LocalPawn();
                if (!pawn)
                {
                    waitingGround = false;
                    return;
                }
                // Сначала дождаться подгрузки области у хоста, потом искать землю: иначе луч цепляет грубую
                // дальнюю геометрию, и персонаж встаёт не туда
                FVector spot{};
                double side = 0;
                if (localRole == Role::Invader && WorldStreamingCompleted(pawn))
                {
                    double distance = 0;
                    if (FindInvaderSpot(pawn, spot, distance))
                    {
                        pawn->K2_SetActorLocation(spot, false, nullptr, true);
                        // Лицом к хосту
                        double yaw = atan2(teleportHost.Y - spot.Y, teleportHost.X - spot.X) * 180.0 / 3.14159265358979;
                        pawn->K2_SetActorRotation(FRotator{ 0.0, yaw, 0.0 }, true);
                        Log("вторжение: появляюсь в %.0f м от хоста (%.0f %.0f %.0f)", distance / 100.0, spot.X, spot.Y, spot.Z);
                        FinishTeleport(pawn, true);
                        return;
                    }
                    if (now - groundWaitStarted > 8.0 && FindTeleportSpot(pawn, spot, side))
                    {
                        // Вокруг хоста нет подходящего места (узкое подземелье) — как обычно, рядом
                        pawn->K2_SetActorLocation(spot, false, nullptr, true);
                        Log("вторжение: места в 70–100 м не нашлось за 8 с — появляюсь рядом с хостом");
                        FinishTeleport(pawn, true);
                        return;
                    }
                }
                else if (WorldStreamingCompleted(pawn) && FindTeleportSpot(pawn, spot, side))
                {
                    pawn->K2_SetActorLocation(spot, false, nullptr, true);
                    Log("телепорт к хосту: место в стороне %.0f° от взгляда хоста", side);
                    FinishTeleport(pawn, true);
                    return;
                }
                if (now - groundWaitStarted > GroundWaitTimeout)
                    FinishTeleport(pawn, false);
                else
                    HoldAtTarget(pawn);  // висим на месте, пока мир подгружается
            }

            void FinishTeleport(APawn* pawn, bool onGround)
            {
                waitingGround = false;
                if (!onGround && haveTeleportFrom)
                {
                    // Пола у хоста нет — назад, где стоял, а не падение в пустоту
                    pawn->K2_SetActorLocation(teleportFrom, false, nullptr, true);
                    pawn->K2_SetActorRotation(teleportFromRotation, true);
                    ShowScreenMessage(pawn, NoGroundText);
                    noGroundMessageUntil = now + NoGroundMessageTime;
                    Log("телепорт к хосту: земля у хоста не найдена за %.0f с — возвращаю на прежнее место (%.0f, %.0f, %.0f)",
                        GroundWaitTimeout, teleportFrom.X, teleportFrom.Y, teleportFrom.Z);
                    onGround = true;
                }
                else if (onGround)
                {
                    Log("телепорт к хосту завершён");
                }
                else
                {
                    Log("телепорт к хосту: земля не найдена за %.0f с, движение включено", GroundWaitTimeout);
                }
                if (auto* movement = Movement(pawn))
                    movement->SetMovementMode(onGround ? EMovementMode::MOVE_Walking : EMovementMode::MOVE_Falling, 0);
            }

            void ReportRemotes()
            {
                APawn* pawn = LocalPawn();
                FVector own = pawn ? pawn->K2_GetActorLocation() : FVector{};
                uint32_t world = WorldHash();
                for (auto& [id, remote] : remotes)
                {
                    if (remote.received < 0)
                    {
                        Log("  «%s» (id %d): положение ещё не приходило", remote.name.c_str(), id);
                        continue;
                    }
                    const PlayerState& s = remote.state;
                    double dx = s.pos[0] - own.X, dy = s.pos[1] - own.Y, dz = s.pos[2] - own.Z;
                    Log("  «%s» (id %d): (%.0f, %.0f, %.0f) поворот %.0f, скорость %.0f, %s, до меня %.1f м, данным %.0f мс, здоровье %.0f/%.0f",
                        remote.name.c_str(), id, s.pos[0], s.pos[1], s.pos[2], s.yaw,
                        sqrt(s.vel[0] * s.vel[0] + s.vel[1] * s.vel[1]),
                        s.worldHash == world ? "в моём мире" : "в другом мире",
                        sqrt(dx * dx + dy * dy + dz * dz) / 100.0, (now - remote.received) * 1000.0, s.health, s.maxHealth);
                }
            }

            std::unique_ptr<net::Transport> transport;  // объявлен раньше сессии — разрушается после неё
            bool steamTransport = false;
            // Хост ушёл: гость возвращается к своему костру (OnSessionEnded → сброс мира из вызова контроллера, TryReplay)
            static constexpr double HostLeftResetDelay = 3.0;
            static constexpr const char* HostLeftText = "Host left the session. Returning to your campfire…";
            // Роли (0.1.7): ячейки хоста, своя роль гостя, уход помощника после босса
            SlotRules slots;
            Role localRole = Role::Partner;
            static constexpr const char* GoHomeText = "Returning to your world…";
            static constexpr const char* GhostNoRestText = "Phantoms cannot rest in another world";
            static constexpr double BossDismissDelay = 5.0;
            std::string goHomeText;
            double bossDismissAt = -1;
            // Отложенный уход помощника/захватчика после смерти хоста
            static constexpr double InvaderVictoryDelay = 6.0, HelperLeaveDelay = 3.0;
            double goHomeAt = -1;
            std::string goHomeWhy;
            int saveBlockLogs = 0;
            bool levelLogged = false;
            // Вход по кнопке Steam: SteamID хоста ждёт главного меню (до SteamJoinWait), forceSteam — транспорт Steam при создании сессии
            bool replayingInteract = false, replayingBeacon = false;
            // Кат-сцены (TickCinematics): какие идут у меня сейчас; когда хост запустил сцену у меня (гость её хосту не возвращает)
            double lastCinematicScan = 0;
            std::set<std::string> cinematicsPlaying;
            // Костры (TickCampfires): что видели у себя, что повторили по другому игроку (не слать обратно), что ждёт загрузки
            double lastCampfireScan = 0, cinematicQuietUntil = 0;
            uint32_t campfireWorld = 0;
            std::map<std::string, uint8_t> campfireStates, campfireApplied, pendingCampfires;
            std::vector<std::pair<double, std::string>> cinematicProbes;  // разведка 16.11: когда и с какой подписью снять LogCharacterProbe
            std::map<std::string, double> cinematicStartedByHost;
            std::map<std::string, double> interactSent;  // актор → когда разослали/повторили (не дважды за 2 с)
            static constexpr double SteamJoinWait = 180.0;
            uint64_t steamJoinHost = 0;
            double steamJoinUntil = 0, steamJoinNext = 0;
            bool forceSteam = false;
            static constexpr double SteamMenuWait = 180.0;  // заставки при запуске игры из Steam идут ~30 с
            static constexpr double JoinMenuGrace = 3.0;  // с после Join: главный экран мелькает, пока закрывается кооп-меню
            double lastJoinAt = -100;
            double steamMenuUntil = -1, steamMenuNext = 0;
            bool connectedGuest = false;  // был подключённым гостем (Connected) — для причины конца сессии
            double hostLeftResetAt = -1;
            static bool InPlayWorld()
            {
                UWorld* world = UWorld::GetWorld();
                return world && world->GetName() != MainMenuWorld;
            }
            // Поиск хоста среди друзей Steam (Join без адреса) и своё объявление хостом
            static constexpr double FriendSearchTime = 10.0;
            double friendSearchUntil = 0, friendSearchNext = 0;
            bool friendSearchAsked = false;
            std::string presenceSet;
            double presenceAt = 0;
            bool dodgeVeto = true;       // DodgeVeto в config.txt
            double lastOwnDash = -100;
            // Захваты: способность захвата врага по фантому (для монтажа жертвы); последний удар, отменённый рывком
            std::map<AActor*, UObject*> grabAbilities;
            int grabLogs = 0;
            uint16_t lastVetoEnemy = 0;
            double lastVetoAt = -100;
            // Гость: кто держит меня в захвате и монтаж жертвы (пока он играет — удары этого врага не отменяются)
            uint16_t grabEnemy = 0;
            UObject* grabMontage = nullptr;
            int nearPuppetLogs = 0;
            int allyMarkerLogs = 0;
            int spawnerEndLogs = 0;
            std::map<UClass*, bool> leashClasses;
            std::map<std::string, int> leashCounts;
            int leashLogs = 0;
            int spawnTriggerOverrides = 0;
            double lastSpawnTriggerLog = 0;
            int comeUpLogs = 0;
            UObject* traceEnemy = nullptr;       // разведка 11.11: след вызовов вокруг отмены ComeUp
            UObject* traceController = nullptr;
            double enemyTraceUntil = 0;
            int enemyTraces = 0, enemyTraceLines = 0;
            double lastLeashSummary = 0;
            double lastAllyLabels = -100;
            double lastPanelFade = 0;
            std::string shownAllyPanel;

            static UObject* ActiveMontageOf(APawn* pawn)
            {
                if (!pawn || !pawn->IsA(ACharacter::StaticClass())) return nullptr;
                auto* character = static_cast<ACharacter*>(pawn);
                UAnimInstance* anim = character->Mesh ? character->Mesh->GetAnimInstance() : nullptr;
                return anim ? anim->GetCurrentActiveMontage() : nullptr;
            }
            std::unique_ptr<net::Session> session;
            std::map<uint8_t, Remote> remotes;
            PendingRest localRest;
            PendingRest replayRest;  // все готовы — ждёт безопасного вызова (TryReplayRest)
            double replayRestSince = 0;
            bool replayingCall = false;
            std::string shownHint;
            // Меню костра ведёт хост (v37): действие хоста, которое гость повторит у себя (из вызова контроллера, TryCampAction)
            struct CampPending
            {
                std::string action, area, arg;
                uint8_t input = 0;
                double deadline = -1;  // < 0 — нет действия
                double nextTry = 0;
                int stage = 0;         // перенос: 0 — закрыть своё меню, 1 — меню закрывается, переносимся
                double stageAt = 0;
            } campPending;
            bool hostInCampMenu = false;   // гость: меню костра у хоста открыто — выйти можно только вместе с ним
            bool campReplaying = false;    // гость нажимает пункт своего меню вслед за хостом — хук не мешает
            double campActionSentAt = -100;
            double campDungeonAt = -100;   // гость вошёл в светоч пунктом меню — вход по BeaconEnter не нужен
            std::string campHint;
            double campHintUntil = -1;
            std::string restCount;         // «1/2»: сколько живых игроков ждут отдыха (считает хост, BroadcastRestCount)
            // Смерть и наблюдение
            PendingRest spectate;      // отложенный выбор на экране смерти — пока он есть, наблюдаем
            PendingRest replayDeath;   // выбор к повтору (ждёт безопасного вызова)
            bool ownDown = false;      // свой персонаж погиб и ещё не вернулся
            bool deathFlowAllowed = false;  // погибли все — экран смерти не перехватывать
            bool reviving = false;     // ждём своего нового персонажа после перезагрузки
            APawn* reviveFromPawn = nullptr;
            double reviveSeen = -1;
            double lastViewTargetApplied = -1;
            uint8_t spectateId = net::InvalidId;  // выбранный для наблюдения союзник (TickSpectateSwitch)
            bool spectateLeftDown = false, spectateRightDown = false;
            struct RemoteCameraState
            {
                UClass* cls;
                int32_t index;
                double until;  // до какого времени идёт монтаж фантома с этим состоянием
            };
            std::vector<RemoteCameraState> remoteCameraStates;
            ACharacter* spectateTarget = nullptr;
            StopTrace ownStopTrace;
            int64_t spectateLookFrame = -1;
            double spectateLastYaw = 0, spectateLastPitch = 0;
            std::set<uint8_t> downPlayers;  // хост: погибшие (наблюдают)
            std::map<uint8_t, std::string> restReady;  // хост: кто у какого костра ждёт отдыха
            EnemySync enemies{ [this](GameMsg type, const net::ByteWriter& w, bool reliable, uint8_t to) {
                if (!session) return;
                if (to == net::InvalidId)
                    session->Broadcast(static_cast<uint8_t>(type), w, reliable);
                else
                    session->Send(to, static_cast<uint8_t>(type), w, reliable);
            } };
            AllySync allies{ [this](GameMsg type, const net::ByteWriter& w, bool reliable, uint8_t to) {
                if (!session) return;
                if (to == net::InvalidId)
                    session->Broadcast(static_cast<uint8_t>(type), w, reliable);
                else
                    session->Send(to, static_cast<uint8_t>(type), w, reliable);
            }, [this](const AActor* actor) { return PuppetOwner(actor) != net::InvalidId; } };
            LiftSync lifts{ [this](GameMsg type, const net::ByteWriter& w, bool reliable, uint8_t) {
                if (session) session->Broadcast(static_cast<uint8_t>(type), w, reliable);
            } };
            EffectSync effects{ [this](GameMsg type, const net::ByteWriter& w, bool reliable, uint8_t to) {
                if (session) session->Broadcast(static_cast<uint8_t>(type), w, reliable);
            }, enemies,
            [this](const AActor* actor) -> uint8_t {
                if (session && actor && actor == LocalPawn()) return session->LocalId();
                return PuppetOwner(actor);
            },
            [this](uint8_t id) -> AActor* {
                if (session && id == session->LocalId()) return LocalPawn();
                return PuppetActor(id);
            } };
            double now = 0;
            double lastStateSent = 0;
            double lastReport = 0;
            double lastAppearanceCheck = 0;
            AppearanceInfo ownAppearance;  // последняя разосланная своя внешность
            AppearanceInfo pendingAppearance;  // замеченная своя внешность, ждёт AppearanceSettle
            double pendingAppearanceSince = 0;
            UAnimMontage* lastMontage = nullptr;
            UAnimMontage* previousMontage = nullptr;  // объявленный до lastMontage (см. CheckOwnMontage: два монтажа сразу)
            double lastMontageChange = 0;
            float lastMontagePosition = 0;
            std::set<std::pair<UObject*, int32_t>> spawnersInside;  // спавнеры близости, в сфере которых кто-то уже стоит
            double lastSpawnerCheck = 0, lastSpawnerReport = 0;
            std::set<std::string> sentCues;
            std::vector<std::pair<AActor*, std::string>> pendingBursts;
            std::set<std::string> sentStateCues;
            std::vector<std::tuple<AActor*, std::string, bool>> pendingStateCues;
            struct PhantomState
            {
                UObject* cue;
                int32_t cueIndex;
                AActor* target;
                int32_t targetIndex;
                bool begin;
            };
            std::vector<PhantomState> pendingPhantomStates;  // эффекты состояния на фантомах — доделать в тике
            bool stateCueBroken = false;  // доделка упала с исключением — больше не пробуем (TryCompleteState)
            double lastCueCheck = 0;
            static constexpr double RemoteCameraWindow = 15.0;  // с после монтажа фантома: его состояние камеры могло остаться
            double lastRemoteMontage = -1, lastCameraCleanup = 0;

            UWorld* lastWorld = nullptr;   // только для сравнения: смена мира
            bool wasInGameWorld = false;

            uint32_t teleportedWorld = 0;  // хэш мира, в котором гость уже перенесён к хосту
            bool teleportRequested = false;
            double readySince = -1;
            bool waitingGround = false;
            FVector teleportFrom{};  // где гость стоял на земле перед переносом
            FRotator teleportFromRotation{};
            bool haveTeleportFrom = false;
            uint32_t teleportFromWorld = 0;
            double noGroundMessageUntil = -1;
            // Страховка от падения (TickFallGuard)
            FVector safeSpot{};
            uint32_t safeWorld = 0;
            bool haveSafeSpot = false;
            double fallSince = -1;
            double fallHoldSince = -1;
            double groundWaitStarted = 0;
            FVector teleportTarget{};
            FVector teleportHost{};       // где стоял хост, когда начался перенос
            double teleportHostYaw = 0;
            FRotator teleportRotation{};
        };

        Online* TheOnline = nullptr;

        void ToggleTrace(double now)
        {
            if (!Tracing)
            {
                TraceCalls.clear();
                TraceStart = now;
                Tracing = true;
                Log("трассировка: начата (Ctrl+F10 — закончить)");
                return;
            }
            Tracing = false;
            std::vector<std::pair<std::pair<UClass*, UFunction*>, TraceEntry>> calls(TraceCalls.begin(), TraceCalls.end());
            std::sort(calls.begin(), calls.end(), [](const auto& a, const auto& b) { return a.second.first < b.second.first; });
            size_t printed = 0, background = 0;
            for (auto& [key, entry] : calls)
            {
                if (entry.first - TraceStart < TraceSkipFirst)
                {
                    background++;
                    continue;
                }
                if (printed++ >= TraceMaxLines) break;
                Log("  +%.2f x%u %s | %s", entry.first - TraceStart, entry.count, entry.cls.c_str(), entry.fn.c_str());
            }
            Log("трассировка: закончена через %.1f с — разных вызовов %zu, напечатано %zu, фоновых %zu", now - TraceStart,
                calls.size(), (std::min)(printed, TraceMaxLines), background);
            TraceCalls.clear();
        }

        // «ms2 host», «ms2 join [адрес]», «ms2 leave», «ms2 status»
        void HandleCommand(const std::string& line)
        {
            std::istringstream in(line);
            std::string prefix, command, argument;
            in >> prefix >> command >> argument;
            Log("команда: %s", line.c_str());
            if (command == "host") TheOnline->Host();
            else if (command == "join") TheOnline->Join(argument);
            else if (command == "leave") TheOnline->Leave();
            else if (command == "mainmenu") TheOnline->BackToMainScreen();
            else if (command == "status")
            {
                TheOnline->PrintStatus();
                TheOnline->LogCharacterProbe("Ctrl+F8");
            }
            else if (command == "tohost") TheOnline->RequestTeleport();
            else if (command == "enemies") DumpEnemies(LocalPawn(), argument.empty() ? 60.0 : atof(argument.c_str()));
            else if (command == "sign") TheOnline->ToggleSign();
            else if (command == "summon") TheOnline->SummonNearestSign();
            else if (command == "invade") TheOnline->StartInvasion();
            else if (command == "menu") TheOnline->ToggleMenu(argument.empty() ? "main" : argument);
            else if (command == "set")
            {
                // «ms2 set Ключ Значение» — настройка из меню F2: в config.txt и сразу в силу; меню настроек — снова
                std::string value;
                in >> value;
                TheOnline->ApplySetting(argument, value);
            }
            else Log("команды: ms2 host | ms2 join [адрес] | ms2 leave | ms2 status | ms2 tohost | ms2 enemies [радиус, м] | ms2 sign | ms2 summon | ms2 invade");
        }

        int32_t AggroDecoratorName = -1, AggroAbilityName = -1, ConditionCheckName = -1, ActivateAbilityName = -1, ActivateFromEventName = -1,
            EndPlayName = -1;

        bool KeyPressed(int key)
        {
            static bool wasDown[256] = {};
            bool down = (GetAsyncKeyState(key) & 0x8000) != 0;
            bool pressed = down && !wasDown[key];
            wasDown[key] = down;
            return pressed;
        }

        // Две копии игры на одном ПК: клавиши — только окну в фокусе
        bool OurWindowFocused()
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            return pid == GetCurrentProcessId();
        }

        void PollHotkeys()
        {
            bool host = KeyPressed(VK_F5), join = KeyPressed(VK_F6), leave = KeyPressed(VK_F7), status = KeyPressed(VK_F8),
                toHost = KeyPressed(VK_F9), enemies = KeyPressed(VK_F3), trace = KeyPressed(VK_F10);  // F11 — полноэкранный режим игры
            bool streamingMap = KeyPressed(VK_F2);
            // Знаки и вторжения (0.1.7): Ctrl+F1 — положить/убрать свой знак помощника, Ctrl+F4 — призвать знак рядом, Ctrl+F12 — вторгнуться
            bool sign = KeyPressed(VK_F1), summon = KeyPressed(VK_F4), invade = KeyPressed(VK_F12);
            bool escape = KeyPressed(VK_ESCAPE);
            bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            // F2 без Ctrl — меню кооператива (20.11); Esc — закрыть его (ввод в меню идёт только окну, игра Esc не получит)
            if (!ctrl && OurWindowFocused() && TheOnline)
            {
                if (streamingMap) TheOnline->ToggleMenu();
                else if (escape && TheOnline->MenuOpen()) TheOnline->OnMenuEscape();
            }
            if (!ctrl || !OurWindowFocused()) return;
            // Знак, призыв и вторжение — только из меню F2 (20.11: «Ctrl+F1 не должна работать, там уже есть меню»)
            (void)sign;
            (void)summon;
            (void)invade;
            // Разведка (09.11): отладочная карта участков World Partition и источников загрузки — если в игровой сборке не вырезана
            if (streamingMap)
            {
                if (APawn* pawn = LocalPawn())
                {
                    UKismetSystemLibrary::ExecuteConsoleCommand(pawn, FString(L"wp.Runtime.ToggleDrawRuntimeHash2D"), nullptr);
                    UKismetSystemLibrary::ExecuteConsoleCommand(pawn, FString(L"wp.Runtime.ToggleDrawStreamingSources"), nullptr);
                    FVector own = pawn->K2_GetActorLocation();
                    Log("отладочная карта участков мира: переключена (Ctrl+F2); я в (%.0f %.0f %.0f)", own.X, own.Y, own.Z);
                    if (TheOnline) TheOnline->LogPuppetPositions();
                }
            }
            if (trace) ToggleTrace(Seconds());
            if (host) HandleCommand("ms2 host");
            if (join) HandleCommand("ms2 join");
            if (leave) HandleCommand("ms2 leave");
            if (status) HandleCommand("ms2 status");
            if (toHost) HandleCommand("ms2 tohost");
            if (enemies) HandleCommand("ms2 enemies");
        }

        void TickBody(double now)
        {
            if (!ExecConsoleFn)
            {
                ExecConsoleFn = UKismetSystemLibrary::StaticClass()->GetFunction("KismetSystemLibrary", "ExecuteConsoleCommand");
                Log(ExecConsoleFn ? "команды Lua подключены (ExecuteConsoleCommand)" : "не найдена ExecuteConsoleCommand");
            }
            if (BeginPlayName < 0) BeginPlayName = NameIndex("ReceiveBeginPlay");
            if (RestEventName < 0) RestEventName = NameIndex(RestEventFunction);
            if (InteractStartName < 0) InteractStartName = NameIndex("OnInteractStart");
            if (InteractInputName < 0) InteractInputName = NameIndex("OnInputEvent_Completed");
            if (SpartaApplyHitName < 0) SpartaApplyHitName = NameIndex("SpartaApplyHit");
            if (TarGolemDeathName < 0) TarGolemDeathName = NameIndex(TarGolemDeathHandler);
            if (SkipEventName < 0) SkipEventName = NameIndex("OnSkipEvent");
            if (MenuConfirmName < 0) MenuConfirmName = NameIndex("HandleConfirmation");
            if (MenuCloseName < 0) MenuCloseName = NameIndex("OnMenuClose");
            if (MenuNavConfirmName < 0) MenuNavConfirmName = NameIndex(MenuNavConfirmFunction);
            if (MenuBackName < 0) MenuBackName = NameIndex(MenuBackFunction);
            if (NavClickName < 0) NavClickName = NameIndex("BndEvt__WBP_NavigationButton_ButtonWidget_K2Node_ComponentBoundEvent_0_OnButtonClickedEvent__DelegateSignature");
            if (OptionLeftName < 0) OptionLeftName = NameIndex("BndEvt__WBP_NB_Option_Button_Left_K2Node_ComponentBoundEvent_0_OnButtonClickedEvent__DelegateSignature");
            if (OptionRightName < 0) OptionRightName = NameIndex("BndEvt__WBP_NB_Option_Button_Right_K2Node_ComponentBoundEvent_1_OnButtonClickedEvent__DelegateSignature");
            if (SliderLeftName < 0) SliderLeftName = NameIndex("BndEvt__WBP_NB_Option_Slider_WBP_ArrowButton_L_K2Node_ComponentBoundEvent_9_OnClicked__DelegateSignature");
            if (SliderRightName < 0) SliderRightName = NameIndex("BndEvt__WBP_NB_Option_Slider_WBP_ArrowButton_R_K2Node_ComponentBoundEvent_7_OnClicked__DelegateSignature");
            if (NavHoverName < 0) NavHoverName = NameIndex("BndEvt__WBP_NavigationButton_ButtonWidget_K2Node_ComponentBoundEvent_1_OnButtonHoverEvent__DelegateSignature");
            if (BossDefeatedName < 0) BossDefeatedName = NameIndex("BossDefeated");
            if (BeaconEnterName < 0) BeaconEnterName = NameIndex("OnBeaconEnterNotify");
            if (LandingConfirmName < 0) LandingConfirmName = NameIndex(LandingConfirmFunction);
            if (LandingBackName < 0) LandingBackName = NameIndex(LandingBackFunction);
            if (LandingCloseName < 0) LandingCloseName = NameIndex("OnMenuCloseStarted");
            if (TravelActivateName < 0) TravelActivateName = NameIndex("K2_ActivateAbility");
            if (TravelActivateEventName < 0) TravelActivateEventName = NameIndex("K2_ActivateAbilityFromEvent");
            if (CanUseName < 0) CanUseName = NameIndex("CanUse");
            if (ExecuteName < 0) ExecuteName = NameIndex("Execute");
            if (DeathStartedName < 0) DeathStartedName = NameIndex("OnDeathStarted");
            if (DeathSelectionName < 0) DeathSelectionName = NameIndex("OnDeathSelection");
            if (DeathLoadingName < 0) DeathLoadingName = NameIndex("CreateLoadingScreen");
            if (DeathEffectEndName < 0) DeathEffectEndName = NameIndex("OnEffectEnd");
            if (SpawnerOverlapName < 0) SpawnerOverlapName = NameIndex(SpawnerOverlapFunction);
            if (CueBurstName < 0) CueBurstName = NameIndex("OnBurst");
            if (ReceivedNotifyName < 0) ReceivedNotifyName = NameIndex("Received_Notify");
            if (CueHandleName < 0) CueHandleName = NameIndex("K2_HandleGameplayCue");
            if (CameraPivotName < 0) CameraPivotName = NameIndex("GetCameraPivot");
            if (PlayerDeathName < 0) PlayerDeathName = NameIndex("OnPlayerDeath");
            if (HandleDeaggroName < 0) HandleDeaggroName = NameIndex("HandleDeaggro");
            if (OnDeaggroName < 0) OnDeaggroName = NameIndex("OnDeaggro");
            if (ActivateAbilityName < 0) ActivateAbilityName = NameIndex("K2_ActivateAbility");
            if (ActivateFromEventName < 0) ActivateFromEventName = NameIndex("K2_ActivateAbilityFromEvent");
            if (EndPlayName < 0) EndPlayName = NameIndex("ReceiveEndPlay");
            // Хук на удары (адреса — из vtable образца USpartaHitPayload; класс может загрузиться не сразу)
            if (now - LastHitHookCheck >= 1.0)
            {
                LastHitHookCheck = now;
                InstallHitHooks();
            }
            PollHotkeys();
            TheOnline->Tick(now);
            if (std::string command = TheOnline->TakeMenuCommand(); !command.empty()) HandleCommand(command);  // пункт меню F2
            TheOnline->FlushNet();  // отправленное в этом тике — сразу, одной пачкой на собеседника
            // Имя берём в тике, не в хуке ProcessEvent: NameIndex сам вызывает ProcessEvent (static в хуке повесил игру 08.11)
            if (ConditionCheckName < 0) ConditionCheckName = NameIndex("PerformConditionCheckAI");
            if (AutoTestRole() != AutoRole::None)
            {
                if (AggroDecoratorName < 0) AggroDecoratorName = NameIndex("PerformConditionCheckAI");
                if (AggroAbilityName < 0) AggroAbilityName = NameIndex("K2_ActivateAbility");
                AutoContext context;
                context.now = now;
                context.pawn = LocalPawn();
                context.sessionActive = TheOnline->SessionActive();
                context.players = TheOnline->SessionPlayers();
                context.command = [](const std::string& line) { HandleCommand(line); };
                context.setAggro = [](int mode, const std::string& label) { TheOnline->SetAggroTest(mode, label); };
                context.pvpTarget = TheOnline->PvpTarget();
                context.pvpLocked = TheOnline->PvpLocked();
                // Автотест pvp: хост проверяет захват цели на фантоме захватчика (19.11: захватчика нельзя было взять в прицел)
                static double lastLockProbe = 0, lastRiposteTry = 0;
                // Сам бьёт оглушённого — только в проверке без человека (-ms2pvpfakestun); 20.11 пользователь играл хостом в окне автотеста,
                // и персонаж атаковал за него
                if (AutoTestRole() == AutoRole::Host && wcsstr(GetCommandLineW(), L"-ms2scenario=pvp") && wcsstr(GetCommandLineW(), L"-ms2pvpfakestun") &&
                    context.pawn && TheOnline->PvpStunnedNear() && now - lastRiposteTry >= 1.0)
                {
                    lastRiposteTry = now;
                    if (AActor* target = TheOnline->PvpTarget())
                    {
                        FVector a = target->K2_GetActorLocation(), b = context.pawn->K2_GetActorLocation();
                        context.pawn->K2_SetActorRotation(FRotator{ 0.0, atan2(a.Y - b.Y, a.X - b.X) * 180.0 / 3.14159265358979, 0.0 }, false);
                    }
                    Log("автотест: хост бьёт оглушённого (%s)", InjectPress(context.pawn, "/Game/Sparta/Core/Input/Actions/IA_Attack_Primary.IA_Attack_Primary") ? "нажато" : "не нажато");
                }
                if (AutoTestRole() == AutoRole::Host && wcsstr(GetCommandLineW(), L"-ms2scenario=pvp") && now - lastLockProbe >= 5.0 &&
                    TheOnline->PvpTarget() && context.pawn)
                {
                    lastLockProbe = now;
                    FVector a = TheOnline->PvpTarget()->K2_GetActorLocation(), b = context.pawn->K2_GetActorLocation();
                    Log("автотест: захват цели — %s (захватчик в %.1f м)", ToggleLockOnProbe(context.pawn).c_str(),
                        sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y)) / 100.0);
                }
                AutoTestTick(context);
            }
        }

        // Где случилось исключение: адрес кода (модуль + смещение — по build\MS2OnlineNative.map находится функция) и адрес данных.
        // 15.11 мод упал через 1 мс после «фантом создан», а в логе был только код — место не узнать
        void* LastExceptionAt = nullptr;
        ULONG_PTR LastExceptionData = 0;
        DWORD LastExceptionCode = 0;

        DWORD CaptureException(EXCEPTION_POINTERS* info)
        {
            LastExceptionAt = info->ExceptionRecord->ExceptionAddress;
            LastExceptionData = info->ExceptionRecord->NumberParameters >= 2 ? info->ExceptionRecord->ExceptionInformation[1] : 0;
            LastExceptionCode = info->ExceptionRecord->ExceptionCode;
            return EXCEPTION_EXECUTE_HANDLER;
        }

        std::string ExceptionPlace()
        {
            HMODULE module = nullptr;
            char name[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    static_cast<LPCSTR>(LastExceptionAt), &module) && module)
            {
                GetModuleFileNameA(module, name, MAX_PATH);
                if (const char* slash = strrchr(name, '\\')) memmove(name, slash + 1, strlen(slash));
            }
            unsigned long long offset = module ? reinterpret_cast<uintptr_t>(LastExceptionAt) - reinterpret_cast<uintptr_t>(module) : 0;
            char text[MAX_PATH + 120];
            snprintf(text, sizeof(text), "исключение 0x%08lX, код %s+0x%llX, данные 0x%llX", LastExceptionCode, name, offset,
                static_cast<unsigned long long>(LastExceptionData));
            return text;
        }

        void LogException(const char* where, DWORD code)
        {
            Log("ИСКЛЮЧЕНИЕ 0x%08X в %s — мод выключен до перезапуска игры; %s, шаг: %s", code, where, ExceptionPlace().c_str(),
                TickStage ? TickStage : "?");
        }

        // Исключение в коде мода не должно ронять игру: выключаем мод и пишем в лог
        void GuardedTick(double now)
        {
            __try
            {
                TickBody(now);
            }
            __except (CaptureException(GetExceptionInformation()))
            {
                Disabled = true;
                LogException("тике мода", GetExceptionCode());
            }
        }

        void GuardedCommand(const std::string& line)
        {
            InTick = true;
            __try
            {
                HandleCommand(line);
            }
            __except (CaptureException(GetExceptionInformation()))
            {
                Disabled = true;
                LogException("команде", GetExceptionCode());
            }
            InTick = false;
        }

        void __fastcall ProcessEventHook(UObject* object, UFunction* function, void* params)
        {
            // Команды от Lua: KismetSystemLibrary:ExecuteConsoleCommand(ctx, "ms2 …") до движка не доходят
            if (function == ExecConsoleFn && function && params && !Disabled)
            {
                auto* p = static_cast<Params::KismetSystemLibrary_ExecuteConsoleCommand*>(params);
                std::string command = p->Command.ToString();
                if (command.rfind("ms2", 0) == 0)
                {
                    GuardedCommand(command);
                    return;
                }
            }
            if (function && object && !Disabled && function->Name.ComparisonIndex == TarGolemDeathName && TheOnline &&
                GetCurrentThreadId() == GameThreadId && TheOnline->DuplicateTarGolemDeath(object)) return;
            // Двери, ворота, рычаги: взаимодействие у одного — то же у других (см. Online::OnLocalInteract)
            if (function && object && !Disabled && function->Name.ComparisonIndex == InteractStartName && TheOnline &&
                GetCurrentThreadId() == GameThreadId)
                TheOnline->OnLocalInteract(object);  // обычно не видно (зов изнутри блупринта) — см. OnInteractInput
            if (function && object && !Disabled && function->Name.ComparisonIndex == InteractInputName && TheOnline &&
                GetCurrentThreadId() == GameThreadId)
                TheOnline->OnInteractInput(object);
            // Разведка 18.11: способности оболочек (Eredrim, Genessa, Gragu, Proxima, Sariel/Thorn, Tiel) — какая своя способность
            // запустилась и что игра делает 6 с после неё (новые пары «класс.функция»: эффекты, призывы, снаряды, ауры). По ним
            // решим, что передавать другим игрокам. Шум (деревья поведения, уведомления анимаций, виджеты, камера) не пишем
            if (function && object && object->Class && !Disabled && GetCurrentThreadId() == GameThreadId)
            {
                static double abilityWindowUntil = -1;
                static std::set<std::pair<int32_t, int32_t>> abilitySeen;  // индексы имён класса и функции
                static int abilityLines = 0;
                double nowSec = Seconds();
                int32_t fnIndex = function->Name.ComparisonIndex;
                // Экземпляр способности создаётся с владельцем-актором (Outer), бывает и через компонент — проверяем оба уровня
                if ((fnIndex == TravelActivateName || fnIndex == TravelActivateEventName) && object->Outer &&
                    (object->Outer == static_cast<UObject*>(LocalPawn()) ||
                     (object->Outer->Outer && object->Outer->Outer == static_cast<UObject*>(LocalPawn()))))
                {
                    std::string cls = object->Class->GetName();
                    // 18.11: у Harros своя ветка (GA_Harros_Ability, GA_StoneStun_Handler, GA_Harden_Original) — в прошлый раз использован
                    // StoneStun, а разведка его не заметила. Плюс всё, что наследует GA_ShellAbilityBase
                    static const char* shells[] = { "Eredrim", "Genessa", "Gragu", "Proxima", "Sariel", "Tiel", "Harros_Ability", "StoneStun", "Harden" };
                    UClass* shellBase = BlueprintClass("GA_ShellAbilityBase_C");
                    bool isShell = shellBase && object->IsA(shellBase);
                    for (const char* shell : shells) isShell = isShell || cls.find(shell) != std::string::npos;
                    if (isShell)
                    {
                        Log("способность: %s — запущена, смотрю 6 с", cls.c_str());
                        abilityWindowUntil = nowSec + 6.0;
                        abilitySeen.clear();
                        abilityLines = 0;
                    }
                }
                else if (nowSec < abilityWindowUntil && abilityLines < 80 &&
                    abilitySeen.insert({ object->Class->Name.ComparisonIndex, fnIndex }).second)
                {
                    std::string cls = object->Class->GetName();
                    static const char* noise[] = { "BTD_", "BTT_", "BTS_", "ANS_", "AN_", "ABP", "WBP_", "BPC_Debug", "CameraState", "EQS", "EQC_",
                        "AnimNotify", "SpartaAnimNotify", "CSAnimNotify", "AnimSingleNode", "LevelSequence" };
                    bool skip = false;
                    for (const char* n : noise) skip = skip || cls.rfind(n, 0) == 0;
                    if (!skip)
                    {
                        abilityLines++;
                        Log("способность:   %s (%s).%s", object->GetName().c_str(), cls.c_str(), function->GetName().c_str());
                    }
                }
            }
            // Разведка 16.11: дерево ресурса (удар гостя не засчитывается) и лифт гостя (не дошёл до OnInputEvent_Completed) — какие
            // классы получают удар не по персонажу (SpartaApplyHit) и завершённое удержание/взаимодействие. По разу на класс и функцию
            if (function && object && object->Class && !Disabled && GetCurrentThreadId() == GameThreadId)
            {
                static std::map<int32_t, uint8_t> reconNames;  // индекс имени функции → 0 не нужна, 1 удар, 2 взаимодействие
                static std::set<std::pair<int32_t, std::string>> reconLogged;
                int32_t nameIndex = function->Name.ComparisonIndex;
                auto it = reconNames.find(nameIndex);
                if (it == reconNames.end())
                {
                    std::string fn = function->GetName();
                    uint8_t kind = fn == "SpartaApplyHit" ? 1
                        : fn.find("OnHoldInteractionCompleted") != std::string::npos || fn.find("_OnInteraction__") != std::string::npos ? 2 : 0;
                    it = reconNames.emplace(nameIndex, kind).first;
                }
                if (it->second && reconLogged.size() < 300 && !(it->second == 1 && object->IsA(ACharacter::StaticClass())))
                {
                    std::string cls = object->Class->GetName();
                    if (reconLogged.insert({ nameIndex, cls }).second)
                    {
                        AActor** who = it->second == 1 ? static_cast<AActor**>(FunctionParam(function, params, "Instigator")) : nullptr;
                        Log("разведка: %s %s (%s).%s%s%s", it->second == 1 ? "удар по предмету" : "взаимодействие", object->GetName().c_str(),
                            cls.c_str(), function->GetName().c_str(), who && *who ? ", бил " : "", who && *who ? (*who)->GetName().c_str() : "");
                    }
                }
            }
            // Пропуск кат-сцены — голосованием (см. Online::OnLocalSkip)
            // PvP: моя атака началась — рядом оглушённый враг-игрок → добивание (Online::OnOwnAttackStarted)
            if (function && object && object->Class && object->Outer && !Disabled && TheOnline && GetCurrentThreadId() == GameThreadId &&
                (function->Name.ComparisonIndex == TravelActivateName || function->Name.ComparisonIndex == TravelActivateEventName) &&
                object->Outer == static_cast<UObject*>(LocalPawn()) && object->Class->GetName().find("Attack") != std::string::npos)
                TheOnline->OnOwnAttackStarted();
            // Меню F2: выбор пункта и «назад» приходят событиями списка/слушателя ввода (через ProcessEvent; HandleConfirmation и
            // OnMenuClose окно зовёт внутри блупринта — хуку не видны). Родную обработку окна для своего меню не пускаем: пункты наши
            if (function && object && !Disabled && TheOnline && GetCurrentThreadId() == GameThreadId && TheOnline->IsCoopMenu(object))
            {
                int32_t name = function->Name.ComparisonIndex;
                if ((name == MenuNavConfirmName || name == MenuConfirmName) && params)
                {
                    // (NavigableWidget, NavigableIndex, Input) / (Widget, Index, Input) — номер по смещению 8
                    TheOnline->OnMenuConfirm(*reinterpret_cast<int32_t*>(static_cast<uint8_t*>(params) + 8));
                    return;
                }
                if (name == MenuBackName || name == MenuCloseName)
                {
                    TheOnline->OnMenuBack();
                    return;
                }
            }
            // Стрелки «‹ ›» переключателя и ползунка в настройках меню F2
            if (function && object && !Disabled && TheOnline && GetCurrentThreadId() == GameThreadId && TheOnline->MenuOpen())
            {
                int32_t name = function->Name.ComparisonIndex;
                if (name == OptionLeftName || name == SliderLeftName) TheOnline->OnMenuOptionArrow(object, -1);
                else if (name == OptionRightName || name == SliderRightName) TheOnline->OnMenuOptionArrow(object, 1);
            }
            // Мышь по кнопкам меню F2: события UButton внутренней кнопки окна (WBP_NavigationButton)
            if (function && object && !Disabled && TheOnline && GetCurrentThreadId() == GameThreadId && TheOnline->MenuOpen() &&
                (function->Name.ComparisonIndex == NavClickName || function->Name.ComparisonIndex == NavHoverName))
            {
                if (function->Name.ComparisonIndex == NavClickName) TheOnline->OnMenuButtonClick(object);
                else TheOnline->OnMenuButtonHover(object);
            }
            if (function && object && !Disabled && function->Name.ComparisonIndex == BossDefeatedName && TheOnline &&
                GetCurrentThreadId() == GameThreadId)
                TheOnline->OnBossDefeated(object);
            if (function && object && !Disabled && function->Name.ComparisonIndex == SkipEventName && TheOnline &&
                GetCurrentThreadId() == GameThreadId && object->Class && object->Class->GetName() == "BP_CinematicPlayer_C" &&
                TheOnline->OnLocalSkip(object))
                return;
            // Разрушаемые предметы: удар по ним — разбились ли от него (см. Online::OnBreakableHit)
            if (function && object && params && !Disabled && function->Name.ComparisonIndex == SpartaApplyHitName && TheOnline &&
                GetCurrentThreadId() == GameThreadId)
                if (UClass* breakable = BreakableClass(); breakable && object->IsA(breakable))
                {
                    bool before = BreakableBroken(static_cast<AActor*>(object));
                    ProcessEventOrig(object, function, params);
                    TheOnline->OnBreakableHit(object, function, params, before);
                    return;
                }
            if (function && object && !Disabled && function->Name.ComparisonIndex == BeaconEnterName && TheOnline &&
                GetCurrentThreadId() == GameThreadId)
                TheOnline->OnLocalBeaconEnter();
            // Разведка 15.11 (общий сюжет: кат-сцены хоста — и у гостя): какие вызовы актора кат-сцены BP_CinematicPlayer
            // (и его копии персонажа) проходят через ProcessEvent — по ним сделаем запуск той же кат-сцены у гостя
            if (function && object && object->Class && !Disabled && GetCurrentThreadId() == GameThreadId)
            {
                static std::map<UClass*, bool> cinematicClasses;
                static std::set<std::pair<UObject*, UFunction*>> cinematicLogged;
                auto it = cinematicClasses.find(object->Class);
                if (it == cinematicClasses.end())
                {
                    std::string cls = object->Class->GetName();
                    it = cinematicClasses.emplace(object->Class, cls.find("Cinematic") != std::string::npos ||
                        cls.find("LevelSequence") != std::string::npos).first;
                }
                if (it->second && cinematicLogged.size() < 400 && cinematicLogged.insert({ object, function }).second)
                    Log("кат-сцена: %s (%s).%s", object->GetName().c_str(), object->Class->GetName().c_str(), function->GetName().c_str());
            }
            // Меню костра: выход и переносы ведёт хост (см. Online::OnLandingConfirm)
            if (function && object && !Disabled && TheOnline && GetCurrentThreadId() == GameThreadId)
            {
                int32_t name = function->Name.ComparisonIndex;
                if (name == LandingConfirmName && TheOnline->OnLandingConfirm(object, params)) return;
                if (name == LandingBackName && TheOnline->OnLandingBack()) return;
                if (name == LandingCloseName && object->Class && object->Class->GetName().find("LandingArea") != std::string::npos)
                    TheOnline->OnLandingMenuClose(object);
                // Mether's Breath у гостя: «можно применить?» — нет (игра сама пишет «Cannot Use Right Now»), применение — не пускать
                if ((name == CanUseName || name == ExecuteName) && object->Class && object->Class->GetName() == "BP_Behavior_ReturnHUB_C" &&
                    params && TheOnline->BlockGuestReturnHub(name == ExecuteName))
                {
                    if (name == CanUseName)
                    {
                        ProcessEventOrig(object, function, params);
                        static_cast<uint8_t*>(params)[0x31] = 0;  // BP_Behavior_ReturnHUB_C_CanUse::ReturnValue
                    }
                    return;
                }
                if ((name == TravelActivateName || name == TravelActivateEventName) && object->Class && object->Class->GetName().find("FastTravel") != std::string::npos)
                    TheOnline->OnTravelAbility(object);
            }
            // Отдых у костра в сессии — только вместе (см. Online::InterceptRest)
            if (function && object && !Disabled && function->Name.ComparisonIndex == RestEventName && TheOnline &&
                GetCurrentThreadId() == GameThreadId && TheOnline->InterceptRest(object, function, params))
                return;
            if (function && object && !Disabled && TheOnline && GetCurrentThreadId() == GameThreadId)
            {
                if ((function->Name.ComparisonIndex == DeathSelectionName || function->Name.ComparisonIndex == DeathLoadingName) &&
                    TheOnline->InterceptDeathSelection(object, function, params))
                    return;
                if (function->Name.ComparisonIndex == DeathEffectEndName && TheOnline->InterceptDeathEffect(object)) return;
                if (function->Name.ComparisonIndex == DeathStartedName) TheOnline->OnCharacterDeathStarted(object);
                int32_t name = function->Name.ComparisonIndex;
                if ((name == PlayerDeathName || name == HandleDeaggroName || name == OnDeaggroName) && TheOnline->IsHostControlledEnemy(object))
                    return;
                // Разведка захватов (08.11): враги не хватают фантома — доходит ли способность захвата до него и где обрывается
                if (object->Class)
                {
                    static std::map<UClass*, bool> grabClasses;
                    static std::map<std::pair<UClass*, UFunction*>, int> grabLogged;
                    auto it = grabClasses.find(object->Class);
                    if (it == grabClasses.end())
                    {
                        std::string className = object->Class->GetName();
                        it = grabClasses.emplace(object->Class, className.find("Grab") != std::string::npos || className.find("PairedAnim") != std::string::npos).first;
                    }
                    if (it->second && grabLogged[{ object->Class, function }]++ < 3)
                    {
                        UObject* owner = object->Outer;
                        std::string target = "?";
                        if (owner && owner->IsA(ASpartaAICharacter::StaticClass()))
                        {
                            AActor* current = static_cast<ASpartaAICharacter*>(owner)->CurrentTarget;
                            target = current ? current->Class->GetName() : "нет";
                        }
                        Log("захват: %s.%s, владелец %s, цель %s", object->Class->GetName().c_str(), function->GetName().c_str(),
                            owner ? owner->GetName().c_str() : "нет", target.c_str());
                    }
                }
                // Разведка: что вызывается у экранов смерти, пока свой персонаж погиб (выбор не перехватился 03.11)
                if (TheOnline->OwnDown() && object->Class)
                {
                    static std::map<UClass*, bool> deathUi;
                    static std::set<std::pair<UClass*, UFunction*>> logged;
                    auto it = deathUi.find(object->Class);
                    if (it == deathUi.end())
                        it = deathUi.emplace(object->Class, object->Class->GetName().find("Death") != std::string::npos).first;
                    if (it->second && logged.insert({ object->Class, function }).second)
                        Log("смерть: вызов %s.%s", object->Class->GetName().c_str(), function->GetName().c_str());
                }
            }
            if (object && !InTick && !Disabled && TheOnline && TheOnline->ReplayPending() && GetCurrentThreadId() == GameThreadId)
                TheOnline->TryReplay(object);
            if (Tracing && function && object && GetCurrentThreadId() == GameThreadId)
            {
                auto [it, added] = TraceCalls.try_emplace({ object->Class, function }, TraceEntry{ 0, 0 });
                if (added)
                {
                    it->second.first = Seconds();
                    it->second.cls = object->Class ? object->Class->GetName() : "?";
                    it->second.fn = function->GetFullName();
                }
                it->second.count++;
            }
            if (function && params && object && function->Name.ComparisonIndex == CueBurstName && TheOnline && !Disabled &&
                GetCurrentThreadId() == GameThreadId && TheOnline->BlockPhantomCue(object, *static_cast<AActor**>(params)))
                return;
            if (function && params && object && function->Name.ComparisonIndex == ReceivedNotifyName && TheOnline && !Disabled &&
                GetCurrentThreadId() == GameThreadId && TheOnline->BlockPhantomShake(object, *static_cast<USkeletalMeshComponent**>(params)))
                return;
            if (function && object && TheOnline && !Disabled && GetCurrentThreadId() == GameThreadId && EndPlayName >= 0 &&
                function->Name.ComparisonIndex == EndPlayName)
                TheOnline->NoteSpawnerEndPlay(object, params);
            if (function && object && TheOnline && !Disabled && !InTick && GetCurrentThreadId() == GameThreadId)
                TheOnline->NoteLeashCall(object, function);
            bool traced = function && object && TheOnline && !Disabled && GetCurrentThreadId() == GameThreadId && TheOnline->EnemyTraceActive();
            if (traced && function->Name.ComparisonIndex != ConditionCheckName) TheOnline->NoteEnemyTrace(object, function, params, -1);
            // Захваты: способность захвата и парная анимация у врага (до вызова — флаг проверки должен стоять до логики способности)
            if (function && object && TheOnline && !Disabled && GetCurrentThreadId() == GameThreadId &&
                (function->Name.ComparisonIndex == ActivateAbilityName || function->Name.ComparisonIndex == ActivateFromEventName))
                TheOnline->HostGrabCall(object, function, params, function->Name.ComparisonIndex == ActivateAbilityName);
            ProcessEventOrig(object, function, params);
            if (traced && params && function->Name.ComparisonIndex == ConditionCheckName)
                TheOnline->NoteEnemyTrace(object, function, params,
                    static_cast<Params::BTDecorator_BlueprintBase_PerformConditionCheckAI*>(params)->ReturnValue ? 1 : 0);
            if (function && params && object && TheOnline && !Disabled && GetCurrentThreadId() == GameThreadId &&
                ConditionCheckName >= 0 && function->Name.ComparisonIndex == ConditionCheckName)
                TheOnline->HostConditionChecked(object, params);

            // Разведка захватов (08.11): проверки ветки захвата у слизня и Гриши — что не проходит при цели-фантоме.
            // Проверки ветки идут по порядку до первой непрошедшей, поэтому вызов BTD_WithinRange значит, что откат и билет (нативные) уже прошли
            if (function && params && object && TheOnline && !Disabled && GetCurrentThreadId() == GameThreadId)
            {
                if (ConditionCheckName >= 0 && function->Name.ComparisonIndex == ConditionCheckName)
                {
                    auto* check = static_cast<Params::BTDecorator_BlueprintBase_PerformConditionCheckAI*>(params);
                    if (check->ControlledPawn && check->ControlledPawn->IsA(ASpartaAICharacter::StaticClass()))
                    {
                        std::string pawnClass = check->ControlledPawn->Class->GetName();
                        if (pawnClass.find("Slug") != std::string::npos || pawnClass.find("Grisha") != std::string::npos ||
                            pawnClass.find("TarredVestige") != std::string::npos)
                        {
                            static std::map<std::string, std::pair<int, int>> grabChecks;
                            static double lastGrabReport = 0;
                            AActor* target = static_cast<ASpartaAICharacter*>(check->ControlledPawn)->CurrentTarget;
                            std::string key = pawnClass + " / " + object->Class->GetName() + " / цель " + (target ? target->Class->GetName() : "нет");
                            auto& count = grabChecks[key];
                            (check->ReturnValue ? count.first : count.second)++;
                            double now = Seconds();
                            if (now - lastGrabReport >= 15.0)
                            {
                                lastGrabReport = now;
                                for (const auto& [name, c] : grabChecks)
                                    Log("захват, проверки: %s — прошла %d, не прошла %d", name.c_str(), c.first, c.second);
                                grabChecks.clear();
                            }
                        }
                    }
                }
            }
            // Автотест «aggro»: итог проверок дерева поведения и запуск способностей (имена заданы только в автотесте)
            if (function && object && TheOnline && !Disabled && GetCurrentThreadId() == GameThreadId &&
                (function->Name.ComparisonIndex == AggroDecoratorName || function->Name.ComparisonIndex == AggroAbilityName))
                TheOnline->AggroNoteCall(object, function->Name.ComparisonIndex == AggroDecoratorName, params);
            if (function && params && object && function->Name.ComparisonIndex == CueBurstName && TheOnline && !Disabled &&
                GetCurrentThreadId() == GameThreadId)
                TheOnline->OnCueBurst(object, *static_cast<AActor**>(params));  // первый параметр OnBurst — цель
            if (function && params && object && function->Name.ComparisonIndex == CueHandleName && TheOnline && !Disabled &&
                GetCurrentThreadId() == GameThreadId)
                TheOnline->OnCueEvent(object, params);

            if (function && params && object && function->Name.ComparisonIndex == SpawnerOverlapName && TheOnline && !Disabled &&
                GetCurrentThreadId() == GameThreadId)
                TheOnline->OnSpawnerOverlap(object,
                    static_cast<Params::BP_Spawner_Proximity_C_BndEvt__BP_Spawner_Proximity_Sphere_K2Node_ComponentBoundEvent_1_ComponentBeginOverlapSignature__DelegateSignature*>(params)->OtherActor);

            // Наблюдение: камера строится вокруг фантома напарника
            if (function && params && function->Name.ComparisonIndex == CameraPivotName && TheOnline && !Disabled &&
                GetCurrentThreadId() == GameThreadId)
            {
                FVector pivot;
                if (TheOnline->SpectatePivot(pivot))
                    static_cast<Params::CameraState_Sparta_Master_C_GetCameraPivot*>(params)->ReturnValue.Translation = pivot;
            }

            if (CollectBegun && !Disabled && function && function->Name.ComparisonIndex == BeginPlayName && object &&
                GetCurrentThreadId() == GameThreadId && object->IsA(AActor::StaticClass()))
                BegunActors.emplace_back(static_cast<AActor*>(object), object->Index);
            if (TheOnline && !Disabled && function && function->Name.ComparisonIndex == BeginPlayName && object &&
                GetCurrentThreadId() == GameThreadId && object->IsA(AActor::StaticClass()))
                TheOnline->NoteActorNearPuppet(static_cast<AActor*>(object));

            // Тик — только в игровом потоке (ProcessEvent зовут и рабочие потоки анимации) и без повторного входа:
            // вызовы UFunction из тика сами проходят через ProcessEvent
            if (GetCurrentThreadId() == GameThreadId) Heartbeat.store(GetTickCount64(), std::memory_order_relaxed);
            if (InTick || Disabled || GetCurrentThreadId() != GameThreadId) return;
            double now = Seconds();
            if (now - LastTick < TickInterval) return;
            LastTick = now;
            InTick = true;
            GuardedTick(now);
            InTick = false;
        }
    }

    void Shutdown()
    {
        // Выгрузка DLL при выходе из игры: попрощаться, чтобы собеседники не ждали тишины. Steam к этому моменту может
        // быть уже выключен игрой — любые сбои глотаем
        if (!TheOnline) return;
        __try
        {
            TheOnline->Goodbye();
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    bool Init(uintptr_t imageBase, unsigned long gameThreadId, const std::string& configPath)
    {
        GameThreadId = gameThreadId;
        ConfigPath = configPath;
        QueryPerformanceFrequency(&Frequency);
        QueryPerformanceCounter(&StartCounter);
        if (!Cfg.Load(configPath)) Log("нет %s — настройки по умолчанию", configPath.c_str());
        HitHookMode = Cfg.GetInt("HitHook", 2);
        static const char* modes[] = { "выключен", "включён", "только поиск адреса" };
        Log("хук на удары: %s (HitHook=%d)", HitHookMode >= 0 && HitHookMode <= 2 ? modes[HitHookMode] : "?", HitHookMode);
        TheOnline = new Online();  // живёт до конца процесса: разрушать при выгрузке игры небезопасно
        SetHitHandlers([](const LocalHit& hit) { return TheOnline->FilterHit(hit); },
            [](const LocalHit& hit, const HitData& data, float before, float after) {
                TheOnline->OnLocalHit(hit, data, before, after);
            });

        void* target = reinterpret_cast<void*>(imageBase + Offsets::ProcessEvent);
        if (MH_CreateHook(target, &ProcessEventHook, reinterpret_cast<void**>(&ProcessEventOrig)) != MH_OK ||
            MH_EnableHook(target) != MH_OK)
        {
            Log("не удалось поставить хук на ProcessEvent");
            return false;
        }
        Log("хук на ProcessEvent поставлен, игровой поток %lu. Ctrl+F5 хост, Ctrl+F6 подключиться, Ctrl+F7 выйти, "
            "Ctrl+F8 статус, Ctrl+F9 к хосту, Ctrl+F3 враги рядом, Ctrl+F10 трассировка", gameThreadId);
        if (Cfg.GetInt("Watchdog", 1))
            if (HANDLE watchdog = CreateThread(nullptr, 0, WatchdogThread, nullptr, 0, nullptr)) CloseHandle(watchdog);
        return true;
    }
}
