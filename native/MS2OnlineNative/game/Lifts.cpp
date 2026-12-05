#include "Lifts.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#pragma warning(pop)
#include "../Log.h"
#include "Unreal.h"

using namespace SDK;

namespace game
{
    namespace
    {
        constexpr double ScanInterval = 3.0;   // с: новые лифты (подгрузка мира)
        constexpr double PollInterval = 0.1;   // с: «поехал ли»
        constexpr double RemoteEcho = 3.0;     // с: после запуска по сообщению своё «поехал» не рассылаем
        constexpr double PendingWait = 15.0;   // с: ждать подгрузки лифта, о котором пришло сообщение

        // Функция блупринта по имени — по цепочке классов (у блупринтов нет описаний в SDK: дамп снят в главном меню)
        UFunction* FindFunction(UClass* cls, const char* name)
        {
            for (UStruct* c = cls; c; c = c->SuperStruct)
                if (UFunction* f = cls->GetFunction(c->GetName().c_str(), name)) return f;
            return nullptr;
        }

        // Размер параметров функции (UFunction::ParmsSize, UE 5.6: uint16 по смещению 0xB6 — в SDK это Pad)
        uint16_t ParmsSize(UFunction* f)
        {
            return *reinterpret_cast<uint16_t*>(reinterpret_cast<uint8_t*>(f) + 0xB6);
        }

        // Вызов функции с одним bool-параметром (выход или вход) в начале блока параметров
        bool CallBool(UObject* object, UFunction* f, bool in, bool* out)
        {
            uint16_t size = ParmsSize(f);
            if (size == 0 || size > 256) return false;
            alignas(16) uint8_t params[256] = {};
            params[0] = in ? 1 : 0;
            object->ProcessEvent(f, params);
            if (out) *out = params[0] != 0;
            return true;
        }
    }

    const LiftSync::Functions& LiftSync::FunctionsOf(UClass* cls)
    {
        auto it = classes.find(cls);
        if (it != classes.end()) return it->second;
        Functions f;
        std::string name = cls->GetName();
        // Рычаги вызова (BP_Interaction_LiftCall) — с теми же функциями, но сами не ездят: их TriggerMovingActor запускает лифт
        bool candidate = (name.find("Elevator") != std::string::npos || name.find("Lift") != std::string::npos) &&
            name.find("Interaction") == std::string::npos && name.find("Lever") == std::string::npos;
        if (candidate)
        {
            f.moving = FindFunction(cls, "GetLiftMovingBool");
            f.state = FindFunction(cls, "GetLiftStateBool");
            f.trigger = FindFunction(cls, "TriggerMovingActor");
            f.lift = f.moving && f.state && f.trigger;
            if (f.lift) Log("лифты: класс %s", name.c_str());
        }
        return classes.emplace(cls, f).first->second;
    }

    void LiftSync::Scan(APawn* own)
    {
        if (!UWorld::GetWorld()) return;
        // Кандидаты — только классы, у которых в имени Elevator/Lift: проверка имени класса один раз (FunctionsOf кэширует)
        std::vector<Lift> found;
        for (int i = 0; i < UObject::GObjects->Num(); i++)
        {
            UObject* object = UObject::GObjects->GetByIndex(i);
            if (!object || object->IsDefaultObject() || !object->Class || !object->IsA(AActor::StaticClass())) continue;
            if (!FunctionsOf(object->Class).lift) continue;
            auto* actor = static_cast<AActor*>(object);
            if (!IsAlive(actor, actor->Index)) continue;
            Lift lift;
            lift.actor = actor;
            lift.index = actor->Index;
            lift.name = actor->GetName();
            auto old = std::find_if(lifts.begin(), lifts.end(), [&](const Lift& l) { return l.actor == actor && l.index == actor->Index; });
            if (old != lifts.end()) lift = *old;
            found.push_back(lift);
        }
        if (found.size() != lifts.size()) Log("лифты: в мире %zu", found.size());
        lifts = std::move(found);
    }

    bool LiftSync::Read(Lift& lift, bool& moving, bool& top)
    {
        if (!IsAlive(lift.actor, lift.index)) return false;
        const Functions& f = FunctionsOf(lift.actor->Class);
        return CallBool(lift.actor, f.moving, false, &moving) && CallBool(lift.actor, f.state, false, &top);
    }

    // Запустить лифт так же, как у другого игрока: он стоял в положении fromTop и поехал. TriggerMovingActor(TopLevelLever) — как
    // рычаг на том этаже, куда ехать: лифт едет к нему
    bool LiftSync::Start(Lift& lift, bool fromTop, double now)
    {
        bool moving = false, top = false;
        if (!Read(lift, moving, top)) return false;
        if (moving)
        {
            Log("лифты: %s у меня уже едет — не трогаю", lift.name.c_str());
            return true;
        }
        if (top != fromTop)
        {
            Log("лифты: %s у меня уже %s — не трогаю", lift.name.c_str(), top ? "наверху" : "внизу");
            return true;
        }
        lift.remoteUntil = now + RemoteEcho;
        CallBool(lift.actor, FunctionsOf(lift.actor->Class).trigger, !fromTop, nullptr);
        Log("лифты: %s запущен по другому игроку (%s)", lift.name.c_str(), fromTop ? "вниз" : "вверх");
        return true;
    }

    void LiftSync::Tick(double now, APawn* own)
    {
        if (!own) return;
        if (now - lastScan >= ScanInterval)
        {
            lastScan = now;
            Scan(own);
        }
        if (now - lastPoll < PollInterval) return;
        lastPoll = now;
        for (Lift& lift : lifts)
        {
            bool moving = false, top = false;
            if (!Read(lift, moving, top)) continue;
            // Сообщение пришло, пока лифт не был загружен
            if (auto p = pending.find(lift.name); p != pending.end())
            {
                Pending wait = p->second;
                pending.erase(p);
                if (now < wait.until && Start(lift, wait.fromTop, now)) continue;
            }
            if (lift.known && !lift.moving && moving && now > lift.remoteUntil)
            {
                // Тронулся у меня — разослать: где стоял до этого
                net::ByteWriter w;
                w.Str(lift.name);
                w.U8(lift.top ? 1 : 0);
                send(GameMsg::LiftMove, w, true, net::InvalidId);
                Log("лифты: %s поехал у меня (%s) — сообщаю", lift.name.c_str(), lift.top ? "вниз" : "вверх");
            }
            lift.moving = moving;
            if (!moving) lift.top = top;
            lift.known = true;
        }
        for (auto it = pending.begin(); it != pending.end();)
            it = now > it->second.until ? pending.erase(it) : std::next(it);
    }

    void LiftSync::OnMove(const std::string& name, bool fromTop, double now)
    {
        for (Lift& lift : lifts)
            if (lift.name == name && IsAlive(lift.actor, lift.index) && Start(lift, fromTop, now)) return;
        pending[name] = { fromTop, now + PendingWait };
        Log("лифты: %s у меня не загружен — жду до %.0f с", name.c_str(), PendingWait);
    }

    namespace
    {
        uint32_t Fnv(const std::string& text)
        {
            uint32_t h = 2166136261u;
            for (unsigned char c : text) h = (h ^ c) * 16777619u;
            return h ? h : 1;  // 0 — «не на лифте»
        }
    }

    uint32_t LiftSync::BaseOf(ACharacter* character, float rel[3])
    {
        UPrimitiveComponent* base = character ? character->BasedMovement.MovementBase : nullptr;
        AActor* owner = base ? base->GetOwner() : nullptr;
        if (!owner) return 0;
        auto lift = std::find_if(lifts.begin(), lifts.end(), [&](const Lift& l) { return l.actor == owner; });
        if (lift == lifts.end()) return 0;
        FVector at = base->K2_GetComponentLocation(), me = character->K2_GetActorLocation();
        rel[0] = static_cast<float>(me.X - at.X);
        rel[1] = static_cast<float>(me.Y - at.Y);
        rel[2] = static_cast<float>(me.Z - at.Z);
        return Fnv(lift->name + "|" + base->GetName());
    }

    bool LiftSync::BaseLocation(uint32_t id, double out[3], double now)
    {
        auto it = bases.find(id);
        if ((it == bases.end() || !IsAlive(it->second.component, it->second.index)) && now - lastBaseBuild >= 1.0)
        {
            // Компоненты всех лифтов моего мира: их немного, перебор раз в секунду, и только когда спросили неизвестный
            lastBaseBuild = now;
            bases.clear();
            for (const Lift& lift : lifts)
            {
                if (!IsAlive(lift.actor, lift.index)) continue;
                TArray<UActorComponent*> components = lift.actor->K2_GetComponentsByClass(UPrimitiveComponent::StaticClass());
                for (int i = 0; i < components.Num(); i++)
                    if (UActorComponent* c = components[i])
                        bases[Fnv(lift.name + "|" + c->GetName())] = { c, c->Index };
            }
            it = bases.find(id);
        }
        if (it == bases.end() || !IsAlive(it->second.component, it->second.index)) return false;
        FVector at = static_cast<USceneComponent*>(it->second.component)->K2_GetComponentLocation();
        out[0] = at.X;
        out[1] = at.Y;
        out[2] = at.Z;
        return true;
    }

    void LiftSync::WorldChanged()
    {
        lifts.clear();
        pending.clear();
        bases.clear();
        lastScan = -100;
    }

    void LiftSync::Reset()
    {
        WorldChanged();
    }
}
