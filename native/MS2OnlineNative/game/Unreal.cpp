#include "Unreal.h"
#include <windows.h>
#include <cmath>
#include <map>
#include <set>
#include <algorithm>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Sparta_classes.hpp"
#include "Sparta_parameters.hpp"
#include "AIModule_classes.hpp"
#include "AIModule_parameters.hpp"
#include "BPFL_Utility_parameters.hpp"
#include "Engine_parameters.hpp"
#include "GameplayAbilities_classes.hpp"
#include "GameplayAbilities_parameters.hpp"
#include "UMG_classes.hpp"
#include "UMG_parameters.hpp"
#include "WBP_Subtitle_Base_parameters.hpp"
#include "CameraStateFramework_classes.hpp"
#include "CameraStateFramework_parameters.hpp"
#include "BP_Spawner_parameters.hpp"
#include "BP_Spawner_classes.hpp"
#include "BP_SpawnerSessionSaveObject_classes.hpp"
#include "ABP_AI_Humanoid_classes.hpp"
#include "ABP_AI_Humanoid_parameters.hpp"
#include "EnhancedInput_classes.hpp"
#include "EnhancedInput_parameters.hpp"
#include "BPC_AttachableItems_classes.hpp"
#include "BPC_AttachableItems_parameters.hpp"
#include "BP_Attachable_Item_classes.hpp"
#include "BP_Attachable_Item_parameters.hpp"
#include "BPFL_Player_Equipment_classes.hpp"
#include "BPFL_Player_Equipment_parameters.hpp"
#include "WBP_MGT_MainScreen_classes.hpp"
#include "WBP_MGT_MainScreen_parameters.hpp"
#pragma warning(pop)
#include "../Log.h"

using namespace SDK;

namespace game
{
    namespace
    {
        std::set<std::string> FailedAssets;  // пути, которые не загрузились, — в лог по разу

        // Вызов UFunction по имени, как это делает SDK: флаг Native (0x400) на время вызова
        // Функция по «Класс.Имя» с памятью. Запомненный указатель проверяется при каждом вызове: класс блупринта игра может
        // выгрузить и загрузить заново (сброс мира после общей смерти, переподключение) — его функции тогда новые объекты, а
        // старый указатель смотрит в освобождённую память. Так падала доделка отравления на фантоме (GC_State_Poison_C.SpawnVFX:
        // первые вызовы проходили, после перезагрузки мира — исключение; 13.11 и 15.11). Годен, если объект функции жив и её
        // класс-владелец есть в цепочке классов объекта
        UFunction* FindFunctionCached(UObject* object, const char* className, const char* functionName)
        {
            struct Entry
            {
                UFunction* function = nullptr;
                int32_t index = 0;
            };
            static std::map<std::string, Entry> functions;
            Entry& entry = functions[std::string(className) + "." + functionName];
            if (entry.function && IsAlive(entry.function, entry.index) && entry.function->Outer &&
                object->IsA(static_cast<UClass*>(entry.function->Outer)))
                return entry.function;
            entry.function = object->Class->GetFunction(className, functionName);
            entry.index = entry.function ? entry.function->Index : 0;
            return entry.function;
        }

        void Call(UObject* object, const char* className, const char* functionName, void* params)
        {
            UFunction* function = FindFunctionCached(object, className, functionName);
            if (!function)
            {
                Log("не найдена функция %s.%s", className, functionName);
                return;
            }
            auto flags = function->FunctionFlags;
            function->FunctionFlags |= static_cast<EFunctionFlags>(0x400);
            object->ProcessEvent(function, params);
            function->FunctionFlags = flags;
        }
    }

    UClass* BlueprintClass(const char* name)
    {
        struct Entry
        {
            UClass* cls = nullptr;
            int32_t index = 0;
            ULONGLONG tried = 0;
        };
        static std::map<std::string, Entry> classes;
        Entry& entry = classes[name];
        if (entry.cls && IsAlive(entry.cls, entry.index) && entry.cls->IsA(UClass::StaticClass())) return entry.cls;
        entry.cls = nullptr;
        ULONGLONG nowMs = GetTickCount64();
        if (entry.tried && nowMs - entry.tried < 500) return nullptr;  // поиск — перебор всех объектов
        entry.tried = nowMs;
        UClass* found = UObject::FindClassFast(name);
        if (found && IsAlive(found, found->Index))
        {
            entry.cls = found;
            entry.index = found->Index;
        }
        return entry.cls;
    }

    // Живой объект класса (не образец и не шаблон) — перебор всех объектов, звать разово
    UObject* FindLiveObject(const char* className)
    {
        UClass* cls = UObject::FindClassFast(className);
        if (!cls) return nullptr;
        for (int i = 0; i < UObject::GObjects->Num(); i++)
        {
            UObject* object = UObject::GObjects->GetByIndex(i);
            if (object && object->Class == cls && !object->IsDefaultObject() && object->Outer && !object->Outer->IsA(UClass::StaticClass()))
                return object;
        }
        return nullptr;
    }

    bool OpenLoadGameMenu()
    {
        // Как кнопка «Загрузить игру»: WBP_MGT_MainScreen.HandleConfirmation(WBP_NBMM_Load) (то же делает Lua после кнопок кооп-меню)
        auto* screen = static_cast<UWBP_MGT_MainScreen_C*>(FindLiveObject("WBP_MGT_MainScreen_C"));
        UFunction* function = screen ? screen->Class->GetFunction("WBP_MGT_MainScreen_C", "HandleConfirmation") : nullptr;
        if (!function || !screen->WBP_NBMM_Load) return false;
        Params::WBP_MGT_MainScreen_C_HandleConfirmation params{};
        params.Widget = reinterpret_cast<UWidget*>(screen->WBP_NBMM_Load);
        screen->ProcessEvent(function, &params);
        return true;
    }

    UObject* FindMainMenu()
    {
        UClass* cls = UObject::FindClassFast("WBP_MainMenu_C");
        if (!cls) return nullptr;
        for (int i = 0; i < UObject::GObjects->Num(); i++)
        {
            UObject* object = UObject::GObjects->GetByIndex(i);
            // Образцы класса и шаблоны лежат внутри пакета, настоящий виджет — внутри мира или GameInstance
            if (object && object->Class == cls && !object->IsDefaultObject() && object->Outer && !object->Outer->IsA(UClass::StaticClass()))
                return object;
        }
        return nullptr;
    }

    UObject* BlackboardActor(APawn* enemy, const char* key)
    {
        if (!enemy->Controller || !enemy->Controller->IsA(AAIController::StaticClass())) return nullptr;
        UBlackboardComponent* blackboard = static_cast<AAIController*>(enemy->Controller)->Blackboard;
        if (!blackboard) return nullptr;
        static std::map<std::string, FName> names;
        auto it = names.find(key);
        if (it == names.end())
        {
            std::wstring wide(key, key + strlen(key));
            it = names.emplace(key, UKismetStringLibrary::Conv_StringToName(FString(wide.c_str()))).first;
        }
        Params::BlackboardComponent_GetValueAsObject params{};
        params.KeyName = it->second;
        Call(blackboard, "BlackboardComponent", "GetValueAsObject", &params);
        return params.ReturnValue;
    }

    namespace
    {
        // Объект по указателю, если это живой узел дерева; указатель мог быть не указателем — поэтому __try
        UObject* ValidBTNode(const uint8_t* where, UClass* nodeClass)
        {
            __try
            {
                UObject* object = *reinterpret_cast<UObject* const*>(where);
                if (!object || UObject::GObjects->GetByIndex(object->Index) != object) return nullptr;
                return object->IsA(nodeClass) ? object : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }
    }

    std::string ActiveBTTask(APawn* enemy)
    {
        if (!enemy->Controller || !enemy->Controller->IsA(AAIController::StaticClass())) return "нет контроллера";
        UBrainComponent* brain = static_cast<AAIController*>(enemy->Controller)->BrainComponent;
        if (!brain || !brain->IsA(UBehaviorTreeComponent::StaticClass())) return "нет дерева";
        // Pad_110 в SDK: TArray<FBehaviorTreeInstance> InstanceStack, в начале элемента RootNode и ActiveNode.
        // Размер элемента в SDK не описан — подбираем шаг, при котором на месте ActiveNode верхнего экземпляра лежит узел
        struct RawArray
        {
            const uint8_t* data;
            int32_t num, max;
        };
        const RawArray stack = *reinterpret_cast<const RawArray*>(reinterpret_cast<const uint8_t*>(brain) + 0x110);
        if (!stack.data || stack.num <= 0 || stack.num > 16) return "нет экземпляра";
        UClass* nodeClass = UBTNode::StaticClass();
        if (stack.num == 1)
        {
            UObject* node = ValidBTNode(stack.data + 8, nodeClass);
            return node ? node->GetName() : "нет активной";
        }
        for (size_t stride = 0x40; stride <= 0xC0; stride += 8)
        {
            if (!ValidBTNode(stack.data + stride * (stack.num - 1), nodeClass)) continue;  // RootNode верхнего
            UObject* node = ValidBTNode(stack.data + stride * (stack.num - 1) + 8, nodeClass);
            return node ? node->GetName() : "нет активной";
        }
        return "шаг не найден";
    }

    uint8_t EnemyMoveStatus(APawn* enemy)
    {
        if (!enemy->Controller || !enemy->Controller->IsA(AAIController::StaticClass())) return 255;
        Params::AIController_GetMoveStatus params{};
        Call(enemy->Controller, "AIController", "GetMoveStatus", &params);
        return static_cast<uint8_t>(params.ReturnValue);
    }

    namespace
    {
        UBPC_AttachableItems_C* AttachableComponent(AActor* owner)
        {
            UClass* cls = UBPC_AttachableItems_C::StaticClass();  // класс блупринта: его может ещё не быть
            return cls ? static_cast<UBPC_AttachableItems_C*>(owner->GetComponentByClass(cls)) : nullptr;
        }
    }

    std::vector<AttachableSlot> ReadAttachables(AActor* owner)
    {
        std::vector<AttachableSlot> slots;
        UBPC_AttachableItems_C* component = owner ? AttachableComponent(owner) : nullptr;
        if (!component) return slots;
        auto read = [&](auto& map, bool mask) {
            for (auto& entry : map)
            {
                ABP_Attachable_Item_C* item = entry.Value();
                if (!item) continue;
                AttachableSlot slot;
                slot.mask = mask;
                slot.category = static_cast<uint8_t>(entry.Key());
                slot.cls = item->Class;
                slot.visible = !item->bHidden && item->bRootVisibility && item->bMeshVisibility;
                slots.push_back(slot);
            }
        };
        read(component->ActiveClothing, false);
        read(component->ActiveMasks, true);
        return slots;
    }

    void SetAttachable(AActor* owner, bool mask, uint8_t category, UClass* cls)
    {
        UBPC_AttachableItems_C* component = AttachableComponent(owner);
        if (!component) return;
        auto attachable = static_cast<EAttachableCategory>(category);
        if (mask)
        {
            if (cls)
            {
                Params::BPC_AttachableItems_C_AddMask params{};
                params.ActorClass = cls;
                params.AttachableCategory = attachable;
                Call(component, "BPC_AttachableItems_C", "AddMask", &params);
            }
            else
            {
                Params::BPC_AttachableItems_C_RemoveMask params{};
                params.AttachableCategory = attachable;
                Call(component, "BPC_AttachableItems_C", "RemoveMask", &params);
            }
            return;
        }
        if (cls)
        {
            Params::BPC_AttachableItems_C_AddClothing params{};
            params.ActorClass = cls;
            params.AttachableCategory = attachable;
            Call(component, "BPC_AttachableItems_C", "AddClothing", &params);
        }
        else
        {
            Params::BPC_AttachableItems_C_RemoveClothing params{};
            params.AttachableCategory = attachable;
            Call(component, "BPC_AttachableItems_C", "RemoveClothing", &params);
        }
    }

    void SetAttachableVisible(AActor* owner, bool mask, uint8_t category, bool visible)
    {
        UBPC_AttachableItems_C* component = AttachableComponent(owner);
        if (!component) return;
        auto attachable = static_cast<EAttachableCategory>(category);
        // Не ChangeClothingVisibility: она трогает только DefaultSceneRoot. Предмет сам решает видимость в HandleState — по
        // состоянию локального игрока (IsInShell), а не владельца; поэтому на фантоме значение отправителя ставим напрямую
        auto apply = [&](auto& map) {
            for (auto& entry : map)
            {
                ABP_Attachable_Item_C* item = entry.Value();
                if (!item || entry.Key() != attachable) continue;
                Params::BP_Attachable_Item_C_UpdateMeshVisibility meshParams{};
                meshParams.NewValue = visible;
                Call(item, "BP_Attachable_Item_C", "UpdateMeshVisibility", &meshParams);
                Params::BP_Attachable_Item_C_UpdateRootVisibility rootParams{};
                rootParams.NewValue = visible;
                Call(item, "BP_Attachable_Item_C", "UpdateRootVisibility", &rootParams);
            }
        };
        if (mask) apply(component->ActiveMasks);
        else apply(component->ActiveClothing);
    }

    void ApplyTestClothing(APawn* pawn)
    {
        UObject* library = UBPFL_Player_Equipment_C::GetDefaultObj();
        if (!library)
        {
            Log("автотест: нет BPFL_Player_Equipment");
            return;
        }
        auto wear = [&](auto& objects, bool mask, const char* what) {
            UClass* first = nullptr;
            for (auto& entry : objects)
            {
                Log("автотест: %s %s → %s", what, entry.Key().TagName.ToString().c_str(), entry.Value() ? entry.Value()->GetName().c_str() : "нет");
                if (!first) first = entry.Value();
            }
            if (!first) return;
            // Категория записана в образце предмета
            auto category = static_cast<uint8_t>(static_cast<ABP_Attachable_Item_C*>(first->ClassDefaultObject)->Category);
            SetAttachable(pawn, mask, category, first);
            Log("автотест: надето %s, категория %d", first->GetName().c_str(), category);
        };
        Params::BPFL_Player_Equipment_C_GetClothingObjects clothing{};
        clothing.__WorldContext = pawn;
        Call(library, "BPFL_Player_Equipment_C", "GetClothingObjects", &clothing);
        wear(clothing.ReturnValue, false, "одежда");
        Params::BPFL_Player_Equipment_C_GetMaskObjects masks{};
        masks.__WorldContext = pawn;
        Call(library, "BPFL_Player_Equipment_C", "GetMaskObjects", &masks);
        wear(masks.ReturnValue, true, "маска");
    }

    void ApplyTestSkin(APawn* pawn)
    {
        auto* character = static_cast<ASpartaCharacter*>(pawn);
        USkeletalMeshComponent* mesh = character->Mesh;
        USpartaCharacterData* data = character->CharacterData;
        if (!mesh) return;
        Log("автотест: скины в данных персонажа %s: %d", data ? data->GetName().c_str() : "нет", data ? data->SkinMaterialsMap.Num() : 0);
        if (data)
        {
            for (auto& entry : data->SkinMaterialsMap)
            {
                auto& materials = entry.Value().Default;
                Log("автотест: скин %s, материалов %d", entry.Key().TagName.ToString().c_str(), materials.Num());
                if (materials.Num() == 0) continue;
                for (int i = 0; i < materials.Num() && i < mesh->GetNumMaterials(); i++)
                    if (materials[i]) mesh->SetMaterial(i, materials[i]);
                Log("автотест: скин надет, слот 0 — %s", mesh->GetMaterial(0) ? mesh->GetMaterial(0)->GetName().c_str() : "нет");
                return;
            }
        }
        if (mesh->GetNumMaterials() < 2) return;
        UMaterialInterface* first = mesh->GetMaterial(0);
        UMaterialInterface* second = mesh->GetMaterial(1);
        mesh->SetMaterial(0, second);
        mesh->SetMaterial(1, first);
        Log("автотест: скинов нет, слоты 0 и 1 поменяны: %s, %s", second ? second->GetName().c_str() : "нет", first ? first->GetName().c_str() : "нет");
    }

    void LoadSlotFromMainMenu(UObject* menu, int slot)
    {
        struct { int32_t activeSlot; } params{ slot };
        Call(menu, "WBP_MainMenu_C", "LoadGame", &params);
    }

    bool SetAvailableTickets(UObject* context, AActor* target, const std::string& tag, int count)
    {
        auto* tickets = static_cast<UTicketSubsystem*>(USubsystemBlueprintLibrary::GetWorldSubsystem(context, UTicketSubsystem::StaticClass()));
        if (!tickets) return false;
        for (auto& entry : tickets->TicketData)
        {
            if (entry.Key() != target) continue;
            for (auto& ticket : entry.Value().AvailableTickets)
            {
                if (ticket.Key().TagName.ToString() != tag) continue;
                ticket.Value() = count;
                return true;
            }
        }
        return false;
    }

    void ContinueFromMainMenu(UObject* menu)
    {
        Call(menu, "WBP_MainMenu_C", "ContinueGame", nullptr);
    }

    bool InjectPress(APawn* pawn, const std::string& actionPath)
    {
        static UFunction* function = nullptr;
        if (!function)
            if (UClass* cls = UObject::FindClassFast("EnhancedInputSubsystemInterface"))
                function = cls->GetFunction("EnhancedInputSubsystemInterface", "InjectInputForAction");
        ULocalPlayerSubsystem* subsystem = pawn->Controller
            ? USubsystemBlueprintLibrary::GetLocalPlayerSubsystem(pawn->Controller, UEnhancedInputLocalPlayerSubsystem::StaticClass())
            : nullptr;
        UObject* action = LoadAsset(actionPath);
        if (!function || !subsystem || !action)
        {
            Log("нажатие %s: функция %d, подсистема %d, действие %d", actionPath.c_str(), function != nullptr, subsystem != nullptr, action != nullptr);
            return false;
        }
        Params::EnhancedInputSubsystemInterface_InjectInputForAction params{};
        params.Action = static_cast<const UInputAction*>(action);
        // FInputActionValue: FVector Value, EInputActionValueType (0 — Boolean)
        *reinterpret_cast<double*>(&params.RawValue) = 1.0;
        auto flags = function->FunctionFlags;
        function->FunctionFlags |= static_cast<EFunctionFlags>(0x400);
        subsystem->ProcessEvent(function, &params);
        function->FunctionFlags = flags;
        return true;
    }

    void DriveCharacter(ACharacter* actor, const Snapshot& s, double lastPos[3], bool& havePos)
    {
        constexpr double TeleportJump = 500.0;  // см за кадр — дальше считаем скачком (телепорт, возрождение)
        constexpr double MovingSpeed = 10.0;    // см/с: медленнее — стоит на месте
        FVector location{ s.pos[0], s.pos[1], s.pos[2] };
        FRotator rotation{ 0.0, s.yaw, 0.0 };
        // «Телепорт» — только для больших скачков: для истории движения (motion matching) это разрыв
        double dx = s.pos[0] - lastPos[0], dy = s.pos[1] - lastPos[1], dz = s.pos[2] - lastPos[2];
        bool jump = !havePos || dx * dx + dy * dy + dz * dz > TeleportJump * TeleportJump;
        actor->K2_SetActorLocationAndRotation(location, rotation, false, nullptr, jump);
        for (int k = 0; k < 3; k++) lastPos[k] = s.pos[k];
        havePos = true;

        // Ускорение — присланное от ввода игрока (отпустил стик — ноль при ещё ненулевой скорости: анимация остановки),
        // у врагов — по направлению скорости, длиной MaxAcceleration (шаги)
        if (UCharacterMovementComponent* movement = actor->CharacterMovement)
        {
            FVector velocity{ s.vel[0], s.vel[1], s.vel[2] };
            movement->Velocity = velocity;
            double speed = sqrt(velocity.X * velocity.X + velocity.Y * velocity.Y);
            if (s.hasAccel)
            {
                movement->Acceleration = FVector{ s.accel[0], s.accel[1], 0.0 };
            }
            else if (speed > MovingSpeed)
            {
                double scale = movement->MaxAcceleration / speed;
                movement->Acceleration = FVector{ velocity.X * scale, velocity.Y * scale, 0.0 };
            }
            else
            {
                movement->Acceleration = FVector{};
            }
        }
    }

    void SetMovementDriven(ACharacter* actor, bool driven)
    {
        UCharacterMovementComponent* movement = actor->CharacterMovement;
        if (!movement) return;
        if (driven) movement->SetMovementMode(EMovementMode::MOVE_Walking, 0);
        movement->SetComponentTickEnabled(!driven);
    }

    void ApplyMontageEvent(ACharacter* actor, const MontageEvent& event)
    {
        constexpr float BlendOut = 0.2f;
        UAnimInstance* anim = actor->Mesh ? actor->Mesh->GetAnimInstance() : nullptr;
        if (!anim) return;
        if (!event.play)
        {
            anim->Montage_Stop(BlendOut, nullptr);  // nullptr — все активные монтажи
            return;
        }
        UObject* montage = LoadAsset(event.path);
        if (!montage || !montage->IsA(UAnimMontage::StaticClass())) return;
        anim->Montage_Play(static_cast<UAnimMontage*>(montage), event.rate, EMontagePlayReturnType::MontageLength,
            event.position, true);
    }

    std::vector<ASpartaWeapon*> AllWeapons(UWeaponsComponent* weapons)
    {
        // Массив результата выделяет движок, а TArray из SDK его не освобождает — звать редко
        Params::WeaponsComponent_GetAllWeapons params{};
        Call(weapons, "WeaponsComponent", "GetAllWeapons", &params);
        std::vector<ASpartaWeapon*> result;
        for (int i = 0; i < params.ReturnValue.Num(); i++)
            if (params.ReturnValue[i]) result.push_back(params.ReturnValue[i]);
        return result;
    }

    bool WeaponIsInHand(ASpartaWeapon* weapon)
    {
        Params::SpartaWeapon_IsInHand params{};
        Call(weapon, "SpartaWeapon", "IsInHand", &params);
        return params.ReturnValue;
    }

    bool WeaponIsHidden(ASpartaWeapon* weapon)
    {
        Params::SpartaWeapon_IsWeaponHidden params{};
        Call(weapon, "SpartaWeapon", "IsWeaponHidden", &params);
        return params.ReturnValue;
    }

    namespace
    {
        FName MakeName(const std::string& text)
        {
            static std::map<std::string, FName> names;
            auto it = names.find(text);
            if (it != names.end()) return it->second;
            std::wstring wide(text.begin(), text.end());  // имена сокетов — ASCII
            return names[text] = UKismetStringLibrary::Conv_StringToName(FString(wide.c_str()));
        }
    }

    void WeaponPutInHand(ASpartaWeapon* weapon, const std::string& socket)
    {
        Params::SpartaWeapon_PutInHand params{};
        params.Socket = MakeName(socket);
        Call(weapon, "SpartaWeapon", "PutInHand", &params);
    }

    void WeaponStow(ASpartaWeapon* weapon, const std::string& socket)
    {
        Params::SpartaWeapon_Stow params{};
        params.Socket = MakeName(socket);
        Call(weapon, "SpartaWeapon", "Stow", &params);
    }

    void WeaponHide(ASpartaWeapon* weapon, bool hide)
    {
        Params::SpartaWeapon_HideWeapon params{};
        params.bHide = hide;
        Call(weapon, "SpartaWeapon", "HideWeapon", &params);
    }

    namespace
    {
        UBrainComponent* Brain(APawn* pawn)
        {
            AController* controller = pawn ? pawn->Controller : nullptr;
            if (!controller || !controller->IsA(AAIController::StaticClass())) return nullptr;
            return static_cast<AAIController*>(controller)->BrainComponent;
        }
    }

    bool StopAI(APawn* pawn)
    {
        UBrainComponent* brain = Brain(pawn);
        if (!brain) return false;
        Params::BrainComponent_StopLogic params{};
        params.Reason = FString(L"MS2Online: управляет хост");
        Call(brain, "BrainComponent", "StopLogic", &params);
        return true;
    }

    void RestartAI(APawn* pawn)
    {
        if (UBrainComponent* brain = Brain(pawn)) Call(brain, "BrainComponent", "RestartLogic", nullptr);
    }

    void CalculatePayloadDamage(UObject* payload, UObject* sourceAsc, AActor* causer, float& damage, float& poise,
        float& breakDamage)
    {
        auto* asc = static_cast<UAbilitySystemComponent*>(sourceAsc);
        Params::SpartaHitPayload_CalculateDamage d{ asc, causer };
        Call(payload, "SpartaHitPayload", "CalculateDamage", &d);
        Params::SpartaHitPayload_CalculatePoiseDamage p{ asc, causer };
        Call(payload, "SpartaHitPayload", "CalculatePoiseDamage", &p);
        Params::SpartaHitPayload_CalculateBreakDamage b{ asc, causer };
        Call(payload, "SpartaHitPayload", "CalculateBreakDamage", &b);
        damage = d.ReturnValue;
        poise = p.ReturnValue;
        breakDamage = b.ReturnValue;
    }

    float Health(USpartaHealthComponent* health)
    {
        Params::SpartaHealthComponent_GetHealth params{};
        Call(health, "SpartaHealthComponent", "GetHealth", &params);
        return params.ReturnValue;
    }

    float MaxHealth(USpartaHealthComponent* health)
    {
        Params::SpartaHealthComponent_GetMaxHealth params{};
        Call(health, "SpartaHealthComponent", "GetMaxHealth", &params);
        return params.ReturnValue;
    }

    uint8_t DeathState(USpartaHealthComponent* health)
    {
        Params::SpartaHealthComponent_GetDeathState params{};
        Call(health, "SpartaHealthComponent", "GetDeathState", &params);
        return static_cast<uint8_t>(params.ReturnValue);
    }

    void SetHealth(USpartaHealthComponent* health, float value)
    {
        USpartaHealthSet* set = health->HealthSet;
        if (!set) return;
        set->Health.BaseValue = value;
        set->Health.CurrentValue = value;
    }

    float MaxHealthValue(USpartaHealthComponent* health)
    {
        USpartaHealthSet* set = health->HealthSet;
        return set ? set->MaxHealth.CurrentValue : 0.0f;
    }

    void ScaleMaxHealth(USpartaHealthComponent* health, float factor)
    {
        USpartaHealthSet* set = health->HealthSet;
        if (!set || factor <= 0.0f) return;
        // Базу и текущее — вместе: GameplayEffect пересчитывает текущее от базы, иначе прибавка пропала бы
        set->MaxHealth.BaseValue *= factor;
        set->MaxHealth.CurrentValue *= factor;
        set->Health.BaseValue *= factor;
        set->Health.CurrentValue *= factor;
    }

    bool AddAvailableTickets(UObject* context, AActor* target, const std::string& tag, int delta)
    {
        auto* tickets = static_cast<UTicketSubsystem*>(USubsystemBlueprintLibrary::GetWorldSubsystem(context, UTicketSubsystem::StaticClass()));
        if (!tickets) return false;
        for (auto& entry : tickets->TicketData)
        {
            if (entry.Key() != target) continue;
            for (auto& ticket : entry.Value().AvailableTickets)
            {
                if (ticket.Key().TagName.ToString() != tag) continue;
                ticket.Value() += delta;
                return true;
            }
        }
        return false;
    }

    void SetMaxHealthValue(USpartaHealthComponent* health, float value)
    {
        USpartaHealthSet* set = health->HealthSet;
        if (!set) return;
        set->MaxHealth.BaseValue = value;
        set->MaxHealth.CurrentValue = value;
    }

    void SendGameplayEvent(AActor* actor, const std::string& tag)
    {
        Params::AbilitySystemBlueprintLibrary_SendGameplayEventToActor params{};
        params.Actor = actor;
        params.EventTag.TagName = MakeName(tag);
        Call(UAbilitySystemBlueprintLibrary::GetDefaultObj(), "AbilitySystemBlueprintLibrary", "SendGameplayEventToActor",
            &params);
    }

    void SendHitEvent(AActor* actor, const std::string& tag, AActor* instigator, UObject* payload)
    {
        Params::AbilitySystemBlueprintLibrary_SendGameplayEventToActor params{};
        params.Actor = actor;
        params.EventTag.TagName = MakeName(tag);
        params.Payload.EventTag = params.EventTag;
        params.Payload.Instigator = instigator;
        params.Payload.Target = actor;
        params.Payload.OptionalObject = payload;
        Call(UAbilitySystemBlueprintLibrary::GetDefaultObj(), "AbilitySystemBlueprintLibrary", "SendGameplayEventToActor",
            &params);
    }

    void SendDeathEvent(AActor* actor)
    {
        SendGameplayEvent(actor, "Event.Death");
    }

    void ShowScreenMessage(APawn* context, const std::string& text)
    {
        static UObject* widget = nullptr;
        static int32_t widgetIndex = 0;
        bool alive = widget && IsAlive(widget, widgetIndex);
        if (text.empty())
        {
            if (alive) Call(widget, "Widget", "RemoveFromParent", nullptr);
            widget = nullptr;
            return;
        }
        if (!alive)
        {
            widget = nullptr;
            APlayerController* controller = context && context->Controller && context->Controller->IsA(APlayerController::StaticClass())
                ? static_cast<APlayerController*>(context->Controller) : nullptr;
            UObject* cls = LoadAsset("/Game/Sparta/UI/Subtitles/WBP_Subtitle_Base.WBP_Subtitle_Base_C");
            if (!controller || !cls || !cls->IsA(UClass::StaticClass()))
            {
                Log("подсказка на экране: нет %s", controller ? "класса WBP_Subtitle_Base" : "контроллера игрока");
                return;
            }
            Params::WidgetBlueprintLibrary_Create create{};
            create.WorldContextObject = controller;
            create.WidgetType = static_cast<UClass*>(cls);
            create.OwningPlayer = controller;
            Call(UWidgetBlueprintLibrary::GetDefaultObj(), "WidgetBlueprintLibrary", "Create", &create);
            if (!create.ReturnValue) return;
            widget = create.ReturnValue;
            widgetIndex = widget->Index;
            Params::UserWidget_AddToViewport add{};
            // Ниже слоя интерфейса игры (меню паузы, инвентарь, карта — внутри него): 50 рисовалось поверх меню (20.11)
            add.ZOrder = -1;
            Call(widget, "UserWidget", "AddToViewport", &add);
            // Мельче, у нижнего края по центру: надпись наблюдения на 2K не помещалась (15.11)
            Params::Widget_SetRenderTransformPivot pivot{};
            pivot.Pivot = FVector2D{ 0.5, 1.0 };
            Call(widget, "Widget", "SetRenderTransformPivot", &pivot);
            Params::Widget_SetRenderScale scale{};
            scale.Scale = FVector2D{ 0.75, 0.75 };
            Call(widget, "Widget", "SetRenderScale", &scale);
        }
        std::wstring wide(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), static_cast<int>(wide.size()));
        Params::WBP_Subtitle_Base_C_ToggleSubtitle toggle{};
        toggle.bIsVisible = true;
        toggle.SubtitleText = UKismetTextLibrary::Conv_StringToText(FString(wide.c_str()));
        Call(widget, "WBP_Subtitle_Base_C", "ToggleSubtitle", &toggle);
    }

    void RightStick(APlayerController* controller, float& x, float& y)
    {
        x = y = 0.0f;
        if (controller) controller->GetInputAnalogStickState(EControllerAnalogStick::CAS_RightStick, &x, &y);
    }

    bool InputKeyDown(APlayerController* controller, const char* key)
    {
        if (!controller) return false;
        FKey k{};  // подробности клавиши движок найдёт сам по имени
        k.KeyName = MakeName(key);
        return controller->IsInputKeyDown(k);
    }

    float WorldDeltaSeconds(UObject* context)
    {
        return context ? UGameplayStatics::GetWorldDeltaSeconds(context) : 0.0f;
    }

    void ReleaseLockOn(APawn* own, AActor* target)
    {
        if (!own || !own->IsA(ASpartaPlayerCharacter::StaticClass())) return;
        USpartaTargetLockComponent* lock = static_cast<ASpartaPlayerCharacter*>(own)->LockOnComponent;
        if (!lock || !lock->LockedTarget || (target && lock->LockedTarget != target)) return;
        Params::SpartaTargetLockComponent_ToggleTargetLock toggle{};
        Call(lock, "SpartaTargetLockComponent", "ToggleTargetLock", &toggle);
        if (!lock->LockedTarget) return;
        Params::SpartaTargetLockComponent_TargetSpecificCharacter clear{};
        Call(lock, "SpartaTargetLockComponent", "TargetSpecificCharacter", &clear);
    }

    void MarkDying(USpartaHealthComponent* health)
    {
        Call(health, "SpartaHealthComponent", "StartDeath", nullptr);
    }

    int RemoveUndergroundEffects(AActor* actor)
    {
        Params::AbilitySystemBlueprintLibrary_GetAbilitySystemComponent find{};
        find.Actor = actor;
        Call(UAbilitySystemBlueprintLibrary::GetDefaultObj(), "AbilitySystemBlueprintLibrary", "GetAbilitySystemComponent", &find);
        if (!find.ReturnValue) return 0;
        int removed = 0;
        for (const char* name : { "GameplayEffect.Immunity.Damage", "GameplayEffect.Immunity.HitReaction", "AI.State.Invisible" })
        {
            FGameplayTag tag{};
            SetGameplayTag(tag, name);
            Params::AbilitySystemComponent_RemoveActiveEffectsWithTags params{};
            // Контейнер на один тег: только на время вызова, память его массива не наша
            struct RawArray { FGameplayTag* data; int32 count; int32 capacity; };
            auto& tags = *reinterpret_cast<RawArray*>(&params.Tags.GameplayTags);
            tags = { &tag, 1, 1 };
            Call(find.ReturnValue, "AbilitySystemComponent", "RemoveActiveEffectsWithTags", &params);
            removed += params.ReturnValue;
            tags = { nullptr, 0, 0 };
        }
        return removed;
    }

    void SpawnerActivateEnemies(UObject* spawner)
    {
        Call(spawner, "BP_Spawner_C", "ActivateEnemyMovement", nullptr);
    }

    bool SpawnerCanSpawn(UObject* spawner)
    {
        Params::BP_Spawner_C_CanSpawnEnemy can{};
        Call(spawner, "BP_Spawner_C", "CanSpawnEnemy", &can);
        return can.ReturnValue;
    }

    void TriggerSpawner(UObject* spawner, bool allowDefer)
    {
        Params::BP_Spawner_C_CustomSpawnMe params{};
        params.AllowDefer = allowDefer;
        Call(spawner, "BP_Spawner_C", "CustomSpawnMe", &params);
    }

    // Враг атакует, только получив «билет» на цель (BTDecorator_TakeTicket, UTicketSubsystem::TicketData по персонажам).
    // Фантом создан не как обычный персонаж: проверяем, есть ли он там, и сколько билетов свободно у каждой цели
    void CheckTickets(UObject* context, const std::vector<AActor*>& targets)
    {
        auto* tickets = static_cast<UTicketSubsystem*>(USubsystemBlueprintLibrary::GetWorldSubsystem(context, UTicketSubsystem::StaticClass()));
        if (!tickets)
        {
            Log("билеты: подсистемы нет");
            return;
        }
        for (AActor* target : targets)
        {
            if (!target->IsA(ASpartaCharacter::StaticClass())) continue;
            std::string text;
            bool found = false;
            for (auto& entry : tickets->TicketData)
            {
                if (entry.Key() != target) continue;
                found = true;
                for (auto& ticket : entry.Value().AvailableTickets)
                    text += " " + ticket.Key().TagName.ToString() + "=" + std::to_string(ticket.Value());
            }
            Log("билеты %s: %s", target->Class->GetName().c_str(), found ? text.c_str() : "нет в списке — добавляю");
            if (found) continue;
            Params::TicketSubsystem_OnCharacterAddedToWorld params{};
            params.Character = static_cast<ASpartaCharacter*>(target);
            Call(tickets, "TicketSubsystem", "OnCharacterAddedToWorld", &params);
        }
    }

    void SetEnemyTargetOverride(ASpartaAICharacter* enemy, AActor* target, float seconds)
    {
        if (!enemy->Controller || !enemy->Controller->IsA(ASpartaAIController::StaticClass())) return;
        UTargetSelectionComponent* selection = static_cast<ASpartaAIController*>(enemy->Controller)->TargetSelectionComponent;
        if (!selection) return;
        Params::TargetSelectionComponent_SetTargetOverride params{};
        params.NewTarget = target;
        params.OverrideTime = seconds;
        Call(selection, "TargetSelectionComponent", "SetTargetOverride", &params);
    }

    // Бюджет анимации движка (плагин AnimationBudgetAllocator; меш врага — USkeletalMeshComponentBudgeted): компонентам
    // вне экрана сверх небольшого числа он выключает тик. У хоста враги рядом с далёким гостем вне экрана — их монтажи
    // стояли на 0.00 и обрывались (атаки слизня, ComeUp у HeadTree; автотест far 11.11). false — движок тикает все меши
    bool SetAnimationBudgetEnabled(UObject* context, bool enabled)
    {
        UClass* library = UObject::FindClassFast("AnimationBudgetBlueprintLibrary");
        if (!context || !library || !library->ClassDefaultObject) return false;
        struct
        {
            UObject* WorldContextObject;
            bool bEnabled;
        } params{ context, enabled };
        Call(library->ClassDefaultObject, "AnimationBudgetBlueprintLibrary", "EnableAnimationBudget", &params);
        return true;
    }

    void ApplyGameplayCue(AActor* target, const std::string& tag, CueKind kind)
    {
        UObject* library = UGameplayCueFunctionLibrary::GetDefaultObj();
        if (kind == CueKind::Execute)
        {
            Params::GameplayCueFunctionLibrary_ExecuteGameplayCueOnActor params{};
            params.Target = target;
            SetGameplayTag(params.GameplayCueTag, tag);
            Call(library, "GameplayCueFunctionLibrary", "ExecuteGameplayCueOnActor", &params);
        }
        else if (kind == CueKind::Add)
        {
            Params::GameplayCueFunctionLibrary_AddGameplayCueOnActor params{};
            params.Target = target;
            SetGameplayTag(params.GameplayCueTag, tag);
            Call(library, "GameplayCueFunctionLibrary", "AddGameplayCueOnActor", &params);
        }
        else
        {
            Params::GameplayCueFunctionLibrary_RemoveGameplayCueOnActor params{};
            params.Target = target;
            SetGameplayTag(params.GameplayCueTag, tag);
            Call(library, "GameplayCueFunctionLibrary", "RemoveGameplayCueOnActor", &params);
        }
    }

    int GameplayTagCount(AActor* actor, const std::string& tag)
    {
        Params::AbilitySystemBlueprintLibrary_GetAbilitySystemComponent find{};
        find.Actor = actor;
        Call(UAbilitySystemBlueprintLibrary::GetDefaultObj(), "AbilitySystemBlueprintLibrary", "GetAbilitySystemComponent", &find);
        if (!find.ReturnValue) return 0;
        Params::AbilitySystemComponent_GetGameplayTagCount params{};
        SetGameplayTag(params.GameplayTag, tag);
        Call(find.ReturnValue, "AbilitySystemComponent", "GetGameplayTagCount", &params);
        return params.ReturnValue;
    }

    void AddLooseTag(AActor* actor, const std::string& tag)
    {
        Params::AbilitySystemBlueprintLibrary_AddLooseGameplayTag params{};
        params.Actor = actor;
        SetGameplayTag(params.GameplayTag, tag);
        params.bShouldReplicate = false;
        Call(UAbilitySystemBlueprintLibrary::GetDefaultObj(), "AbilitySystemBlueprintLibrary", "AddLooseGameplayTag", &params);
    }

    bool RemoveLooseTag(AActor* actor, const std::string& tag)
    {
        Params::AbilitySystemBlueprintLibrary_RemoveLooseGameplayTag params{};
        params.Actor = actor;
        SetGameplayTag(params.GameplayTag, tag);
        params.bShouldReplicate = false;
        Call(UAbilitySystemBlueprintLibrary::GetDefaultObj(), "AbilitySystemBlueprintLibrary", "RemoveLooseGameplayTag", &params);
        return params.ReturnValue;
    }

    namespace
    {
        FProperty* FindPropertyByName(UObject* object, const char* name, const char* type)
        {
            if (!object) return nullptr;
            for (UStruct* s = object->Class; s; s = s->SuperStruct)
                for (FField* field = s->ChildProperties; field; field = field->Next)
                    if (field->Name.ToString() == name)
                    {
                        std::string fieldType = field->ClassPrivate->Name.ToString();
                        if (strcmp(type, "Object") == 0 ? (fieldType == "ObjectProperty" || fieldType == "ObjectPtrProperty") : fieldType == type)
                            return static_cast<FProperty*>(field);
                    }
            return nullptr;
        }
    }

    UObject* GetObjectProperty(UObject* object, const char* name)
    {
        FProperty* prop = FindPropertyByName(object, name, "Object");
        return prop ? *reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(object) + prop->Offset) : nullptr;
    }

    namespace
    {
        // Материал → слот для сети: у динамического экземпляра — родитель и заданные поверх него параметры
        void ReadLookSlot(UMaterialInterface* material, AllyLookMsg::Slot& slot)
        {
            slot = {};
            if (!material) return;
            if (material->IsA(UMaterialInstanceDynamic::StaticClass()))
            {
                auto* dynamic = static_cast<UMaterialInstanceDynamic*>(material);
                for (int i = 0; i < dynamic->ScalarParameterValues.Num() && i < 8; i++)
                    slot.scalars.emplace_back(dynamic->ScalarParameterValues[i].ParameterInfo.Name.ToString(), dynamic->ScalarParameterValues[i].ParameterValue);
                for (int i = 0; i < dynamic->VectorParameterValues.Num() && i < 4; i++)
                {
                    const FLinearColor& c = dynamic->VectorParameterValues[i].ParameterValue;
                    slot.vectors.emplace_back(dynamic->VectorParameterValues[i].ParameterInfo.Name.ToString(), std::array<float, 4>{ c.R, c.G, c.B, c.A });
                }
                material = dynamic->Parent;
            }
            if (material) slot.material = PathName(material);
        }

        void SetLookParams(UMaterialInstanceDynamic* dynamic, const AllyLookMsg::Slot& slot)
        {
            for (const auto& [name, value] : slot.scalars) dynamic->SetScalarParameterValue(MakeName(name), value);
            for (const auto& [name, value] : slot.vectors)
                dynamic->SetVectorParameterValue(MakeName(name), FLinearColor{ value[0], value[1], value[2], value[3] });
        }
    }

    void ReadCharacterLook(ACharacter* actor, AllyLookMsg& out)
    {
        out.slots.clear();
        out.effects.clear();
        out.overlay = {};
        USkeletalMeshComponent* mesh = actor ? actor->Mesh : nullptr;
        if (!mesh) return;
        for (int32_t i = 0; i < mesh->GetNumMaterials() && i < 6; i++)
        {
            out.slots.emplace_back();
            ReadLookSlot(mesh->GetMaterial(i), out.slots.back());
        }
        ReadLookSlot(mesh->OverlayMaterial, out.overlay);
        // Системы Niagara, прикреплённые к актору (аура призыва). Класс берём по имени: заголовки Niagara из SDK не подключаем
        if (UClass* niagara = UObject::FindClassFast("NiagaraComponent"))
        {
            TArray<UActorComponent*> components = actor->K2_GetComponentsByClass(niagara);  // массив движка, SDK не освобождает — звать редко
            for (int i = 0; i < components.Num() && out.effects.size() < 4; i++)
            {
                UObject* system = components[i] ? GetObjectProperty(components[i], "Asset") : nullptr;
                if (!system) continue;
                std::string path = PathName(system);
                if (std::find(out.effects.begin(), out.effects.end(), path) == out.effects.end()) out.effects.push_back(path);
            }
        }
    }

    void ApplyCharacterLook(ACharacter* actor, const AllyLookMsg& look, std::vector<std::string>& spawnedEffects)
    {
        USkeletalMeshComponent* mesh = actor ? actor->Mesh : nullptr;
        if (!mesh) return;
        auto loadMaterial = [](const std::string& path) -> UMaterialInterface* {
            UObject* loaded = path.empty() ? nullptr : LoadAsset(path);
            return loaded && loaded->IsA(UMaterialInterface::StaticClass()) ? static_cast<UMaterialInterface*>(loaded) : nullptr;
        };
        for (size_t i = 0; i < look.slots.size() && static_cast<int32_t>(i) < mesh->GetNumMaterials(); i++)
        {
            const AllyLookMsg::Slot& slot = look.slots[i];
            UMaterialInterface* material = loadMaterial(slot.material);
            if (!material) continue;
            int32_t index = static_cast<int32_t>(i);
            if (slot.scalars.empty() && slot.vectors.empty())
            {
                if (mesh->GetMaterial(index) != material) mesh->SetMaterial(index, material);
                continue;
            }
            if (UMaterialInstanceDynamic* dynamic = mesh->CreateDynamicMaterialInstance(index, material, FName())) SetLookParams(dynamic, slot);
        }
        if (UMaterialInterface* overlay = loadMaterial(look.overlay.material))
        {
            UMaterialInstanceDynamic* dynamic = look.overlay.scalars.empty() && look.overlay.vectors.empty()
                ? nullptr : UKismetMaterialLibrary::CreateDynamicMaterialInstance(actor, overlay, FName(), EMIDCreationFlags::None);
            if (dynamic) SetLookParams(dynamic, look.overlay);
            mesh->SetOverlayMaterial(dynamic ? static_cast<UMaterialInterface*>(dynamic) : overlay);
        }
        UClass* library = UObject::FindClassFast("NiagaraFunctionLibrary");
        for (const std::string& path : look.effects)
        {
            if (std::find(spawnedEffects.begin(), spawnedEffects.end(), path) != spawnedEffects.end()) continue;
            UObject* system = LoadAsset(path);
            if (!system || !library || !library->ClassDefaultObject) continue;
            // NiagaraFunctionLibrary.SpawnSystemAttached — раскладка параметров из Niagara_parameters.hpp
            struct
            {
                UObject* SystemTemplate;
                USceneComponent* AttachToComponent;
                FName AttachPointName;
                FVector Location;
                FRotator Rotation;
                uint8_t LocationType;  // EAttachLocation::KeepRelativeOffset
                bool bAutoDestroy;
                bool bAutoActivate;
                uint8_t PoolingMethod;  // ENCPoolMethod::None
                bool bPreCullCheck;
                UObject* ReturnValue;
            } params{ system, mesh, MakeName("root"), FVector{}, FRotator{}, 0, true, true, 0, true, nullptr };
            Call(library->ClassDefaultObject, "NiagaraFunctionLibrary", "SpawnSystemAttached", &params);
            spawnedEffects.push_back(path);
        }
    }

    void ReadPayloadExtras(UObject* object, HitData& out)
    {
        if (!object || !object->IsA(USpartaHitPayload::StaticClass())) return;
        auto* p = static_cast<USpartaHitPayload*>(object);
        auto tagText = [](const FGameplayTag& tag) {
            std::string name = tag.TagName.ToString();
            return name == "None" ? std::string() : name;
        };
        auto classText = [](UClass* cls) { return cls ? PathName(cls) : std::string(); };
        out.strike = static_cast<uint8_t>(p->StrikeDirection);
        out.stacks = p->CustomElementalStacks;
        out.damageTag = tagText(p->DamageDataTag);
        out.poiseTag = tagText(p->PoiseDamageDataTag);
        out.breakTag = tagText(p->BreakDamageDataTag);
        out.tags.clear();
        for (int i = 0; i < p->PayloadTags.GameplayTags.Num() && i < 16; i++)
            if (std::string name = tagText(p->PayloadTags.GameplayTags[i]); !name.empty()) out.tags.push_back(std::move(name));
        out.extras.clear();
        for (int i = 0; i < p->AdditionalEffects.Num() && i < 8; i++)
            if (UClass* cls = p->AdditionalEffects[i].Effect.Get())
                out.extras.push_back({ PathName(cls), static_cast<uint8_t>(p->AdditionalEffects[i].ApplyOrder) });
        out.poiseEffect = classText(p->PoiseDamageEffect.Get());
        out.breakEffect = classText(p->BreakDamageEffect.Get());
        out.brokenEffect = classText(p->PoiseBrokenEffect.Get());
    }

    void ApplyPayloadExtras(UObject* object, const HitData& data, bool withEffects)
    {
        if (!object || !object->IsA(USpartaHitPayload::StaticClass())) return;
        auto* p = static_cast<USpartaHitPayload*>(object);
        auto loadClass = [](const std::string& path) -> UClass* {
            UObject* loaded = path.empty() ? nullptr : LoadAsset(path);
            return loaded && loaded->IsA(UClass::StaticClass()) ? static_cast<UClass*>(loaded) : nullptr;
        };
        if (data.strike < static_cast<uint8_t>(ESpartaStrikeDirection::ESpartaStrikeDirection_MAX))
            p->StrikeDirection = static_cast<ESpartaStrikeDirection>(data.strike);
        p->CustomElementalStacks = data.stacks;
        if (!data.damageTag.empty()) SetGameplayTag(p->DamageDataTag, data.damageTag);
        if (!data.poiseTag.empty()) SetGameplayTag(p->PoiseDamageDataTag, data.poiseTag);
        if (!data.breakTag.empty()) SetGameplayTag(p->BreakDamageDataTag, data.breakTag);
        if (UClass* cls = loadClass(data.poiseEffect)) p->PoiseDamageEffect = cls;
        if (UClass* cls = loadClass(data.breakEffect)) p->BreakDamageEffect = cls;
        if (UClass* cls = loadClass(data.brokenEffect)) p->PoiseBrokenEffect = cls;

        // Массивы движка своей памятью не заполнить — отдаём сеттеру заголовок массива на своих данных, движок копирует себе
        struct RawArray
        {
            void* data = nullptr;
            int32_t num = 0, max = 0;
        };
        if (!data.tags.empty())
        {
            std::vector<FGameplayTag> tags(data.tags.size());
            for (size_t i = 0; i < tags.size(); i++) SetGameplayTag(tags[i], data.tags[i]);
            struct
            {
                RawArray gameplayTags, parentTags;  // FGameplayTagContainer
            } params;
            params.gameplayTags = { tags.data(), static_cast<int32_t>(tags.size()), static_cast<int32_t>(tags.size()) };
            Call(p, "SpartaHitPayload", "SetPayloadTags", &params);
        }
        if (withEffects && !data.extras.empty())
        {
            std::vector<FAdditionalEffect> effects;
            for (const HitData::Extra& extra : data.extras)
            {
                UClass* cls = loadClass(extra.effect);
                if (!cls) continue;
                FAdditionalEffect effect{};
                effect.Effect = cls;
                effect.ApplyOrder = static_cast<ESpartaApplyOrder>(extra.order < 3 ? extra.order : 0);
                effects.push_back(effect);
            }
            if (!effects.empty())
            {
                RawArray params{ effects.data(), static_cast<int32_t>(effects.size()), static_cast<int32_t>(effects.size()) };
                Call(p, "SpartaHitPayload", "SetAdditionalEffects", &params);
            }
        }
    }

    // Эффекты состояния (GC_State_Base: отравление и др.) берут основной меш жертвы через интерфейс BPI_GenericCharacter
    // (GetCharacterSkeletalMeshComponent), а у BP_Shell_Summon его нет: на фантоме красились только отдельные части (шлем),
    // тело оставалось без наложения и без свечения Niagara (снимок пользователя 11.11). Доделываем сами: меш — в эффект,
    // запуск свечения, материал наложения — на основной меш. Возвращает, что сделано (для лога)
    const char* volatile StateCueStage = "";

    std::string CompleteStateCueOnPhantom(UObject* cue, ACharacter* phantom, bool begin)
    {
        StateCueStage = "меш фантома";
        USkeletalMeshComponent* mesh = phantom ? phantom->Mesh : nullptr;
        if (!cue || !mesh) return "нет меша";
        // Только эффекты состояния (у них есть VictimSkeletalMesh): конец прыжка (GC_ShellEffect_Traversal_Jump) снимал с тела
        // наложение отравления (лог тестера 15.11)
        StateCueStage = "поиск VictimSkeletalMesh";
        FProperty* meshProp = FindPropertyByName(cue, "VictimSkeletalMesh", "Object");
        if (!meshProp) return "не эффект состояния";
        if (!begin)
        {
            StateCueStage = "снятие наложения";
            mesh->SetOverlayMaterial(nullptr);
            return "наложение с тела снято";
        }
        std::string done;
        UObject*& slot = *reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(cue) + meshProp->Offset);
        if (!slot)
        {
            slot = mesh;
            std::string cls = cue->Class->GetName();
            if (cue->Class->GetFunction(cls.c_str(), "SpawnVFX"))
            {
                StateCueStage = "SpawnVFX";
                Call(cue, cls.c_str(), "SpawnVFX", nullptr);
                done += "свечение запущено; ";
            }
            else
                done += "у эффекта нет SpawnVFX; ";
        }
        else
            done += "меш у эффекта уже был; ";
        StateCueStage = "поиск материала наложения";
        if (!mesh->OverlayMaterial)
        {
            // Материал наложения эффекта — его свойство вида «…MID» (PoisonMID): тот же экземпляр, что на остальных частях,
            // поэтому яркость меняется вместе с ними
            for (UStruct* s = cue->Class; s && !mesh->OverlayMaterial; s = s->SuperStruct)
                for (FField* field = s->ChildProperties; field; field = field->Next)
                {
                    std::string name = field->Name.ToString(), type = field->ClassPrivate->Name.ToString();
                    if (name.size() < 3 || name.compare(name.size() - 3, 3, "MID") != 0 || (type != "ObjectProperty" && type != "ObjectPtrProperty")) continue;
                    UObject* value = *reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(cue) + static_cast<FProperty*>(field)->Offset);
                    StateCueStage = "проверка материала наложения";
                    if (!value || !IsAlive(value, value->Index) || !value->IsA(UMaterialInterface::StaticClass())) continue;
                    StateCueStage = "SetOverlayMaterial";
                    mesh->SetOverlayMaterial(static_cast<UMaterialInterface*>(value));
                    StateCueStage = "после SetOverlayMaterial";
                    done += "наложение на тело: " + name;
                    break;
                }
            if (!mesh->OverlayMaterial) done += "материал наложения не найден";
        }
        else
            done += "наложение на теле уже было";
        return done;
    }

    bool SetBoolProperty(UObject* object, const char* name, bool value)
    {
        FProperty* prop = FindPropertyByName(object, name, "BoolProperty");
        if (!prop) return false;
        // Булевы блупринтов — целый байт (FieldMask 0xFF), битовые поля C++ здесь не встречаются
        *(reinterpret_cast<uint8_t*>(object) + prop->Offset) = value ? 1 : 0;
        return true;
    }

    // ---- меню кооператива в мире (20.11): окно разработчиков WBP_CoopMenu (стиль игры), свои кнопки WBP_NB_Coop ----
    namespace
    {
        void SetTextBlock(UObject* textBlock, const std::string& utf8)
        {
            if (!textBlock) return;
            std::wstring wide(MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, wide.data(), static_cast<int>(wide.size()));
            Params::TextBlock_SetText params{};
            params.InText = UKismetTextLibrary::Conv_StringToText(FString(wide.c_str()));
            Call(textBlock, "TextBlock", "SetText", &params);
        }

        UObject* CreateUserWidget(APlayerController* controller, const char* classPath)
        {
            UObject* cls = LoadAsset(classPath);
            if (!controller || !cls || !cls->IsA(UClass::StaticClass())) return nullptr;
            Params::WidgetBlueprintLibrary_Create create{};
            create.WorldContextObject = controller;
            create.WidgetType = static_cast<UClass*>(cls);
            create.OwningPlayer = controller;
            Call(UWidgetBlueprintLibrary::GetDefaultObj(), "WidgetBlueprintLibrary", "Create", &create);
            return create.ReturnValue;
        }

        bool PanelAdd(UObject* panel, UObject* child)
        {
            Params::PanelWidget_AddChild params{};
            params.content = static_cast<UWidget*>(child);
            Call(panel, "PanelWidget", "AddChild", &params);
            return params.ReturnValue != nullptr;
        }

        void PanelRemove(UObject* panel, UObject* child)
        {
            if (!child) return;
            Params::PanelWidget_RemoveChild params{};
            params.content = static_cast<UWidget*>(child);
            Call(panel, "PanelWidget", "RemoveChild", &params);
        }

        APlayerController* PawnController(APawn* pawn)
        {
            return pawn && pawn->Controller && pawn->Controller->IsA(APlayerController::StaticClass()) ? static_cast<APlayerController*>(pawn->Controller) : nullptr;
        }
    }

    void HideSummonHealthBar(AActor* actor)
    {
        UObject* component = actor ? GetObjectProperty(actor, "BPC_ShellSummonHealth") : nullptr;
        if (!component) return;
        SetBoolProperty(component, "bIsEnabled", false);
        if (component->IsA(USceneComponent::StaticClass()))
        {
            auto* scene = static_cast<USceneComponent*>(component);
            if (!scene->bHiddenInGame) scene->SetHiddenInGame(true, true);
            if (scene->IsVisible()) scene->SetVisibility(false, true);
        }
    }

    bool CoopMenuNavigate(UObject* menu, int index)
    {
        UObject* list = menu ? GetObjectProperty(menu, "BP_VB_Selection") : nullptr;
        if (!list) return false;
        // BP_VerticalBoxContainer.NavigateToCustomIndex(Index, out Success, out ReturnValue)
        alignas(16) uint8_t params[32] = {};
        *reinterpret_cast<int32_t*>(params) = index;
        Call(list, "BP_VerticalBoxContainer_C", "NavigateToCustomIndex", params);
        return params[4] != 0;
    }

    int CoopMenuActiveIndex(UObject* menu)
    {
        UObject* list = menu ? GetObjectProperty(menu, "BP_VB_Selection") : nullptr;
        if (!list) return -1;
        // GetActiveIndex(out Success, out ReturnValue)
        alignas(16) uint8_t params[32] = {};
        Call(list, "BP_VerticalBoxContainer_C", "GetActiveIndex", params);
        return params[0] ? *reinterpret_cast<int32_t*>(params + 4) : -1;
    }

    void UpdateCoopMenuItem(UObject* widget, const CoopMenuItem& item)
    {
        if (!widget) return;
        if (item.kind == CoopMenuItem::Button)
        {
            SetTextBlock(GetObjectProperty(widget, "Button_Text"), item.label);
            return;
        }
        SetTextBlock(GetObjectProperty(widget, "Text_Option"), item.label);
        SetTextBlock(GetObjectProperty(widget, "Text_Option_Value"), item.value);
        if (item.kind == CoopMenuItem::Slider)
            if (UObject* bar = GetObjectProperty(widget, "WBP_GenericBar"))
            {
                struct { float InPercent; } p{ item.percent };
                Call(bar, "WBP_Player_Bar_Generic_C", "UpdateProgressBar", &p);
            }
    }

    UObject* OpenCoopMenu(APawn* pawn, const std::string& title, const std::string& subtitle, const std::vector<CoopMenuItem>& items, std::string& error,
        std::vector<UObject*>& buttonsOut)
    {
        buttonsOut.clear();
        APlayerController* controller = PawnController(pawn);
        if (!controller) { error = "нет контроллера игрока"; return nullptr; }
        UObject* menu = CreateUserWidget(controller, "/Game/Sparta/UI/CoOp/WBP_CoopMenu.WBP_CoopMenu_C");
        if (!menu) { error = "окно WBP_CoopMenu не создано"; return nullptr; }
        UObject* list = GetObjectProperty(menu, "BP_VB_Selection");
        UObject* back = GetObjectProperty(menu, "WBP_NBS_Back");
        if (!list) { error = "в окне нет списка BP_VB_Selection"; return nullptr; }
        // Кнопки разработчиков (HOST SESSION, JOIN FRIEND) — убрать; свои — до «BACK» (список собирает кнопки при создании окна —
        // ExecuteUbergraph: Construct → BP_VB_Selection.Initialize, поэтому всё до AddToViewport)
        PanelRemove(list, GetObjectProperty(menu, "WBP_NBS_HostSession"));
        PanelRemove(list, GetObjectProperty(menu, "WBP_NBS_JoinFriend"));
        PanelRemove(list, back);
        std::vector<UObject*> buttons;
        for (size_t i = 0; i < items.size(); i++)
        {
            const char* cls = items[i].kind == CoopMenuItem::Toggle ? "/Game/Sparta/UI/Menu/WBP_NB_Option.WBP_NB_Option_C"
                : items[i].kind == CoopMenuItem::Slider ? "/Game/Sparta/UI/Menu/WBP_NB_Option_Slider.WBP_NB_Option_Slider_C"
                : "/Game/Sparta/UI/Menu/WBP_NB_Coop.WBP_NB_Coop_C";
            UObject* button = CreateUserWidget(controller, cls);
            if (!button || !PanelAdd(list, button)) { error = "кнопка " + std::to_string(i) + " не добавлена"; continue; }
            buttons.push_back(button);
        }
        if (back) PanelAdd(list, back);
        buttonsOut = buttons;
        buttonsOut.push_back(back);  // последняя — «BACK»
        Params::UserWidget_AddToViewport add{};
        add.ZOrder = 100;
        Call(menu, "UserWidget", "AddToViewport", &add);
        // Надписи — после создания: кнопка в Construct/PreConstruct ставит свой текст по умолчанию (InitText)
        SetTextBlock(GetObjectProperty(menu, "Text_Header"), title);
        SetTextBlock(GetObjectProperty(menu, "Text_SubHeader"), subtitle);
        for (size_t i = 0; i < buttons.size() && i < items.size(); i++) UpdateCoopMenuItem(buttons[i], items[i]);
        // Открытие, как у меню игры: OnMenuOpen(TabIndex, SubTabIndex) — звук, состояние меню, проявление; ShowMe — анимация показа
        struct { int32_t TabIndex; int32_t SubTabIndex; } open{ 0, 0 };
        Call(menu, "WBP_CoopMenu_C", "OnMenuOpen", &open);
        Call(menu, "WBP_CoopMenu_C", "ShowMe", nullptr);
        // Ввод — как у меню игры: обработчик интерфейса (BPC_UserInterfaceHandler) включает раскладку ввода UI (на её действия
        // подписан WBP_InputListener окна — SpartaPlayerController.BindInputActionEvent), курсор и фокус. Сами SetInputMode 20.11 не
        // помогли: ни мышь, ни клавиши до кнопок не доходили
        if (UObject* handler = UiHandler(pawn))
        {
            alignas(16) uint8_t active[32] = {};
            *reinterpret_cast<UObject**>(active) = menu;
            Call(handler, "BPC_UserInterfaceHandler_C", "UpdateActiveMenu", active);
            alignas(16) uint8_t enable[64] = {};
            *reinterpret_cast<UObject**>(enable) = menu;                      // InWidgetToFocus
            enable[8] = static_cast<uint8_t>(EMouseLockMode::DoNotLock);    // InMouseLockMode
            enable[9] = 1;                                                    // AddInputMapping
            enable[10] = 1;                                                   // ShowCursor
            enable[11] = 0;                                                   // PauseGame
            enable[12] = 0;                                                   // HidePlayerHUD
            Call(handler, "BPC_UserInterfaceHandler_C", "EnableUserInterfaceInput", enable);
        }
        else
        {
            error = "нет обработчика интерфейса — ввод как раньше";
            controller->bShowMouseCursor = true;
        }
        controller->SetIgnoreMoveInput(true);
        controller->SetIgnoreLookInput(true);
        return menu;
    }

    UObject* UiHandler(APawn* pawn)
    {
        // BPFL_UI.GetUserInterfaceHandler(__WorldContext, out Success) → компонент контроллера игрока
        UClass* cls = UObject::FindClassFast("BPFL_UI_C");
        UObject* library = cls ? cls->ClassDefaultObject : nullptr;
        if (!library || !pawn) return nullptr;
        alignas(16) uint8_t params[64] = {};
        *reinterpret_cast<UObject**>(params) = pawn;
        Call(library, "BPFL_UI_C", "GetUserInterfaceHandler", params);
        return params[8] ? *reinterpret_cast<UObject**>(params + 0x10) : nullptr;
    }

    // Окно при открытии ставит персонажу эффект «UI.Block.All» (BPFL_UI.BlockUIInput_All), а снимает его и включает кнопки
    // (EnableNavigation) только по концу своей анимации появления — в мире она не досылает событие (20.11: кнопки мёртвые, после
    // закрытия персонаж не двигался). Снимаем сами
    void ActivateCoopMenu(APawn* pawn, UObject* menu)
    {
        UnblockUIInput(pawn);
        if (menu) Call(menu, "WBP_CoopMenu_C", "EnableNavigation", nullptr);
    }

    void UnblockUIInput(APawn* pawn)
    {
        UClass* cls = UObject::FindClassFast("BPFL_UI_C");
        UObject* library = cls ? cls->ClassDefaultObject : nullptr;
        if (!library || !pawn) return;
        struct { UObject* WorldContext; } params{ pawn };
        Call(library, "BPFL_UI_C", "UnblockUIInput_All", &params);
    }

    void CloseCoopMenu(APawn* pawn, UObject* menu, bool alive)
    {
        if (alive && menu)
        {
            Call(menu, "WBP_CoopMenu_C", "DisableNavigation", nullptr);
            Call(menu, "Widget", "RemoveFromParent", nullptr);
        }
        UnblockUIInput(pawn);
        if (UObject* handler = UiHandler(pawn))
        {
            alignas(16) uint8_t disable[64] = {};
            disable[0] = 1;  // RemoveInputMapping
            disable[1] = 0;  // UnpauseGame
            disable[2] = 1;  // HideCursor
            disable[3] = 1;  // ShowPlayerHUD
            Call(handler, "BPC_UserInterfaceHandler_C", "DisableUserInterfaceInput", disable);
            Call(handler, "BPC_UserInterfaceHandler_C", "ResetActiveMenu", nullptr);
        }
        if (APlayerController* controller = PawnController(pawn))
        {
            controller->ResetIgnoreMoveInput();
            controller->ResetIgnoreLookInput();
            Params::WidgetBlueprintLibrary_SetInputMode_GameOnly mode{};
            mode.PlayerController = controller;
            mode.bFlushInput = true;
            Call(UWidgetBlueprintLibrary::GetDefaultObj(), "WidgetBlueprintLibrary", "SetInputMode_GameOnly", &mode);
            controller->bShowMouseCursor = false;
        }
    }

    AActor* SpawnStreamingSource(AActor* follow)
    {
        FTransform transform = UKismetMathLibrary::MakeTransform(follow->K2_GetActorLocation(), FRotator{}, FVector{ 1.0, 1.0, 1.0 });
        AActor* spawned = UGameplayStatics::BeginDeferredActorSpawnFromClass(follow, AStreamingSource::StaticClass(), transform,
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn, follow, ESpawnActorScaleMethod::MultiplyWithRoot);
        if (!spawned) return nullptr;
        UGameplayStatics::FinishSpawningActor(spawned, transform, ESpawnActorScaleMethod::MultiplyWithRoot);
        spawned->K2_AttachToActor(follow, FName(), EAttachmentRule::SnapToTarget, EAttachmentRule::KeepWorld, EAttachmentRule::KeepWorld, false);
        Params::StreamingSource_SetPriority priority{};
        priority.StreamingSourcePriority = EStreamingSourcePriority::Highest;
        Call(spawned, "StreamingSource", "SetPriority", &priority);
        Call(spawned, "StreamingSource", "EnableStreamingSource", nullptr);
        return spawned;
    }

    bool CopyControllerStreamingShapes(APlayerController* controller, UWorldPartitionStreamingSourceComponent* target)
    {
        // У источника фантома не было форм (отладочная карта 09.11: у игрока Shape[0] UsesGridLoadingRange, у фантома — ничего),
        // такой источник не держит участков. Массив форм движка нельзя заполнить своей памятью — освобождать его будет движок.
        // Поэтому форму контроллера копирует сам движок (выходной параметр UFunction), а готовый массив отдаём источнику
        if (!controller || !target || target->Shapes.Num() > 0) return false;
        Params::PlayerController_GetStreamingSourceShapes params{};
        Call(controller, "PlayerController", "GetStreamingSourceShapes", &params);
        if (params.OutShapes.Num() == 0) return false;
        memcpy(static_cast<void*>(&target->Shapes), &params.OutShapes, sizeof(params.OutShapes));
        memset(static_cast<void*>(&params.OutShapes), 0, sizeof(params.OutShapes));
        return true;
    }

    namespace
    {
        // Виджет панели, переживший смену мира: указатель + индекс объекта для проверки
        struct PanelWidget
        {
            UObject* widget = nullptr;
            int32_t index = 0;
            bool native = false;  // родной виджет призыва в его компоненте (не наш): с экрана не убираем, только перестаём вести

            bool Alive() const { return widget && IsAlive(widget, index); }
            void Remove()
            {
                if (Alive() && !native) Call(widget, "Widget", "RemoveFromParent", nullptr);
                if (Alive() && native) SetWidgetOpacityRaw(widget, 0.0f);
                widget = nullptr;
                native = false;
            }

            static void SetWidgetOpacityRaw(UObject* w, float opacity)
            {
                Params::Widget_SetRenderOpacity p{};
                p.InOpacity = opacity;
                Call(w, "Widget", "SetRenderOpacity", &p);
            }
        };

        UObject* CreatePanelWidget(APlayerController* controller, const char* classPath, FVector2D alignment, FVector2D size)
        {
            UObject* cls = LoadAsset(classPath);
            if (!controller || !cls || !cls->IsA(UClass::StaticClass())) return nullptr;
            Params::WidgetBlueprintLibrary_Create create{};
            create.WorldContextObject = controller;
            create.WidgetType = static_cast<UClass*>(cls);
            create.OwningPlayer = controller;
            Call(UWidgetBlueprintLibrary::GetDefaultObj(), "WidgetBlueprintLibrary", "Create", &create);
            if (!create.ReturnValue) return nullptr;
            UObject* widget = create.ReturnValue;
            Params::UserWidget_AddToViewport add{};
            add.ZOrder = 40;
            Call(widget, "UserWidget", "AddToViewport", &add);
            Params::UserWidget_SetAlignmentInViewport align{};
            align.Alignment = alignment;
            Call(widget, "UserWidget", "SetAlignmentInViewport", &align);
            Params::UserWidget_SetDesiredSizeInViewport desired{};
            desired.Size = size;
            Call(widget, "UserWidget", "SetDesiredSizeInViewport", &desired);
            return widget;
        }

        void SetPanelPosition(UObject* widget, double x, double y)
        {
            // SetPositionInViewport сбрасывает якоря в левый верхний угол (первая версия панели ушла за левый край);
            // координаты — в единицах интерфейса (пиксели / масштаб окна), как размер виджета
            Params::UserWidget_SetPositionInViewport position{};
            position.Position = FVector2D{ x, y };
            position.bRemoveDPIScale = false;
            Call(widget, "UserWidget", "SetPositionInViewport", &position);
        }

        void SetBarPercent(UObject* widget, const char* name, float percent)
        {
            if (UObject* bar = GetObjectProperty(widget, name))
            {
                Params::ProgressBar_SetPercent p{};
                p.InPercent = percent;
                Call(bar, "ProgressBar", "SetPercent", &p);
            }
        }
    }

    namespace
    {
        // Строка панели: виджеты и то, что плавно ведётся каждый кадр (FadeAllyPanel, просьба пользователя 10.11 «добавить плавности»)
        struct PanelRowState
        {
            PanelWidget text, bar;
            float opacity = 0.0f, targetOpacity = 0.0f, shownOpacity = -1.0f;
            float health = -1.0f;            // цель (из сети)
            float shown = -1.0f, trail = -1.0f;  // красная полоска и светлый след потерянного здоровья (ProgressBar_Health_Lerp)
            float setShown = -1.0f, setTrail = -1.0f;
            double sinceDrop = 0;
            bool panelCollapsed = false;
            // Над головой (союзник в кадре, просьба пользователя 15.11): ник и полоска здоровья, ведутся за фантомом каждый кадр
            PanelWidget headText, headBar;
            float headOpacity = 0.0f, headTarget = 0.0f, headShownOpacity = -1.0f;
            float headSetShown = -1.0f, headSetTrail = -1.0f;
            bool headCollapsed = false;
            AActor* actor = nullptr;
            int32_t actorIndex = 0;
            std::string headName;
        };
        constexpr size_t MaxPanelRows = 3;
        PanelRowState panelRows[MaxPanelRows];
        APlayerController* panelController = nullptr;
        int32_t panelControllerIndex = 0;

        void SetWidgetOpacity(UObject* widget, float value)
        {
            Params::Widget_SetRenderOpacity opacity{};
            opacity.InOpacity = value;
            Call(widget, "Widget", "SetRenderOpacity", &opacity);
        }

        // Совсем убрать с экрана (Collapsed) или показать без перехвата мыши: одной прозрачности мало — родная полоска здоровья
        // сама меняет себе прозрачность анимациями, и в кадре здоровье оставалось на панели (15.11)
        void SetWidgetShown(UObject* widget, bool shown)
        {
            Params::Widget_SetVisibility v{};
            v.InVisibility = shown ? ESlateVisibility::HitTestInvisible : ESlateVisibility::Collapsed;
            Call(widget, "Widget", "SetVisibility", &v);
        }

        // Строка текста: свой WBP_Subtitle_Base, уменьшенный RenderScale с опорой в точке alignment
        UObject* CreateTextWidget(APlayerController* controller, FVector2D alignment, double scale)
        {
            UObject* widget = CreatePanelWidget(controller, "/Game/Sparta/UI/Subtitles/WBP_Subtitle_Base.WBP_Subtitle_Base_C", alignment,
                FVector2D{ 900.0, 160.0 });
            if (!widget) return nullptr;
            Params::Widget_SetRenderTransformPivot pivot{};
            pivot.Pivot = alignment;
            Call(widget, "Widget", "SetRenderTransformPivot", &pivot);
            Params::Widget_SetRenderScale s{};
            s.Scale = FVector2D{ scale, scale };
            Call(widget, "Widget", "SetRenderScale", &s);
            SetWidgetOpacity(widget, 0.0f);  // появляется из прозрачной
            return widget;
        }

        void SetTextWidget(UObject* widget, const std::string& text)
        {
            std::wstring wide(MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), static_cast<int>(wide.size()));
            Params::WBP_Subtitle_Base_C_ToggleSubtitle toggle{};
            toggle.bIsVisible = true;
            toggle.SubtitleText = UKismetTextLibrary::Conv_StringToText(FString(wide.c_str()));
            Call(widget, "WBP_Subtitle_Base_C", "ToggleSubtitle", &toggle);
        }

        void PrepareHealthBar(UObject* bar);

        // Родная полоска здоровья призыва (WBP_ShellSummonHealth) без лишних частей; проценты ставим сами
        UObject* CreateHealthBar(APlayerController* controller, FVector2D size)
        {
            UObject* bar = CreatePanelWidget(controller, "/Game/Sparta/UI/Player/WBP_ShellSummonHealth.WBP_ShellSummonHealth_C",
                FVector2D{ 0.5, 0.0 }, size);
            if (!bar) return nullptr;
            PrepareHealthBar(bar);
            SetWidgetOpacity(bar, 0.0f);
            return bar;
        }

        // Родная полоска над самим фантомом-призывом (компонент BPC_ShellSummonHealth, виджет WBP_ShellSummonHealth; просьба пользователя
        // 20.11: «именно такую шкалу… просто добавить имя сверху»). Своё обновление виджета по здоровью фантома (у него 1e6) отключаем —
        // без владельца блупринт ничего не меняет, проценты ставим сами
        UObject* NativeSummonBar(AActor* actor)
        {
            UObject* component = actor ? GetObjectProperty(actor, "BPC_ShellSummonHealth") : nullptr;
            UObject* bar = component ? GetObjectProperty(component, "WBP_ShellSummonHealth") : nullptr;
            if (!bar) return nullptr;
            for (const char* owner : { "OwnerHealthComponent", "OwnerASC" })
                if (FProperty* prop = FindPropertyByName(bar, owner, "Object"))
                    *reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(bar) + prop->Offset) = nullptr;
            SetBoolProperty(component, "bIsEnabled", true);
            if (component->IsA(USceneComponent::StaticClass()))
            {
                static_cast<USceneComponent*>(component)->SetHiddenInGame(false, false);
                static_cast<USceneComponent*>(component)->SetVisibility(true, false);
            }
            PrepareHealthBar(bar);
            return bar;
        }

        // Мировая точка родной полоски (компонент над головой) — над ней ник
        bool NativeBarLocation(AActor* actor, FVector& out)
        {
            UObject* component = actor ? GetObjectProperty(actor, "BPC_ShellSummonHealth") : nullptr;
            if (!component || !component->IsA(USceneComponent::StaticClass())) return false;
            out = static_cast<USceneComponent*>(component)->K2_GetComponentLocation();
            return true;
        }

        void PrepareHealthBar(UObject* bar)
        {
            // Цифры урона и шкала стойкости врага здесь не нужны (автотест 10.11: справа от полоски висела цифра)
            for (const char* part : { "DamageNumbers", "BreakResistance", "MyStatusEffectContainer" })
                if (UObject* child = GetObjectProperty(bar, part))
                {
                    Params::Widget_SetVisibility hide{};
                    hide.InVisibility = ESlateVisibility::Collapsed;
                    Call(child, "Widget", "SetVisibility", &hide);
                }
            // Кэш отрисовки (InvalidationBox) блупринт включает между своими обновлениями — свои проценты не должны застревать
            if (UObject* box = GetObjectProperty(bar, "InvalidationBox_EnemyHealth"))
            {
                Params::InvalidationBox_SetCanCache cache{};
                cache.CanCache = false;
                Call(box, "InvalidationBox", "SetCanCache", &cache);
            }
            // Полоска врага видна только после удара (прозрачность VB_Enemy_Health ведёт блупринт, без владельца — не ведёт)
            if (UObject* box = GetObjectProperty(bar, "VB_Enemy_Health")) SetWidgetOpacity(box, 1.0f);
            // Третья полоса виджета — подсветка (ProgressBar_Highlight) — без владельца стояла полной поверх наших двух: «полоска над
            // полоской, здоровье будто и снижается, и нет» (18.11; числа при этом приходили верные: 150 → 75 → 4). Прячем
            if (UObject* highlight = GetObjectProperty(bar, "ProgressBar_Highlight"))
            {
                Params::Widget_SetVisibility hide{};
                hide.InVisibility = ESlateVisibility::Collapsed;
                Call(highlight, "Widget", "SetVisibility", &hide);
            }
        }

        // Ник и здоровье над головой союзника: точка над капсулой → экран; вне экрана — спрятать
        void UpdateHeadWidgets(PanelRowState& row, float step)
        {
            constexpr float FadeTime = 0.35f;
            bool textAlive = row.headText.Alive(), barAlive = row.headBar.Alive();
            if (!textAlive && !barAlive) return;
            if (row.headOpacity < row.headTarget) row.headOpacity = (std::min)(row.headTarget, row.headOpacity + step / FadeTime);
            else if (row.headOpacity > row.headTarget) row.headOpacity = (std::max)(row.headTarget, row.headOpacity - step / FadeTime);
            float effective = row.headOpacity;
            APlayerController* controller = panelController && IsAlive(panelController, panelControllerIndex) ? panelController : nullptr;
            AActor* actor = row.actor && IsAlive(row.actor, row.actorIndex) ? row.actor : nullptr;
            if (effective > 0.001f && controller && actor)
            {
                FVector head = actor->K2_GetActorLocation();
                head.Z += 110.0;  // над капсулой (полувысота ~90)
                // Родная полоска стоит в своём компоненте над головой — ник над ней
                bool native = barAlive && row.headBar.native;
                if (native) NativeBarLocation(actor, head);
                FVector2D screen{};
                Params::WidgetLayoutLibrary_GetViewportScale scale{};
                scale.WorldContextObject = controller;
                Call(UWidgetLayoutLibrary::GetDefaultObj(), "WidgetLayoutLibrary", "GetViewportScale", &scale);
                int32 sx = 0, sy = 0;
                controller->GetViewportSize(&sx, &sy);
                if (scale.ReturnValue > 0 && controller->ProjectWorldLocationToScreen(head, &screen, true) &&
                    screen.X >= 0 && screen.Y >= 0 && screen.X <= sx && screen.Y <= sy)
                {
                    double x = screen.X / scale.ReturnValue, y = screen.Y / scale.ReturnValue;
                    // У текста субтитра свой отступ снизу (~80 единиц до уменьшения) — опускаем, чтобы ник стоял прямо над полоской
                    if (textAlive) SetPanelPosition(row.headText.widget, x, native ? y + 22.0 : y + 30.0);
                    if (barAlive && !native) SetPanelPosition(row.headBar.widget, x, y + 4.0);
                }
                else
                    effective = 0.0f;
            }
            else
                effective = 0.0f;
            if (fabsf(effective - row.headShownOpacity) > 0.001f)
            {
                row.headShownOpacity = effective;
                if (textAlive) SetWidgetOpacity(row.headText.widget, effective);
                if (barAlive) SetWidgetOpacity(row.headBar.widget, effective);
            }
            bool collapse = effective <= 0.001f;
            if (collapse != row.headCollapsed)
            {
                row.headCollapsed = collapse;
                if (textAlive) SetWidgetShown(row.headText.widget, !collapse);
                if (barAlive) SetWidgetShown(row.headBar.widget, !collapse);
            }
            if (!barAlive || row.shown < 0) return;
            if (fabsf(row.shown - row.headSetShown) > 0.001f)
            {
                row.headSetShown = row.shown;
                SetBarPercent(row.headBar.widget, "ProgressBar_Health_Simple", row.shown);
            }
            if (fabsf(row.trail - row.headSetTrail) > 0.001f)
            {
                row.headSetTrail = row.trail;
                SetBarPercent(row.headBar.widget, "ProgressBar_Health_Lerp", row.trail);
            }
        }
    }

    void FadeAllyPanel(double dt)
    {
        constexpr float FadeTime = 0.35f;   // с: появление и исчезновение строки
        constexpr float BarSpeed = 1.5f;    // доля полоски в секунду: красная полоска догоняет здоровье
        constexpr float TrailDelay = 0.5f, TrailSpeed = 0.6f;  // след стоит, потом тянется за ней
        if (dt <= 0 || dt > 0.5) dt = 0.016;
        float step = static_cast<float>(dt);
        for (PanelRowState& row : panelRows)
        {
            bool textAlive = row.text.Alive(), barAlive = row.bar.Alive();
            if (!textAlive && !barAlive && !row.headText.Alive() && !row.headBar.Alive()) continue;
            if (row.opacity < row.targetOpacity) row.opacity = (std::min)(row.targetOpacity, row.opacity + step / FadeTime);
            else if (row.opacity > row.targetOpacity) row.opacity = (std::max)(row.targetOpacity, row.opacity - step / FadeTime);
            if (fabsf(row.opacity - row.shownOpacity) > 0.001f)
            {
                row.shownOpacity = row.opacity;
                if (textAlive) SetWidgetOpacity(row.text.widget, row.opacity);
                if (barAlive) SetWidgetOpacity(row.bar.widget, row.opacity);
            }
            // Погасла совсем — убрать с экрана целиком, и ник, и здоровье
            bool collapse = row.opacity <= 0.001f && row.targetOpacity <= 0.0f;
            if (collapse != row.panelCollapsed)
            {
                row.panelCollapsed = collapse;
                if (textAlive) SetWidgetShown(row.text.widget, !collapse);
                if (barAlive) SetWidgetShown(row.bar.widget, !collapse);
            }
            // Здоровье ведём и без полоски на панели: оно же над головой
            if (row.health >= 0)
            {
                if (row.shown < 0) row.shown = row.trail = row.health;
                float diff = row.health - row.shown;
                row.shown += diff > 0 ? (std::min)(diff, BarSpeed * step) : (std::max)(diff, -BarSpeed * step);
                if (row.trail <= row.shown)
                {
                    row.trail = row.shown;  // лечение: следа нет
                    row.sinceDrop = 0;
                }
                else if ((row.sinceDrop += dt) >= TrailDelay)
                    row.trail = (std::max)(row.shown, row.trail - TrailSpeed * step);
            }
            UpdateHeadWidgets(row, step);
            if (!barAlive || row.health < 0) continue;
            if (fabsf(row.shown - row.setShown) > 0.001f)
            {
                row.setShown = row.shown;
                SetBarPercent(row.bar.widget, "ProgressBar_Health_Simple", row.shown);
            }
            if (fabsf(row.trail - row.setTrail) > 0.001f)
            {
                row.setTrail = row.trail;
                SetBarPercent(row.bar.widget, "ProgressBar_Health_Lerp", row.trail);
            }
        }
    }

    void ShowAllyPanel(APawn* context, const std::vector<AllyPanelRow>& rows)
    {
        // Панель справа (просьба пользователя 09.11, уменьшена 10.11): на союзника — строка текста (свой WBP_Subtitle_Base, уменьшенный
        // RenderScale) и под ней родная полоска здоровья призыва (WBP_ShellSummonHealth). Вся логика полоски в блупринте проверяет
        // OwnerHealthComponent/OwnerASC (IsValid) — без владельца виджет сам ничего не меняет, проценты ставим сами (плавно — FadeAllyPanel)
        APlayerController* controller = context && context->Controller && context->Controller->IsA(APlayerController::StaticClass())
            ? static_cast<APlayerController*>(context->Controller) : nullptr;
        for (size_t i = 0; i < MaxPanelRows; i++)
        {
            PanelRowState& state = panelRows[i];
            if (i >= rows.size() || !controller)
            {
                // Союзник ушёл из сессии / мир сменился — сразу, без затухания
                state.text.Remove();
                state.bar.Remove();
                state.headText.Remove();
                state.headBar.Remove();
                state = PanelRowState{};
                continue;
            }
            panelController = controller;
            panelControllerIndex = controller->Index;
            const AllyPanelRow& row = rows[i];
            state.targetOpacity = row.hidden ? 0.0f : 1.0f;
            state.health = row.health < 0 ? -1.0f : (row.health > 1.0f ? 1.0f : row.health);

            // Над головой: союзник в кадре — ник и здоровье там, а строка панели гаснет целиком (просьба пользователя 15.11)
            bool overhead = row.hidden && row.actor;
            state.headTarget = overhead ? 1.0f : 0.0f;
            if (row.actor)
            {
                state.actor = row.actor;
                state.actorIndex = row.actor->Index;
            }
            if (overhead && !state.headText.Alive())
            {
                state.headText.widget = CreateTextWidget(controller, FVector2D{ 0.5, 1.0 }, 0.4);
                if (state.headText.widget) state.headText.index = state.headText.widget->Index;
                state.headName.clear();
                state.headOpacity = 0.0f;
                state.headShownOpacity = -1.0f;
                state.headCollapsed = false;
            }
            if (state.headText.Alive() && state.headName != row.name)
            {
                state.headName = row.name;
                SetTextWidget(state.headText.widget, row.name);
            }
            if (row.health < 0)
                state.headBar.Remove();
            else if (overhead && !state.headBar.Alive())
            {
                // Родная полоска призыва над фантомом; нет её — своя копия на экране
                state.headBar.widget = NativeSummonBar(row.actor);
                state.headBar.native = state.headBar.widget != nullptr;
                if (!state.headBar.widget) state.headBar.widget = CreateHealthBar(controller, FVector2D{ 120.0, 8.0 });
                if (state.headBar.widget) state.headBar.index = state.headBar.widget->Index;
                state.headSetShown = state.headSetTrail = -1.0f;
                state.headShownOpacity = -1.0f;
                state.headCollapsed = false;
            }
            // Спрятанную строку не создаём; уже созданная гаснет в FadeAllyPanel, её текст не меняем
            if (row.hidden && !state.text.Alive()) continue;
            // Размер окна в единицах интерфейса: каждый раз (окно могли изменить)
            Params::WidgetLayoutLibrary_GetViewportScale scale{};
            scale.WorldContextObject = controller;
            Call(UWidgetLayoutLibrary::GetDefaultObj(), "WidgetLayoutLibrary", "GetViewportScale", &scale);
            int32 sx = 0, sy = 0;
            controller->GetViewportSize(&sx, &sy);
            if (sx <= 0 || sy <= 0 || scale.ReturnValue <= 0) continue;
            double w = sx / scale.ReturnValue, h = sy / scale.ReturnValue;
            double right = w - 40.0, top = h * 0.22 + i * 70.0;

            // Текст: корень субтитра на весь свой размер, строка у нижнего края справа. Якорь и опора масштаба — правый нижний угол,
            // тогда уменьшенный текст остаётся у той же точки. Шрифт меньше прежнего (0.6 → 0.5, просьба пользователя 15.11)
            constexpr double PanelTextScale = 0.5;
            if (!state.text.Alive())
            {
                state.text.widget = CreateTextWidget(controller, FVector2D{ 1.0, 1.0 }, PanelTextScale);
                if (state.text.widget)
                {
                    state.text.index = state.text.widget->Index;
                    state.opacity = 0.0f;
                    state.shownOpacity = -1.0f;
                    state.panelCollapsed = false;
                }
            }
            if (UObject* text = state.text.Alive() ? state.text.widget : nullptr)
            {
                SetPanelPosition(text, right, top + 26.0);
                if (row.hidden) continue;
                SetTextWidget(text, row.text);
            }

            // Полоска здоровья под текстом
            if (row.health < 0)
            {
                state.bar.Remove();
                state.shown = state.trail = state.setShown = state.setTrail = -1.0f;
                continue;
            }
            if (!state.bar.Alive())
            {
                state.bar.widget = CreateHealthBar(controller, FVector2D{ 200.0, 14.0 });
                if (state.bar.widget)
                {
                    state.bar.index = state.bar.widget->Index;
                    SetWidgetOpacity(state.bar.widget, state.opacity);
                    state.setShown = state.setTrail = -1.0f;
                }
            }
            // Текст субтитра стоит по центру своего виджета (900 × масштаб у правого края) — полоску ставим под центр текста;
            // у текста свой отступ снизу (~80 единиц до уменьшения, автотест 10.11)
            if (UObject* bar = state.bar.Alive() ? state.bar.widget : nullptr)
                SetPanelPosition(bar, right - 450.0 * PanelTextScale, top + 26.0 - 80.0 * PanelTextScale + 2.0);
        }
    }

    int StreamingSourceCompleted(AActor* source)
    {
        if (!source || !source->IsA(AStreamingSource::StaticClass())) return -1;
        Params::StreamingSource_IsStreamingCompleted params{};
        Call(source, "StreamingSource", "IsStreamingCompleted", &params);
        return params.ReturnValue ? 1 : 0;
    }

    bool TriggerPairedAnimation(AActor* instigator, AActor* participant, UObject* instigatorMontage, UObject* participantMontage)
    {
        UClass* library = BlueprintClass("BPFL_Utility_C");
        UFunction* function = library && library->ClassDefaultObject
            ? FindFunctionCached(library->ClassDefaultObject, "BPFL_Utility_C", "TriggerPairedAnimation") : nullptr;
        if (!library || !function || !library->ClassDefaultObject)
        {
            Log("захват: BPFL_Utility_C.TriggerPairedAnimation не найдена (%s)", library ? "нет функции" : "нет класса");
            return false;
        }
        Params::BPFL_Utility_C_TriggerPairedAnimation params{};
        params.Instigator = instigator;
        params.Participant = participant;
        params.InstigatorMontage = static_cast<UAnimMontage*>(instigatorMontage);
        params.ParticipantMontage = static_cast<UAnimMontage*>(participantMontage);
        params.__WorldContext = participant;
        library->ClassDefaultObject->ProcessEvent(function, &params);
        return true;
    }

    std::vector<AActor*> CinematicPlayers(APawn* context)
    {
        std::vector<AActor*> result;
        UObject* cls = LoadAsset("/Game/Sparta/Core/World/FogArea/BP_CinematicPlayer.BP_CinematicPlayer_C");
        if (!context || !cls || !cls->IsA(UClass::StaticClass())) return result;
        TArray<AActor*> actors;  // массив заполняет движок, SDK его не освобождает — звать раз в секунду
        UGameplayStatics::GetAllActorsOfClass(context, static_cast<UClass*>(cls), &actors);
        for (int i = 0; i < actors.Num(); i++)
            if (actors[i]) result.push_back(actors[i]);
        return result;
    }

    bool CinematicPlaying(AActor* player)
    {
        // CutsceneActor (ALevelSequenceActor) создаёт PlayCutscene (CreateLevelSequencePlayer), в конце сцены его уничтожают
        UObject* sequence = player ? GetObjectProperty(player, "CutsceneActor") : nullptr;
        if (!sequence || !IsAlive(sequence, sequence->Index)) return false;
        struct { UObject* ReturnValue = nullptr; } get;
        Call(sequence, "LevelSequenceActor", "GetSequencePlayer", &get);
        if (!get.ReturnValue || !IsAlive(get.ReturnValue, get.ReturnValue->Index)) return false;
        struct { bool ReturnValue = false; } playing;
        Call(get.ReturnValue, "MovieSceneSequencePlayer", "IsPlaying", &playing);
        return playing.ReturnValue;
    }

    bool CinematicWatched(AActor* player)
    {
        if (!player) return false;
        std::string cls = player->Class->GetName();
        UFunction* function = FindFunctionCached(player, "BP_CinematicPlayer_C", "CheckForCinematicPlayed");
        if (!function) return false;
        alignas(16) uint8_t params[64] = {};  // bool ReturnValue — по смещению 0, дальше локальные функции
        player->ProcessEvent(function, params);
        return params[0] != 0;
    }

    bool StartCinematic(AActor* player)
    {
        UFunction* function = player ? FindFunctionCached(player, "BP_CinematicPlayer_C", "StartCinematicViaEvent") : nullptr;
        if (!function) return false;
        alignas(16) uint8_t params[64] = {};  // UObject* EventData = nullptr
        player->ProcessEvent(function, params);
        return true;
    }

    std::vector<AActor*> LandingAreas(APawn* context)
    {
        std::vector<AActor*> result;
        UClass* cls = BlueprintClass("BP_LandingAreaBase_C");
        if (!context || !cls) return result;
        TArray<AActor*> actors;  // массив заполняет движок, SDK его не освобождает — звать раз в секунду
        UGameplayStatics::GetAllActorsOfClass(context, cls, &actors);
        for (int i = 0; i < actors.Num(); i++)
            if (actors[i]) result.push_back(actors[i]);
        return result;
    }

    namespace
    {
        // Функция костра без параметров или с одним bool (ответ или TriggerNotify) по смещению 0; false — нет функции
        bool CallLandingArea(AActor* area, const char* name, bool arg, bool* result)
        {
            UFunction* function = area ? FindFunctionCached(area, "BP_LandingAreaBase_C", name) : nullptr;
            if (!function) return false;
            alignas(16) uint8_t params[64] = {};
            params[0] = arg ? 1 : 0;
            area->ProcessEvent(function, params);
            if (result) *result = params[0] != 0;
            return true;
        }
    }

    uint8_t LandingAreaState(AActor* area)
    {
        bool unlocked = false, cleansed = false;
        CallLandingArea(area, "IsUnlocked", false, &unlocked);
        CallLandingArea(area, "IsCleansed", false, &cleansed);
        return (unlocked ? 1 : 0) | (cleansed ? 2 : 0);
    }

    UClass* BreakableClass() { return BlueprintClass("BP_VFX_Breakable_C"); }

    bool BreakableBroken(AActor* breakable)
    {
        // Смещение IsBroken (поле базового класса BP_VFX_Breakable, у наследников то же) — один раз: зовётся для сотен предметов в секунду
        static int32_t offset = -1;
        if (offset < 0)
        {
            FProperty* prop = FindPropertyByName(breakable, "IsBroken", "BoolProperty");
            if (!prop) return false;
            offset = prop->Offset;
        }
        return *(reinterpret_cast<uint8_t*>(breakable) + offset) != 0;
    }

    std::vector<AActor*> Breakables(APawn* context)
    {
        std::vector<AActor*> result;
        UClass* cls = BreakableClass();
        if (!context || !cls) return result;
        TArray<AActor*> actors;  // массив заполняет движок, SDK его не освобождает — звать редко (по сообщению)
        UGameplayStatics::GetAllActorsOfClass(context, cls, &actors);
        for (int i = 0; i < actors.Num(); i++)
            if (actors[i]) result.push_back(actors[i]);
        return result;
    }

    void* FunctionParam(UObject* function, void* params, const char* name)
    {
        if (!function || !params || !function->IsA(UStruct::StaticClass())) return nullptr;
        for (FField* field = static_cast<UStruct*>(function)->ChildProperties; field; field = field->Next)
            if (field->Name.ToString() == name) return static_cast<uint8_t*>(params) + static_cast<FProperty*>(field)->Offset;
        return nullptr;
    }

    namespace
    {
        // Расколоть геометрию разбитого предмета: по сообщению игра лишь включала обломки и снимала коллизию, а куски так и
        // стояли целыми (18.11 через Steam: «визуально не ломаются») — рассыпать все кластеры, как от сильного удара
        void CrumbleBreakable(AActor* breakable)
        {
            UObject* collection = GetObjectProperty(breakable, "GeometryCollection");
            if (!collection) return;
            Call(collection, "GeometryCollectionComponent", "RemoveAllAnchors", nullptr);
            Call(collection, "GeometryCollectionComponent", "CrumbleActiveClusters", nullptr);
        }
    }

    bool BreakBreakable(AActor* breakable, AActor* instigator, const float location[3])
    {
        // Как от удара: FilteredHit (поля физики раскалывают геометрию — предмет разлетается). Одним CustomBreak предмет
        // только терял коллизию, а целым оставался на виду (17.11, через Steam). Не раскололся — запасной CustomBreak
        if (UFunction* hitFn = breakable ? FindFunctionCached(breakable, "BP_VFX_Breakable_C", "FilteredHit") : nullptr)
        {
            alignas(16) uint8_t hitParams[256] = {};
            auto* impulse = static_cast<double*>(FunctionParam(hitFn, hitParams, "Impulse"));
            auto* at = static_cast<FVector*>(FunctionParam(hitFn, hitParams, "location"));
            auto** who = static_cast<AActor**>(FunctionParam(hitFn, hitParams, "Instigator"));
            auto* fields = static_cast<bool*>(FunctionParam(hitFn, hitParams, "GenerateFieldsOnHit"));
            auto inside = [&](void* p, size_t size) { return p && static_cast<uint8_t*>(p) + size <= hitParams + sizeof(hitParams); };
            if (inside(impulse, sizeof(double)) && inside(at, sizeof(FVector)) && inside(who, sizeof(AActor*)) && inside(fields, 1))
            {
                *impulse = 1000.0;
                *at = FVector{ location[0], location[1], location[2] };
                *who = instigator;
                *fields = true;
                breakable->ProcessEvent(hitFn, hitParams);
                if (BreakableBroken(breakable))
                {
                    CrumbleBreakable(breakable);
                    return true;
                }
            }
        }
        UFunction* function = breakable ? FindFunctionCached(breakable, "BP_VFX_Breakable_C", "CustomBreak") : nullptr;
        alignas(16) uint8_t params[1024] = {};
        if (!function) return false;
        auto* hit = static_cast<FHitResult*>(FunctionParam(function, params, "HitResult"));
        auto** who = static_cast<AActor**>(FunctionParam(function, params, "Instigator"));
        auto inside = [&](void* p, size_t size) { return p && static_cast<uint8_t*>(p) + size <= params + sizeof(params); };
        if (!inside(hit, sizeof(FHitResult)) || !inside(who, sizeof(AActor*))) return false;
        hit->bBlockingHit = true;
        hit->Location.X = hit->ImpactPoint.X = location[0];
        hit->Location.Y = hit->ImpactPoint.Y = location[1];
        hit->Location.Z = hit->ImpactPoint.Z = location[2];
        *who = instigator;
        breakable->ProcessEvent(function, params);
        CrumbleBreakable(breakable);
        return true;
    }

    bool UnlockLandingArea(AActor* area) { return CallLandingArea(area, "Unlock", true, nullptr); }
    bool SetLandingAreaRespawn(AActor* area) { return CallLandingArea(area, "SetPlayerStart", false, nullptr); }

    std::string LandingAreaUniqueId(AActor* area)
    {
        FProperty* prop = area ? FindPropertyByName(area, "UniqueID", "NameProperty") : nullptr;
        if (!prop) return {};
        std::string id = reinterpret_cast<FName*>(reinterpret_cast<uint8_t*>(area) + prop->Offset)->ToString();
        return id == "None" ? std::string() : id;
    }
    bool CleanseLandingArea(AActor* area) { return CallLandingArea(area, "Cleanse", false, nullptr); }

    bool PresetPhantomFoley(ACharacter* own, ACharacter* phantom)
    {
        auto find = [](ACharacter* c) -> USpartaCharacterFoleyComponent* {
            if (!c) return nullptr;
            UActorComponent* comp = c->GetComponentByClass(USpartaCharacterFoleyComponent::StaticClass());
            return comp ? static_cast<USpartaCharacterFoleyComponent*>(comp) : nullptr;
        };
        USpartaCharacterFoleyComponent* mine = find(own);
        USpartaCharacterFoleyComponent* theirs = find(phantom);
        if (!mine || !theirs || !mine->m_CharacterAudioData) return false;
        theirs->m_CharacterAudioData = mine->m_CharacterAudioData;
        theirs->m_bUseDynamicFoley = true;
        return true;
    }

    std::string SyncPhantomFoley(ACharacter* own, ACharacter* phantom, bool& changed)
    {
        changed = false;
        auto find = [](ACharacter* c) -> USpartaCharacterFoleyComponent* {
            if (!c) return nullptr;
            UActorComponent* comp = c->GetComponentByClass(USpartaCharacterFoleyComponent::StaticClass());
            return comp ? static_cast<USpartaCharacterFoleyComponent*>(comp) : nullptr;
        };
        auto text = [](USpartaCharacterFoleyComponent* f) -> std::string {
            if (!f) return "компонента нет";
            char buf[256];
            snprintf(buf, sizeof(buf), "активно %d, тик %d, динамическое %d, нужны данные %d, данные %s, персонаж %s, меш %s",
                f->IsActive() ? 1 : 0, f->IsComponentTickEnabled() ? 1 : 0, f->m_bUseDynamicFoley ? 1 : 0, f->bRequireAudioData ? 1 : 0,
                f->m_CharacterAudioData ? f->m_CharacterAudioData->GetName().c_str() : "нет",
                f->m_OwningCharacter ? "есть" : "нет", f->m_SkeletalMeshComponent ? "есть" : "нет");
            return buf;
        };
        USpartaCharacterFoleyComponent* mine = find(own);
        USpartaCharacterFoleyComponent* theirs = find(phantom);
        std::string before = "свой — " + text(mine) + "; фантом — " + text(theirs);
        if (mine && theirs)
        {
            if (mine->m_CharacterAudioData && theirs->m_CharacterAudioData != mine->m_CharacterAudioData)
            {
                theirs->m_CharacterAudioData = mine->m_CharacterAudioData;
                changed = true;
            }
            if (theirs->m_bUseDynamicFoley != mine->m_bUseDynamicFoley)
            {
                theirs->m_bUseDynamicFoley = mine->m_bUseDynamicFoley;
                changed = true;
            }
            if (mine->IsActive() && !theirs->IsActive())
            {
                theirs->Activate(true);
                changed = true;
            }
            if (mine->IsComponentTickEnabled() && !theirs->IsComponentTickEnabled())
            {
                theirs->SetComponentTickEnabled(true);
                changed = true;
            }
        }
        return before;
    }

    std::string CharacterProbeText(ACharacter* character)
    {
        if (!character) return "нет";
        auto material = [](UMaterialInterface* m) -> std::string
        {
            if (!m) return "-";
            std::string name = m->GetName();
            if (m->IsA(UMaterialInstance::StaticClass()))
                if (UMaterialInterface* parent = static_cast<UMaterialInstance*>(m)->Parent) name += "<" + parent->GetName();
            return name;
        };
        char buf[384];
        FVector v = character->GetVelocity();
        snprintf(buf, sizeof(buf), "скрыт %d, замедление %.2f, ввод движения выключен %d", character->bHidden ? 1 : 0,
            character->CustomTimeDilation, character->IsMoveInputIgnored() ? 1 : 0);
        std::string out = buf;
        if (UCharacterMovementComponent* move = character->CharacterMovement)
        {
            snprintf(buf, sizeof(buf), "; движение: режим %d, тик %d, активно %d, предел %.0f, скорость %.0f",
                static_cast<int>(move->MovementMode), move->IsComponentTickEnabled() ? 1 : 0, move->IsActive() ? 1 : 0,
                move->MaxWalkSpeed, std::sqrt(v.X * v.X + v.Y * v.Y));
            out += buf;
        }
        USkeletalMeshComponent* mesh = character->Mesh;
        if (!mesh) return out + "; меша нет";
        snprintf(buf, sizeof(buf), "; меш: виден %d, скрыт в игре %d, тик %d, пауза анимации %d, без обновления скелета %d, тик вне экрана %d",
            mesh->bVisible ? 1 : 0, mesh->bHiddenInGame ? 1 : 0, mesh->IsComponentTickEnabled() ? 1 : 0, mesh->bPauseAnims ? 1 : 0,
            mesh->bNoSkeletonUpdate ? 1 : 0, static_cast<int>(mesh->VisibilityBasedAnimTickOption));
        out += buf;
        out += "; анимация ";
        out += mesh->AnimScriptInstance && mesh->AnimScriptInstance->Class ? mesh->AnimScriptInstance->Class->GetName() : std::string("-");
        out += ", слои:";
        for (int i = 0; i < mesh->LinkedInstances.Num() && i < 8; i++)
            if (UAnimInstance* layer = mesh->LinkedInstances[i]) out += " " + (layer->Class ? layer->Class->GetName() : std::string("?"));
        out += "; материалы:";
        for (int32_t i = 0; i < mesh->GetNumMaterials() && i < 6; i++) out += " " + material(mesh->GetMaterial(i));
        out += "; наложение " + material(mesh->OverlayMaterial);
        std::string tags = OwnedTagsText(character);
        if (tags.size() > 400) tags = tags.substr(0, 400) + "…";
        return out + "; теги: " + tags;
    }

    bool BeginWorldReset(UObject* context)
    {
        // Как экран смерти (WBP_DeathScreen.ResetWorld): BP_WorldGenSubsystem.BeginWorldReset — мир заново, игрок у своего костра
        UClass* cls = BlueprintClass("BP_WorldGenSubsystem_C");
        UObject* subsystem = cls && context ? USubsystemBlueprintLibrary::GetWorldSubsystem(context, cls) : nullptr;
        UFunction* function = subsystem ? subsystem->Class->GetFunction("BP_WorldGenSubsystem_C", "BeginWorldReset") : nullptr;
        if (!function) return false;
        subsystem->ProcessEvent(function, nullptr);
        return true;
    }

    bool TriggerPairedParticipantOnly(AActor* instigator, AActor* participant, UObject* participantMontage)
    {
        UClass* library = BlueprintClass("BPFL_Utility_C");
        UFunction* function = library && library->ClassDefaultObject
            ? FindFunctionCached(library->ClassDefaultObject, "BPFL_Utility_C", "TriggerPairedParticipantOnly") : nullptr;
        if (!library || !function || !library->ClassDefaultObject || !participantMontage ||
            !participantMontage->IsA(UAnimMontage::StaticClass()))
            return false;
        Params::BPFL_Utility_C_TriggerPairedParticipantOnly params{};
        params.Instigator = instigator;
        params.Participant = participant;
        params.ParticipantMontage = static_cast<UAnimMontage*>(participantMontage);
        params.__WorldContext = participant;
        library->ClassDefaultObject->ProcessEvent(function, &params);
        return true;
    }

    std::string CharacterIdText(AActor* actor)
    {
        // BPI_GenericCharacter.GetCharacterID — блупринтовая, у каждого класса своя: ищем по цепочке классов
        if (!actor) return "нет";
        for (UStruct* cls = actor->Class; cls; cls = cls->SuperStruct)
        {
            UFunction* function = actor->Class->GetFunction(cls->GetName().c_str(), "GetCharacterID");
            if (!function) continue;
            struct { FGameplayTag ReturnValue; } params{};
            actor->ProcessEvent(function, &params);
            return params.ReturnValue.TagName.ToString() + " (" + cls->GetName() + ")";
        }
        return "функции нет";
    }

    std::string OwnedTagsText(AActor* actor)
    {
        if (!actor || !actor->IsA(ASpartaCharacter::StaticClass())) return " (не персонаж Sparta)";
        // Функция интерфейса: в цепочке классов персонажа её нет, берём у самого интерфейса (exec-обёртка сама находит адрес интерфейса)
        static UFunction* function = [] {
            UClass* iface = UObject::FindClassFast("GameplayTagAssetInterface");
            return iface ? iface->GetFunction("GameplayTagAssetInterface", "BP_GetOwnedGameplayTags") : nullptr;
        }();
        if (!function) return " (функция GameplayTagAssetInterface.BP_GetOwnedGameplayTags не найдена)";
        Params::GameplayTagAssetInterface_BP_GetOwnedGameplayTags params{};
        auto flags = function->FunctionFlags;
        function->FunctionFlags |= static_cast<EFunctionFlags>(0x400);
        actor->ProcessEvent(function, &params);
        function->FunctionFlags = flags;
        std::string text;
        for (const FGameplayTag& tag : params.ReturnValue.GameplayTags) text += " " + tag.TagName.ToString();
        return text;
    }

    std::vector<std::string> ActiveCueTags(APawn* pawn)
    {
        std::vector<std::string> tags;
        if (!pawn || !pawn->IsA(ASpartaCharacter::StaticClass())) return tags;
        auto* asc = static_cast<UAbilitySystemComponent*>(static_cast<ASpartaCharacter*>(pawn)->AbilitySystemComponent);
        if (!asc) return tags;
        auto& cues = asc->ActiveGameplayCues.GameplayCues;
        for (int i = 0; i < cues.Num(); i++) tags.push_back(cues[i].GameplayCueTag.TagName.ToString());
        return tags;
    }

    namespace
    {
        UABP_AI_Humanoid_C* HumanoidAnim(ACharacter* enemy)
        {
            UAnimInstance* anim = enemy && enemy->Mesh ? enemy->Mesh->GetAnimInstance() : nullptr;
            UClass* cls = UABP_AI_Humanoid_C::StaticClass();  // класс блупринта: его может ещё не быть
            return anim && cls && anim->IsA(cls) ? static_cast<UABP_AI_Humanoid_C*>(anim) : nullptr;
        }
    }

    UObject* EnemyIdleAnimation(ACharacter* enemy)
    {
        UABP_AI_Humanoid_C* anim = HumanoidAnim(enemy);
        return anim ? reinterpret_cast<UObject*>(anim->ActiveIdleAnimation) : nullptr;
    }

    void SetEnemyIdleAnimation(ACharacter* enemy, const std::string& path)
    {
        UABP_AI_Humanoid_C* anim = HumanoidAnim(enemy);
        UObject* idle = anim ? LoadAsset(path) : nullptr;
        if (!idle) return;
        Params::ABP_AI_Humanoid_C_UpdateEnemyIdle params{};
        params.Animation = reinterpret_cast<UAnimSequenceBase*>(idle);
        Call(anim, "ABP_AI_Humanoid_C", "UpdateEnemyIdle", &params);
    }

    // Монтаж с CSAnimNotifyState_SetCameraState (добивание) на фантоме включает это состояние у нашей камеры
    void RemoveAnimationCameraState(APawn* own)
    {
        if (!own || !own->Controller || !own->Controller->IsA(APlayerController::StaticClass())) return;
        auto* controller = static_cast<APlayerController*>(own->Controller);
        UObject* state = LoadAsset("/Game/Sparta/Core/Camera/CameraStates/CameraState_Animation.CameraState_Animation_C");
        if (!controller->PlayerCameraManager || !state || !state->IsA(UClass::StaticClass())) return;
        Params::CSCameraManager_RemoveAllCameraStatesByClass remove{};
        remove.CameraState = static_cast<UClass*>(state);
        Call(controller->PlayerCameraManager, "CSCameraManager", "RemoveAllCameraStatesByClass", &remove);
    }

    std::vector<UClass*> MontageCameraStates(UObject* montage)
    {
        std::vector<UClass*> states;
        if (!montage || !montage->IsA(UAnimMontage::StaticClass())) return states;
        auto add = [&](UClass* state) {
            if (state && std::find(states.begin(), states.end(), state) == states.end()) states.push_back(state);
        };
        auto& notifies = static_cast<UAnimMontage*>(montage)->Notifies;
        for (int32 i = 0; i < notifies.Num(); i++)
        {
            const FAnimNotifyEvent& event = notifies[i];
            if (event.NotifyStateClass && event.NotifyStateClass->IsA(UCSAnimNotifyState_SetCameraState::StaticClass()))
                add(static_cast<UCSAnimNotifyState_SetCameraState*>(event.NotifyStateClass)->State);
            if (event.Notify && event.Notify->IsA(UCSAnimNotify_SetCameraState::StaticClass()))
                add(static_cast<UCSAnimNotify_SetCameraState*>(event.Notify)->State);
        }
        return states;
    }

    int MarkCameraNotifiesPlayerOnly(UObject* montage)
    {
        // Метки камеры (нативные, мимо ProcessEvent) монтажа фантома включали состояние у НАШЕЙ камеры; мод потом снимал его по классу
        // и срывал так же своё (прыжок с обрыва, удар в прыжке — камера оставалась на месте, 15.11). Флаг «только персонаж игрока»:
        // фантом — ASpartaAICharacter, игра сама не применит метку к нему; свой персонаж (ASpartaPlayerCharacter) — как прежде
        int changed = 0;
        if (!montage || !montage->IsA(UAnimMontage::StaticClass())) return 0;
        auto& notifies = static_cast<UAnimMontage*>(montage)->Notifies;
        for (int32 i = 0; i < notifies.Num(); i++)
        {
            const FAnimNotifyEvent& event = notifies[i];
            if (event.NotifyStateClass && event.NotifyStateClass->IsA(UCSAnimNotifyState_SetCameraState::StaticClass()))
            {
                auto* state = static_cast<UCSAnimNotifyState_SetCameraState*>(event.NotifyStateClass);
                if (!state->bOnlyIfPlayerCharacter) { state->bOnlyIfPlayerCharacter = true; changed++; }
            }
            if (event.Notify && event.Notify->IsA(UCSAnimNotify_SetCameraState::StaticClass()))
            {
                auto* notify = static_cast<UCSAnimNotify_SetCameraState*>(event.Notify);
                if (!notify->bOnlyIfPlayerCharacter) { notify->bOnlyIfPlayerCharacter = true; changed++; }
            }
        }
        return changed;
    }

    float MontageLength(UObject* montage)
    {
        return montage && montage->IsA(UAnimMontage::StaticClass()) ? static_cast<UAnimMontage*>(montage)->SequenceLength : 0.0f;
    }

    std::vector<std::string> RemoveRemoteCameraStates(APawn* own, const std::vector<std::pair<UClass*, int32_t>>& states, bool keepOwn)
    {
        std::vector<std::string> removed;
        if (!own || !own->Controller || !own->Controller->IsA(APlayerController::StaticClass())) return removed;
        APlayerCameraManager* base = static_cast<APlayerController*>(own->Controller)->PlayerCameraManager;
        if (!base || !base->IsA(ACSCameraManager::StaticClass())) return removed;
        auto* manager = static_cast<ACSCameraManager*>(base);
        // Не трогаем постоянные состояния камеры и те, что сейчас нужны своему монтажу (его признак читаем прямо сейчас:
        // в этом кадре монтаж мог только начаться)
        std::vector<UClass*> keep{ manager->DefaultCameraState };
        for (int32 i = 0; i < manager->InitialCameraStates.Num(); i++) keep.push_back(manager->InitialCameraStates[i]);
        if (keepOwn && own->IsA(ACharacter::StaticClass()) && static_cast<ACharacter*>(own)->Mesh)
            if (UAnimInstance* anim = static_cast<ACharacter*>(own)->Mesh->GetAnimInstance())
                for (UClass* state : MontageCameraStates(anim->GetCurrentActiveMontage())) keep.push_back(state);
        for (const auto& [state, index] : states)
        {
            if (!IsAlive(state, index) || std::find(keep.begin(), keep.end(), state) != keep.end()) continue;
            bool active = false;
            for (int32 i = 0; i < manager->CameraStack.Num() && !active; i++)
                active = manager->CameraStack[i] && manager->CameraStack[i]->Class == state;
            if (!active) continue;
            Params::CSCameraManager_RemoveAllCameraStatesByClass remove{};
            remove.CameraState = state;
            Call(manager, "CSCameraManager", "RemoveAllCameraStatesByClass", &remove);
            removed.push_back(state->GetName());
        }
        return removed;
    }

    void PrepareSpectateCamera(APawn* own)
    {
        ReleaseLockOn(own);
        if (!own || !own->Controller || !own->Controller->IsA(APlayerController::StaticClass())) return;
        auto* controller = static_cast<APlayerController*>(own->Controller);
        UObject* state = LoadAsset("/Game/Sparta/Core/Camera/CameraStates/CameraState_Death.CameraState_Death_C");
        if (controller->PlayerCameraManager && state && state->IsA(UClass::StaticClass()))
        {
            Params::CSCameraManager_RemoveAllCameraStatesByClass remove{};
            remove.CameraState = static_cast<UClass*>(state);
            Call(controller->PlayerCameraManager, "CSCameraManager", "RemoveAllCameraStatesByClass", &remove);
        }
        Params::WidgetBlueprintLibrary_SetInputMode_GameOnly input{};
        input.PlayerController = controller;
        Call(UWidgetBlueprintLibrary::GetDefaultObj(), "WidgetBlueprintLibrary", "SetInputMode_GameOnly", &input);
    }

    void SetWidgetVisible(UObject* widget, bool visible)
    {
        Params::Widget_SetVisibility params{};
        params.InVisibility = visible ? ESlateVisibility::Visible : ESlateVisibility::Collapsed;
        Call(widget, "Widget", "SetVisibility", &params);
    }

    int32_t NameIndex(const std::string& name)
    {
        return MakeName(name).ComparisonIndex;
    }

    void SetGameplayTag(FGameplayTag& tag, const std::string& name)
    {
        tag.TagName = MakeName(name);
    }

    void PayloadEffectContext(UObject* payload, UObject* sourceAsc, AActor* causer, const FHitResult& hit, void* out)
    {
        Params::SpartaHitPayload_CreateGameplayEffectContextHandle params{};
        params.SourceASC = static_cast<UAbilitySystemComponent*>(sourceAsc);
        params.DamageCauser = causer;
        params.HitResult = hit;
        Call(payload, "SpartaHitPayload", "CreateGameplayEffectContextHandle", &params);
        // Как в MakeEffectContext: ручку (TSharedPtr) забираем как есть
        memcpy(out, &params.ReturnValue, sizeof(params.ReturnValue));
        memset(&params.ReturnValue, 0, sizeof(params.ReturnValue));
    }

    void MakeEffectContext(UObject* asc, void* out)
    {
        Params::AbilitySystemComponent_MakeEffectContext params{};
        Call(asc, "AbilitySystemComponent", "MakeEffectContext", &params);
        // Ручка — TSharedPtr: копируем как есть, одна ссылка остаётся «висеть» (утечка контекста — допустимо)
        memcpy(out, &params.ReturnValue, sizeof(params.ReturnValue));
        memset(&params.ReturnValue, 0, sizeof(params.ReturnValue));
    }

    std::string AttachSocket(ASpartaWeapon* weapon)
    {
        USceneComponent* root = weapon->RootComponent;
        return root ? root->GetAttachSocketName().ToString() : "";
    }

    void AttachWeapon(ASpartaWeapon* weapon, ACharacter* character, const std::string& socket)
    {
        if (!weapon || !character || !character->Mesh) return;
        weapon->K2_AttachToComponent(character->Mesh, MakeName(socket), EAttachmentRule::SnapToTarget,
            EAttachmentRule::SnapToTarget, EAttachmentRule::KeepRelative, false);
    }

    ASpartaWeapon* WeaponInHand(UWeaponsComponent* weapons)
    {
        Params::WeaponsComponent_GetWeaponInHand params{};
        Call(weapons, "WeaponsComponent", "GetWeaponInHand", &params);
        return params.ReturnValue;
    }

    void RemoveAllWeapons(UWeaponsComponent* weapons)
    {
        Call(weapons, "WeaponsComponent", "RemoveAllWeapons", nullptr);
    }

    ASpartaWeapon* SpawnAndEquipWeapon(UWeaponsComponent* weapons, UClass* weaponClass)
    {
        Params::WeaponsComponent_SpawnAndEquipWeaponOfClass params{};
        params.WeaponClass = weaponClass;
        Call(weapons, "WeaponsComponent", "SpawnAndEquipWeaponOfClass", &params);
        return params.ReturnValue;
    }

    std::string PathName(const UObject* object)
    {
        return object ? UKismetSystemLibrary::GetPathName(object).ToString() : "";
    }

    bool IsAlive(const UObject* object, int32_t index)
    {
        if (!object || UObject::GObjects->GetByIndex(index) != object) return false;
        // Ячейка таблицы объектов указывает на объект и после его уничтожения — пока сборщик мусора не освободит память
        // (уничтоженный актор, ассет после BeginDestroy). Такой объект трогать нельзя: вылет 15.11 (см. LoadAsset)
        constexpr uint32_t dead = static_cast<uint32_t>(EObjectFlags::BeginDestroyed) | static_cast<uint32_t>(EObjectFlags::FinishDestroyed) |
            static_cast<uint32_t>(EObjectFlags::MirroredGarbage);
        return (static_cast<uint32_t>(object->Flags) & dead) == 0;
    }

    // Каждый раз через движок, без своего кэша указателей. Кэш (указатель + индекс) отдавал ассет, который сборщик мусора
    // уже списал: 15.11 после общей смерти (сброс мира) новый фантом получил такой меш — исключение в моде сразу после
    // «фантом создан» и вылет игры в ту же секунду (USkeletalMeshComponent::RecalcRequiredBones, меш без скелета, чтение 0x28;
    // dump\manual\20261115-crash). Движок уже загруженный ассет находит по пути быстро и списанных не отдаёт
    UObject* LoadAsset(const std::string& path)
    {
        if (path.empty()) return nullptr;
        std::wstring wide(path.begin(), path.end());  // пути ассетов — ASCII
        FSoftObjectPath softPath = UKismetSystemLibrary::MakeSoftObjectPath(FString(wide.c_str()));
        UObject* object = UKismetSystemLibrary::LoadAsset_Blocking(UKismetSystemLibrary::Conv_SoftObjPathToSoftObjRef(softPath));
        if (!object)
        {
            if (FailedAssets.insert(path).second) Log("не удалось загрузить %s", path.c_str());
            return nullptr;
        }
        return IsAlive(object, object->Index) ? object : nullptr;
    }

    namespace
    {
        // Функция по имени где-нибудь в цепочке классов объекта (блупринты, интерфейсы)
        UFunction* FindFunctionInChain(UObject* object, const char* name)
        {
            UFunction* function = nullptr;
            for (UStruct* c = object ? object->Class : nullptr; c && !function; c = c->SuperStruct)
                function = object->Class->GetFunction(c->GetName().c_str(), name);
            return function;
        }

        // Образец класса библиотеки блупринтов (BPFL_*): её статические функции зовутся на нём с __WorldContext
        UObject* LibraryObject(const char* className)
        {
            UClass* cls = UObject::FindClassFast(className);
            return cls ? cls->ClassDefaultObject : nullptr;
        }
    }

    std::string NavigableId(UObject* widget)
    {
        UFunction* function = FindFunctionInChain(widget, "GetNavigableOptionalID");
        if (!function) return "";
        alignas(16) uint8_t params[64] = {};
        widget->ProcessEvent(function, params);
        return reinterpret_cast<FName*>(params)->ToString();  // ReturnValue — по смещению 0
    }

    UObject* OpenLandingMenu()
    {
        UClass* cls = BlueprintClass("WBP_MGT_LandingArea_C");  // класс грузится с первым меню
        if (!cls) return nullptr;
        for (int i = 0; i < UObject::GObjects->Num(); i++)
        {
            UObject* object = UObject::GObjects->GetByIndex(i);
            if (!object || object->Class != cls || object->IsDefaultObject()) continue;
            Params::Widget_IsInViewport params{};
            Call(object, "Widget", "IsInViewport", &params);
            if (params.ReturnValue) return object;
        }
        return nullptr;
    }

    bool WidgetShown(UObject* widget)
    {
        if (!widget || !widget->IsA(UWidget::StaticClass())) return false;
        Params::Widget_GetVisibility params{};
        Call(widget, "Widget", "GetVisibility", &params);
        ESlateVisibility visibility = params.ReturnValue;
        return visibility != ESlateVisibility::Collapsed && visibility != ESlateVisibility::Hidden;
    }

    bool ConfirmLandingOption(UObject* menu, const std::string& id, uint8_t input)
    {
        // Кнопки меню — свойства WBP_Button_<id> (Leave, Dungeon, HUB, FastTravel…); нажатие — то же событие списка, что от игрока
        UObject* button = GetObjectProperty(menu, ("WBP_Button_" + id).c_str());
        UFunction* function = FindFunctionInChain(menu,
            "BndEvt__WBP_MGT_LandingArea_VerticalBox_Menu_Options_K2Node_ComponentBoundEvent_8_OnNavigableConfirmed__DelegateSignature");
        if (!button || !function || NavigableId(button) != id) return false;
        int32_t index = 0;
        if (UObject* box = GetObjectProperty(menu, "VerticalBox_Beacon_Options"); box && box->IsA(UPanelWidget::StaticClass()))
        {
            Params::PanelWidget_GetChildrenCount count{};
            Call(box, "PanelWidget", "GetChildrenCount", &count);
            for (int32_t i = 0; i < count.ReturnValue; i++)
            {
                Params::PanelWidget_GetChildAt child{};
                child.Index_0 = i;
                Call(box, "PanelWidget", "GetChildAt", &child);
                if (child.ReturnValue == button) index = i;
            }
        }
        alignas(16) uint8_t params[32] = {};
        *reinterpret_cast<UObject**>(params) = button;      // NavigableWidget
        *reinterpret_cast<int32_t*>(params + 8) = index;     // NavigableIndex
        params[12] = input;                                  // Input (EInterfaceInput)
        menu->ProcessEvent(function, params);
        return true;
    }

    std::string RespawnPlayerStart(UObject* context)
    {
        UObject* library = LibraryObject("BPFL_SaveLoad_C");
        UFunction* function = library ? library->Class->GetFunction("BPFL_SaveLoad_C", "GetRespawnPlayerStart") : nullptr;
        if (!function || !context) return "";
        alignas(16) uint8_t params[64] = {};
        *reinterpret_cast<UObject**>(params) = context;                       // __WorldContext
        library->ProcessEvent(function, params);
        if (!params[8]) return "";                                             // Success
        return reinterpret_cast<FName*>(params + 0xC)->ToString();            // ReturnValue
    }

    bool SetRespawnPlayerStart(UObject* context, const std::string& playerStart)
    {
        UObject* library = LibraryObject("BPFL_SaveLoad_C");
        UFunction* function = library ? library->Class->GetFunction("BPFL_SaveLoad_C", "SetRespawnPlayerStart") : nullptr;
        if (!function || !context || playerStart.empty()) return false;
        alignas(16) uint8_t params[64] = {};
        *reinterpret_cast<FName*>(params) = MakeName(playerStart);            // Value
        params[8] = 0;                                                         // Save — сохраняем отдельно, как меню
        *reinterpret_cast<UObject**>(params + 0x10) = context;                // __WorldContext
        library->ProcessEvent(function, params);
        return RespawnPlayerStart(context) == playerStart;
    }

    bool FastTravelTo(APawn* pawn, const std::string& playerStart)
    {
        // Как меню (WBP_MGT_FastTravel.HandleOptionConfirmed): сброс точки подземелья, точка возрождения, сохранение,
        // способность GA_Traversal_FastTravel_HUB (затемнение, экран загрузки, BP_WorldGenSubsystem.BeginWorldReset)
        UObject* library = LibraryObject("BPFL_SaveLoad_C");
        if (!pawn || !library) return false;
        if (UFunction* reset = library->Class->GetFunction("BPFL_SaveLoad_C", "ResetDungeonRespawn"))
        {
            alignas(16) uint8_t params[64] = {};
            *reinterpret_cast<UObject**>(params) = pawn;
            library->ProcessEvent(reset, params);
        }
        if (!SetRespawnPlayerStart(pawn, playerStart))
        {
            Log("перенос: точка %s не принята игрой", playerStart.c_str());
            return false;
        }
        if (UFunction* save = library->Class->GetFunction("BPFL_SaveLoad_C", "SaveGame"))
        {
            alignas(16) uint8_t params[64] = {};
            params[0] = 0;                                                     // Save_Asynchronously
            *reinterpret_cast<UObject**>(params + 8) = pawn;
            library->ProcessEvent(save, params);
        }
        UObject* ability = LoadAsset("/Game/Sparta/Core/Player/Ability/Traversal/GA_Traversal_FastTravel_HUB.GA_Traversal_FastTravel_HUB_C");
        UObject* narrative = LibraryObject("BPFL_Narrative_C");
        UFunction* activate = narrative ? narrative->Class->GetFunction("BPFL_Narrative_C", "ActivateAbilityOnce") : nullptr;
        if (ability && ability->IsA(UClass::StaticClass()) && activate)
        {
            alignas(16) uint8_t params[64] = {};
            *reinterpret_cast<UObject**>(params) = ability;                    // AbilityClass
            *reinterpret_cast<UObject**>(params + 8) = pawn;                   // __WorldContext
            narrative->ProcessEvent(activate, params);
            return true;
        }
        Log("перенос: способности быстрого перемещения нет — сброс мира напрямую");
        return BeginWorldReset(pawn);
    }

    // Подсистема сохранений (CL99887, разведка 19.11): +0x135 — флаг SetPreventFurtherSaves, его проверяет общая функция записи
    // (SaveToDisk, AutoSave, SaveSession, запись при выгрузке уровня); загрузчик слота при каждой загрузке уровня его обнуляет
    constexpr size_t PreventSavesOffset = 0x135;

    int KeepSavesBlocked(UObject* context)
    {
        if (!context) return -1;
        UObject* subsystem = USubsystemBlueprintLibrary::GetGameInstanceSubsystem(context, USpartaSaveSubSystem::StaticClass());
        if (!subsystem) return -1;
        if (reinterpret_cast<uint8_t*>(subsystem)[PreventSavesOffset]) return 0;
        struct { bool bPreventSaving; } params{ true };
        Call(subsystem, "SpartaSaveSubSystem", "SetPreventFurtherSaves", &params);
        return reinterpret_cast<uint8_t*>(subsystem)[PreventSavesOffset] ? 1 : -1;
    }

    namespace
    {
        // Компонент призрака фантома (BPC_GhostFX). Имя свойства в блупринте — с пробелами (в SDK Dumper-7 — Ghost_VFX_Component)
        UObject* GhostComponent(ACharacter* phantom)
        {
            UObject* ghost = GetObjectProperty(phantom, "Ghost VFX Component");
            return ghost ? ghost : GetObjectProperty(phantom, "Ghost_VFX_Component");
        }
    }

    bool SetPhantomGhost(ACharacter* phantom, bool hostile)
    {
        // Как призыв оболочки у арены: InitGhostMode = Activate компонента BPC_GhostFX + GhostModeFadeIN. Материал призыва
        // (M_Ghost_Summon) голубой, цвета у него нет (параметры только Duration, FadeDirection, Noise, StartTime); красный
        // захватчику — свой материал поверх (ApplyHostileGhostMaterial). НЕ звать GhostModeInit компонента: он перекрашивает
        // персонажа игрока (19.11 хост стал красным), а не фантома
        if (!phantom || !FindFunctionCached(phantom, "BP_Shell_Summon_C", "InitGhostMode")) return false;
        Call(phantom, "BP_Shell_Summon_C", "InitGhostMode", nullptr);
        return true;
    }

    UObject* MakeHostileGhostMaterial(ACharacter* phantom)
    {
        // Обычный призрак игры (MI_Ghost_Material_V5_Character, родитель M_Ghost_Material_V5: Hostile, ColorHostile, HostileStartTime,
        // HostileTransitionDuration) — свой экземпляр, не компонента призрака
        UObject* source = LoadAsset("/Game/Sparta/Characters/Shared/Materials/MI_Ghost_Material_V5_Character.MI_Ghost_Material_V5_Character");
        if (!phantom || !source || !source->IsA(UMaterialInterface::StaticClass())) return nullptr;
        UMaterialInstanceDynamic* material = UKismetMaterialLibrary::CreateDynamicMaterialInstance(phantom, static_cast<UMaterialInterface*>(source),
            FName(), EMIDCreationFlags::None);
        if (material) material->SetScalarParameterValue(MakeName("Hostile"), 1.0f);
        return material;
    }

    UObject* MakeFadeInGhostMaterial(ACharacter* phantom, bool hostile, float duration)
    {
        // Как BPC_GhostFX.GhostModeFadeIN: InitFadeDirection (FadeDirection = 1 — проявление) и StartFade (StartTime = GetTimeSeconds,
        // Duration) на экземпляре MI_Ghost_Material_V5_Character — материал сам растворяется во времени
        UMaterialInstanceDynamic* material = static_cast<UMaterialInstanceDynamic*>(MakeHostileGhostMaterial(phantom));
        if (!material) return nullptr;
        material->SetScalarParameterValue(MakeName("Hostile"), hostile ? 1.0f : 0.0f);
        material->SetScalarParameterValue(MakeName("FadeDirection"), 1.0f);
        material->SetScalarParameterValue(MakeName("StartTime"), UGameplayStatics::GetTimeSeconds(phantom));
        material->SetScalarParameterValue(MakeName("Duration"), duration);
        return material;
    }

    bool ProjectToNavigation(UObject* context, const double pointXYZ[3], const double extentXYZ[3], double out[3])
    {
        FVector point{ pointXYZ[0], pointXYZ[1], pointXYZ[2] }, extent{ extentXYZ[0], extentXYZ[1], extentXYZ[2] };
        UClass* navClass = UObject::FindClassFast("NavigationSystemV1");
        if (!context || !navClass || !navClass->ClassDefaultObject) return false;
        // NavigationSystemV1.K2_ProjectPointToNavigation — раскладка из NavigationSystem_parameters.hpp
        struct
        {
            UObject* WorldContextObject;
            FVector Point;
            FVector ProjectedLocation;
            UObject* NavData;
            UClass* FilterClass;
            FVector QueryExtent;
            bool ReturnValue;
            uint8_t Pad[7];
        } params{ context, point, FVector{}, nullptr, nullptr, extent, false, {} };
        Call(navClass->ClassDefaultObject, "NavigationSystemV1", "K2_ProjectPointToNavigation", &params);
        if (params.ReturnValue)
        {
            out[0] = params.ProjectedLocation.X;
            out[1] = params.ProjectedLocation.Y;
            out[2] = params.ProjectedLocation.Z;
        }
        return params.ReturnValue;
    }

    void SetMaterialScalar(UObject* material, const char* name, float value)
    {
        if (material && material->IsA(UMaterialInstanceDynamic::StaticClass()))
            static_cast<UMaterialInstanceDynamic*>(material)->SetScalarParameterValue(MakeName(name), value);
    }

    UObject* MakeTranslucentGhostMaterial(ACharacter* phantom, float opacity)
    {
        // Призрак клонов Генессы: аддитивный, без освещения, со скелетным мешем; параметры GlobalOpacity, Color, ExponentIn.
        // Призрак призыва (M_Ghost_Summon / M_Ghost_Material_V5) маскированный — полупрозрачным его не сделать (20.11)
        UObject* source = LoadAsset("/Game/Sparta/Characters/Shared/Materials/M_Ghost_Genessa.M_Ghost_Genessa");
        if (!phantom || !source || !source->IsA(UMaterialInterface::StaticClass())) return nullptr;
        UMaterialInstanceDynamic* material = UKismetMaterialLibrary::CreateDynamicMaterialInstance(phantom, static_cast<UMaterialInterface*>(source),
            FName(), EMIDCreationFlags::None);
        if (!material) return nullptr;
        material->SetScalarParameterValue(MakeName("GlobalOpacity"), opacity);
        material->SetVectorParameterValue(MakeName("Color"), FLinearColor{ 0.35f, 0.7f, 1.0f, 1.0f });  // голубой, как призыв
        return material;
    }

    bool ApplyHostileGhostMaterial(ACharacter* phantom, UObject* material)
    {
        USkeletalMeshComponent* mesh = phantom ? phantom->Mesh : nullptr;
        if (!mesh || !material || !material->IsA(UMaterialInterface::StaticClass())) return false;
        auto* m = static_cast<UMaterialInterface*>(material);
        for (int i = 0; i < mesh->GetNumMaterials(); i++)
            if (mesh->GetMaterial(i) != m) mesh->SetMaterial(i, m);
        return true;
    }

    bool HasSummonGhostMaterial(ACharacter* phantom)
    {
        USkeletalMeshComponent* mesh = phantom ? phantom->Mesh : nullptr;
        if (!mesh) return false;
        for (int i = 0; i < mesh->GetNumMaterials(); i++)
            if (UMaterialInterface* material = mesh->GetMaterial(i); material && material->GetName().find("Ghost_Summon") != std::string::npos)
                return true;
        return false;
    }

    bool SetPhantomHostile(ACharacter* phantom, bool hostile)
    {
        UObject* ghost = phantom ? GhostComponent(phantom) : nullptr;
        if (!ghost) return false;
        // Параметр Hostile материалов призрака и user.Hostile систем Niagara (BPC_GhostFX.GhostModeHostile)
        struct { bool Hostile; } params{ hostile };
        Call(ghost, "BPC_GhostFX_C", "GhostModeHostile", &params);
        return true;
    }

    bool SetCharacterTeam(ACharacter* character, const std::string& team)
    {
        if (!character || !character->IsA(ASpartaCharacter::StaticClass())) return false;
        FGameplayTag tag{};
        SetGameplayTag(tag, team);
        Call(character, "SpartaCharacter", "SetTeam", &tag);
        return true;
    }

    float BreakResistanceOf(AActor* actor)
    {
        if (!actor || !actor->IsA(ASpartaCharacter::StaticClass())) return -1.0f;
        USpartaHealthComponent* health = static_cast<ASpartaCharacter*>(actor)->HealthComponent;
        return health && health->HealthSet ? health->HealthSet->BreakResistance.CurrentValue : -1.0f;
    }

    void RestoreBreakResistance(AActor* actor)
    {
        if (!actor || !actor->IsA(ASpartaCharacter::StaticClass())) return;
        USpartaHealthComponent* health = static_cast<ASpartaCharacter*>(actor)->HealthComponent;
        if (!health || !health->HealthSet) return;
        float max = health->HealthSet->MaxBreakResistance.CurrentValue;
        if (max <= 0) return;
        health->HealthSet->BreakResistance.BaseValue = max;
        health->HealthSet->BreakResistance.CurrentValue = max;
    }

    int CanBeTargetedNow(ACharacter* character)
    {
        if (!character || !FindFunctionCached(character, "SpartaAICharacter", "CanBeTargeted")) return -1;
        alignas(16) uint8_t params[16] = {};
        Call(character, "SpartaAICharacter", "CanBeTargeted", params);
        return params[0] ? 1 : 0;
    }

    bool MatchEnemyCollision(ACharacter* phantom, std::string& info)
    {
        if (!phantom || !phantom->CapsuleComponent) return false;
        // Образец — живой враг рядом (не призыв): массив выделяет движок, SDK его не освобождает — звать редко
        TArray<AActor*> actors;
        UGameplayStatics::GetAllActorsOfClass(phantom, ASpartaAICharacter::StaticClass(), &actors);
        ACharacter* sample = nullptr;
        for (int i = 0; i < actors.Num() && !sample; i++)
            if (actors[i] && actors[i] != phantom && actors[i]->Class->GetName().find("Shell_Summon") == std::string::npos &&
                static_cast<ACharacter*>(actors[i])->CapsuleComponent)
                sample = static_cast<ACharacter*>(actors[i]);
        if (!sample) return false;
        int before = CanBeTargetedNow(phantom);
        int capsule = static_cast<int>(phantom->CapsuleComponent->GetCollisionObjectType());
        int mesh = phantom->Mesh ? static_cast<int>(phantom->Mesh->GetCollisionObjectType()) : -1;
        phantom->CapsuleComponent->SetCollisionObjectType(sample->CapsuleComponent->GetCollisionObjectType());
        if (phantom->Mesh && sample->Mesh) phantom->Mesh->SetCollisionObjectType(sample->Mesh->GetCollisionObjectType());
        char text[256];
        snprintf(text, sizeof(text), "образец %s; тип капсулы %d → %d, меша %d → %d; CanBeTargeted %d → %d (у образца %d)",
            sample->Class->GetName().c_str(), capsule, static_cast<int>(phantom->CapsuleComponent->GetCollisionObjectType()), mesh,
            phantom->Mesh ? static_cast<int>(phantom->Mesh->GetCollisionObjectType()) : -1, before, CanBeTargetedNow(phantom), CanBeTargetedNow(sample));
        info = text;
        return true;
    }

    std::string ToggleLockOnProbe(APawn* own)
    {
        auto* lock = own ? static_cast<USpartaTargetLockComponent*>(own->GetComponentByClass(USpartaTargetLockComponent::StaticClass())) : nullptr;
        if (!lock) return "нет компонента захвата";
        FGameplayTag tag{};
        struct { FGameplayTag TargetingTag; bool ReturnValue; } params{ tag, false };
        Call(lock, "SpartaTargetLockComponent", "ToggleTargetLock", &params);
        AActor* target = lock->LockedTarget;
        return target ? "захвачен " + target->GetName() : std::string("цели нет");
    }

    bool AddEnemyTargetable(ACharacter* phantom, std::string& info)
    {
        if (!phantom || phantom->GetComponentByClass(USpartaTargetableComponent::StaticClass())) return false;
        // Образец — компонент цели живого врага рядом (у врагов он есть, у призыва нет). Массив выделяет движок — звать редко
        TArray<AActor*> actors;
        UGameplayStatics::GetAllActorsOfClass(phantom, ASpartaAICharacter::StaticClass(), &actors);
        // Лучше образец с виджетом метки захвата (19.11 попалась тестовая турель без него)
        USpartaTargetableComponent* sample = nullptr;
        AActor* owner = nullptr;
        for (int i = 0; i < actors.Num() && !(sample && sample->WidgetClass); i++)
            if (actors[i] && actors[i] != phantom)
                if (auto* c = static_cast<USpartaTargetableComponent*>(actors[i]->GetComponentByClass(USpartaTargetableComponent::StaticClass()));
                    c && (!sample || c->WidgetClass))
                {
                    sample = c;
                    owner = actors[i];
                }
        if (!sample) return false;
        FTransform transform{};
        transform.Rotation.W = 1.0;
        transform.Scale3D = FVector{ 1.0, 1.0, 1.0 };
        // Отложенная доделка: настройки (класс виджета метки, размер) — до регистрации; регистрация в списке целей — при доделке
        auto* added = static_cast<USpartaTargetableComponent*>(phantom->AddComponentByClass(USpartaTargetableComponent::StaticClass(), true, transform, true));
        if (!added) return false;
        added->Space = sample->Space;
        added->WidgetClass = sample->WidgetClass;
        added->DrawSize = sample->DrawSize;
        added->LockOnRangeOverride = sample->LockOnRangeOverride;
        phantom->FinishAddComponent(added, true, transform);
        USceneComponent* parent = phantom->Mesh ? static_cast<USceneComponent*>(phantom->Mesh) : phantom->RootComponent;
        added->K2_AttachToComponent(parent, sample->AttachSocketName, EAttachmentRule::SnapToTarget, EAttachmentRule::KeepRelative,
            EAttachmentRule::KeepRelative, false);
        added->K2_SetRelativeLocation(sample->RelativeLocation, false, nullptr, true);
        char text[200];
        snprintf(text, sizeof(text), "образец %s, сокет %s, виджет %s", owner->Class->GetName().c_str(), sample->AttachSocketName.ToString().c_str(),
            sample->WidgetClass ? sample->WidgetClass->GetName().c_str() : "нет");
        info = text;
        return true;
    }

    void ApplyGhostMaterialToAttached(ACharacter* phantom, UObject* material)
    {
        if (!phantom || !material || !material->IsA(UMaterialInterface::StaticClass())) return;
        auto* m = static_cast<UMaterialInterface*>(material);
        auto paint = [&](AActor* actor) {
            // Массив выделяет движок, SDK его не освобождает — звать редко
            TArray<UActorComponent*> meshes = actor->K2_GetComponentsByClass(UMeshComponent::StaticClass());
            for (int i = 0; i < meshes.Num(); i++)
            {
                auto* component = static_cast<UMeshComponent*>(meshes[i]);
                if (!component || component == phantom->Mesh) continue;
                for (int s = 0; s < component->GetNumMaterials(); s++)
                    if (component->GetMaterial(s) != m) component->SetMaterial(s, m);
            }
        };
        paint(phantom);
        TArray<AActor*> attached;
        phantom->GetAttachedActors(&attached, true, true);
        for (int i = 0; i < attached.Num(); i++)
            if (attached[i]) paint(attached[i]);
    }

    UObject* SpawnEffectAt(UObject* context, const std::string& systemPath, const double location[3], double scale, float opacity)
    {
        UClass* library = UObject::FindClassFast("NiagaraFunctionLibrary");
        UObject* system = LoadAsset(systemPath);
        if (!context || !library || !library->ClassDefaultObject || !system) return nullptr;
        // NiagaraFunctionLibrary.SpawnSystemAtLocation — раскладка параметров из Niagara_parameters.hpp
        struct
        {
            UObject* WorldContextObject;
            UObject* SystemTemplate;
            FVector Location;
            FRotator Rotation;
            FVector Scale;
            bool bAutoDestroy;
            bool bAutoActivate;
            uint8_t PoolingMethod;
            bool bPreCullCheck;
            uint8_t Pad[4];
            UObject* ReturnValue;
        } params{ context, system, FVector{ location[0], location[1], location[2] }, FRotator{}, FVector{ scale, scale, scale }, false, true, 0, false, {}, nullptr };
        Call(library->ClassDefaultObject, "NiagaraFunctionLibrary", "SpawnSystemAtLocation", &params);
        // Параметр системы User.Opacity (у PS_GhostGlow его задаёт блупринт-владелец; без него свечение может быть прозрачным)
        if (params.ReturnValue && opacity >= 0)
        {
            struct { FName InVariableName; float InValue; } var{ MakeName("Opacity"), opacity };
            Call(params.ReturnValue, "NiagaraComponent", "SetVariableFloat", &var);
        }
        return params.ReturnValue;
    }

    void DestroyEffect(UObject* component)
    {
        if (component && component->IsA(UActorComponent::StaticClass()))
            static_cast<UActorComponent*>(component)->K2_DestroyComponent(component);
    }

    int BossesDefeated(UObject* context)
    {
        // BPFL_SaveLoad.GetPlayerSaveObjectFromCurrentSave → BP_SpartaPlayerSaveObject_C.CumulativeGloom (+0x430, SDK CL99887) — весь мрак,
        // заработанный за игру («уровень души»). TotalBossesDefeated игра не ведёт (в сохранении его нет, всегда 0 — 20.11)
        UObject* library = LibraryObject("BPFL_SaveLoad_C");
        UFunction* function = library ? library->Class->GetFunction("BPFL_SaveLoad_C", "GetPlayerSaveObjectFromCurrentSave") : nullptr;
        if (!function || !context) return -1;
        alignas(16) uint8_t params[128] = {};
        *reinterpret_cast<UObject**>(params) = context;
        library->ProcessEvent(function, params);
        UObject* save = *reinterpret_cast<UObject**>(params + 0x08);
        if (!params[0x10] || !save || !save->Class || save->Class->GetName() != "BP_SpartaPlayerSaveObject_C") return -1;
        return *reinterpret_cast<int32_t*>(reinterpret_cast<uint8_t*>(save) + 0x430);
    }

    int PlayerLevel(APawn* pawn)
    {
        if (!pawn) return -1;
        auto* exp = static_cast<UPlayerExpComponent*>(pawn->GetComponentByClass(UPlayerExpComponent::StaticClass()));
        return exp ? exp->PlayerLevel : -1;
    }
}
