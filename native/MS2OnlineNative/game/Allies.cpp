#include "Allies.h"
#include <windows.h>
#include <cmath>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Sparta_classes.hpp"
#pragma warning(pop)
#include "../Log.h"
#include "Unreal.h"

using namespace SDK;

namespace game
{
    namespace
    {
        constexpr double ScanInterval = 1.0;        // поиск своих союзников: перебор акторов — не чаще
        constexpr double StateInterval = 1.0 / 15;  // как у игроков и врагов
        constexpr double MontageInterval = 0.05;
        constexpr int MaxLogs = 80;

        // Классы союзников от снаряжения. Точное имя: BP_GrishaHunter_* и т. п. — обычные враги
        bool IsAllyClass(const std::string& cls)
        {
            return cls == "BP_Grisha_C";
        }

        std::string NameOf(const UObject* object)
        {
            return object ? object->GetName() : std::string("нет");
        }
    }

    bool AllySync::IsCopy(const AActor* actor) const
    {
        if (!actor) return false;
        for (const auto& [key, copy] : copies)
            if (copy.actor == actor) return true;
        return false;
    }

    bool AllySync::IsOwn(const AActor* actor) const
    {
        if (!actor) return false;
        for (const auto& [id, ally] : own)
            if (ally.actor == actor) return true;
        return false;
    }

    void AllySync::Tick(double now, APawn* ownPawn, uint8_t localId)
    {
        if (!ownPawn) return;
        if (now - lastScan >= ScanInterval)
        {
            lastScan = now;
            ScanOwn(now, ownPawn, localId);
            SendOwnLooks(now, localId);
        }
        if (now - lastMontageCheck >= MontageInterval)
        {
            lastMontageCheck = now;
            CheckOwnMontages(now, localId);
        }
        if (now - lastState >= StateInterval)
        {
            lastState = now;
            SendOwnStates(now, localId);
        }
        for (auto& [key, copy] : copies)
        {
            if (copy.actor && !IsAlive(copy.actor, copy.index))
            {
                copy.actor = nullptr;  // мир сменился или игра убрала актора
                copy.havePos = false;
            }
            if (!copy.actor)
            {
                if (!copy.interp.Ready() || now < copy.nextSpawnTry || copy.spawnTries >= 3) continue;
                copy.nextSpawnTry = now + 2.0;
                copy.spawnTries++;
                if (!SpawnCopy(copy, ownPawn)) continue;
            }
            Snapshot s;
            if (copy.interp.Sample(copy.interp.RenderTime(now), s)) DriveCharacter(copy.actor, s, copy.lastPos, copy.havePos);
        }
    }

    void AllySync::ScanOwn(double now, APawn* ownPawn, uint8_t localId)
    {
        // Пропавшие и погибшие
        for (auto it = own.begin(); it != own.end();)
        {
            Own& ally = it->second;
            bool alive = IsAlive(ally.actor, ally.index);
            bool dead = alive && ally.actor->IsA(ASpartaCharacter::StaticClass()) && static_cast<ASpartaCharacter*>(ally.actor)->HealthComponent &&
                DeathState(static_cast<ASpartaCharacter*>(ally.actor)->HealthComponent) == 2;
            if (alive && !dead)
            {
                ++it;
                continue;
            }
            if (logs++ < MaxLogs) Log("союзники: свой %d (%s) %s — сообщаю остальным", it->first, ally.cls.c_str(), alive ? "погиб" : "пропал");
            net::ByteWriter w;
            w.U8(localId);
            w.U8(it->first);
            send(GameMsg::AllyGone, w, true, net::InvalidId);
            it = own.erase(it);
        }

        TArray<AActor*> actors;  // массив заполняет движок, SDK его не освобождает — поэтому раз в секунду
        UGameplayStatics::GetAllActorsOfClass(ownPawn, ASpartaAICharacter::StaticClass(), &actors);
        for (int i = 0; i < actors.Num(); i++)
        {
            auto* actor = static_cast<ASpartaAICharacter*>(actors[i]);
            if (!actor || !actor->Class || !IsAllyClass(actor->Class->GetName()) || IsCopy(actor) || IsOwn(actor)) continue;
            if (!actor->Controller) continue;  // ещё настраивается (или чужая копия, которую мы не узнали)
            // Призван «от имени» фантома: удары гостя хост повторяет от его фантома, и предмет срабатывает ещё раз уже в мире
            // хоста. У гостя свой Гриша (его копию мы и показываем) — этот лишний
            AActor* owner = actor->Owner;
            APawn* instigator = actor->Instigator;
            bool byPhantom = isPhantom(owner) || isPhantom(instigator);
            if (logs++ < MaxLogs)
                Log("союзники: найден %s, владелец %s, зачинщик %s, контроллер %s%s", actor->GetName().c_str(), NameOf(owner).c_str(),
                    NameOf(instigator).c_str(), NameOf(actor->Controller).c_str(), byPhantom ? " — призван фантомом, убираю" : "");
            if (byPhantom)
            {
                actor->K2_DestroyActor();
                continue;
            }
            uint8_t id = nextId++;
            if (nextId == 0) nextId = 1;
            Own& ally = own[id];
            ally.actor = actor;
            ally.index = actor->Index;
            ally.cls = PathName(actor->Class);
            ally.foundAt = now;
            AllySpawnMsg msg;
            msg.owner = localId;
            msg.id = id;
            msg.cls = ally.cls;
            FVector at = actor->K2_GetActorLocation();
            msg.pos[0] = static_cast<float>(at.X);
            msg.pos[1] = static_cast<float>(at.Y);
            msg.pos[2] = static_cast<float>(at.Z);
            msg.yaw = static_cast<float>(actor->K2_GetActorRotation().Yaw);
            net::ByteWriter w;
            msg.Write(w);
            send(GameMsg::AllySpawn, w, true, net::InvalidId);
            if (logs++ < MaxLogs) Log("союзники: свой %d — %s в (%.0f, %.0f, %.0f), разослан", id, ally.cls.c_str(), at.X, at.Y, at.Z);
        }
    }

    // Вид своих союзников: призванный Гриша призрачный (материалы и аура от его «астрального» компонента), а копия у других
    // создаётся обычным Гришей (пользователь 12.11). Читаем вид трижды — материал проявляется за первые секунды
    void AllySync::SendOwnLooks(double now, uint8_t localId)
    {
        for (auto& [id, ally] : own)
        {
            if (ally.looksRead >= 3 || now < ally.foundAt + ally.looksRead * 1.5 || !IsAlive(ally.actor, ally.index)) continue;
            ally.looksRead++;
            AllyLookMsg look;
            look.owner = localId;
            look.id = id;
            ReadCharacterLook(ally.actor, look);
            net::ByteWriter fresh, last;
            look.Write(fresh);
            ally.look.Write(last);
            if (ally.lookSent && fresh.Size() == last.Size() && memcmp(fresh.Data(), last.Data(), fresh.Size()) == 0) continue;
            ally.look = look;
            ally.lookSent = true;
            SendLook(look, net::InvalidId);
            if (logs++ < MaxLogs)
            {
                std::string text;
                for (const AllyLookMsg::Slot& slot : look.slots)
                    text += " [" + slot.material.substr(slot.material.rfind('.') + 1) + ", параметров " +
                        std::to_string(slot.scalars.size() + slot.vectors.size()) + "]";
                std::string effects;
                for (const std::string& effect : look.effects) effects += " " + effect.substr(effect.rfind('.') + 1);
                Log("союзники: свой %d — вид (чтение %d): слоты%s; наложение %s, параметров %zu; эффекты%s", id, ally.looksRead, text.c_str(),
                    look.overlay.material.empty() ? "нет" : look.overlay.material.substr(look.overlay.material.rfind('.') + 1).c_str(),
                    look.overlay.scalars.size() + look.overlay.vectors.size(), effects.empty() ? " нет" : effects.c_str());
                for (const AllyLookMsg::Slot& slot : look.slots)
                    for (const auto& [name, value] : slot.scalars)
                        if (logs++ < MaxLogs) Log("союзники:   параметр %s = %.2f", name.c_str(), value);
            }
        }
    }

    void AllySync::SendLook(const AllyLookMsg& look, uint8_t to)
    {
        net::ByteWriter w;
        look.Write(w);
        if (w.Size() + net::HeaderSize > net::MaxPacketSize)
        {
            w = net::ByteWriter{};
            look.Write(w, false);  // не влезло — без параметров материалов слотов
        }
        send(GameMsg::AllyLook, w, true, to);
    }

    void AllySync::OnLook(const AllyLookMsg& msg)
    {
        auto it = copies.find({ msg.owner, msg.id });
        if (it == copies.end()) return;
        Copy& copy = it->second;
        copy.look = msg;
        copy.haveLook = true;
        if (copy.actor && IsAlive(copy.actor, copy.index))
        {
            ApplyCharacterLook(copy.actor, copy.look, copy.effects);
            if (logs++ < MaxLogs)
                Log("союзники: копия %d игрока %d — вид применён: слотов %zu, наложение %s, эффектов %zu", msg.id, msg.owner, msg.slots.size(),
                    msg.overlay.material.empty() ? "нет" : "есть", msg.effects.size());
        }
    }

    void AllySync::SendAll(uint8_t to, uint8_t localId)
    {
        for (auto& [id, ally] : own)
        {
            if (!IsAlive(ally.actor, ally.index)) continue;
            AllySpawnMsg msg;
            msg.owner = localId;
            msg.id = id;
            msg.cls = ally.cls;
            FVector at = ally.actor->K2_GetActorLocation();
            msg.pos[0] = static_cast<float>(at.X);
            msg.pos[1] = static_cast<float>(at.Y);
            msg.pos[2] = static_cast<float>(at.Z);
            msg.yaw = static_cast<float>(ally.actor->K2_GetActorRotation().Yaw);
            net::ByteWriter w;
            msg.Write(w);
            send(GameMsg::AllySpawn, w, true, to);
            if (ally.lookSent) SendLook(ally.look, to);
        }
    }

    void AllySync::SendOwnStates(double now, uint8_t localId)
    {
        for (auto& [id, ally] : own)
        {
            if (!IsAlive(ally.actor, ally.index)) continue;
            AllyStateMsg msg;
            msg.owner = localId;
            msg.id = id;
            msg.time = static_cast<uint32_t>(now * 1000.0);
            FVector p = ally.actor->K2_GetActorLocation(), v = ally.actor->GetVelocity();
            msg.pos[0] = static_cast<float>(p.X);
            msg.pos[1] = static_cast<float>(p.Y);
            msg.pos[2] = static_cast<float>(p.Z);
            msg.yaw = static_cast<float>(ally.actor->K2_GetActorRotation().Yaw);
            msg.vel[0] = static_cast<float>(v.X);
            msg.vel[1] = static_cast<float>(v.Y);
            msg.vel[2] = static_cast<float>(v.Z);
            net::ByteWriter w;
            msg.Write(w);
            send(GameMsg::AllyState, w, false, net::InvalidId);
        }
    }

    // Действия союзника (атаки, появление) — монтажи: новый или начатый заново — начало, пропал — конец
    void AllySync::CheckOwnMontages(double now, uint8_t localId)
    {
        for (auto& [id, ally] : own)
        {
            if (!IsAlive(ally.actor, ally.index)) continue;
            UAnimInstance* anim = ally.actor->Mesh ? ally.actor->Mesh->GetAnimInstance() : nullptr;
            UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
            float position = montage ? anim->Montage_GetPosition(montage) : 0.0f;
            float rate = montage ? anim->Montage_GetPlayRate(montage) : 1.0f;
            bool restarted = montage && montage == ally.lastMontage &&
                (rate >= 0 ? position + 0.05f < ally.lastMontagePosition : position - 0.05f > ally.lastMontagePosition);
            if (montage != ally.lastMontage || restarted)
            {
                MontageEvent event;
                event.playerId = localId;
                event.time = static_cast<uint32_t>(now * 1000.0);
                event.play = montage != nullptr;
                if (montage)
                {
                    event.path = PathName(montage);
                    event.position = position;
                    event.rate = rate;
                }
                net::ByteWriter w;
                w.U8(localId);
                w.U8(id);
                event.Write(w);
                send(GameMsg::AllyMontage, w, true, net::InvalidId);
                if (montage && logs++ < MaxLogs) Log("союзники: свой %d — монтаж %s", id, montage->GetName().c_str());
            }
            ally.lastMontage = montage;
            ally.lastMontagePosition = position;
        }
    }

    void AllySync::OnSpawn(const AllySpawnMsg& msg, double now)
    {
        Copy& copy = copies[{ msg.owner, msg.id }];
        if (copy.actor) DestroyCopy(copy);
        copy = Copy{};
        copy.spawn = msg;  // сама копия создаётся в Tick по первому снимку AllyState (по нему же сверяются часы)
        (void)now;
        if (logs++ < MaxLogs) Log("союзники: у игрока %d появился %d — %s", msg.owner, msg.id, msg.cls.c_str());
    }

    void AllySync::OnState(const AllyStateMsg& msg, double now)
    {
        auto it = copies.find({ msg.owner, msg.id });
        if (it == copies.end()) return;  // AllySpawn ещё не дошёл (надёжные идут своим порядком)
        it->second.interp.Add(msg.time, msg.pos, msg.yaw, msg.vel, now);
    }

    void AllySync::OnMontage(uint8_t owner, uint8_t id, const MontageEvent& event)
    {
        auto it = copies.find({ owner, id });
        if (it == copies.end()) return;
        if (!it->second.actor || !IsAlive(it->second.actor, it->second.index))
        {
            it->second.pendingMontage = event;  // копии ещё нет — проиграть, когда появится
            it->second.pendingMontageTick = GetTickCount64();
            return;
        }
        ApplyMontageEvent(it->second.actor, event);
    }

    void AllySync::OnGone(uint8_t owner, uint8_t id)
    {
        auto it = copies.find({ owner, id });
        if (it == copies.end()) return;
        if (logs++ < MaxLogs) Log("союзники: у игрока %d пропал %d — убираю копию", owner, id);
        DestroyCopy(it->second);
        copies.erase(it);
    }

    void AllySync::OwnerLeft(uint8_t owner)
    {
        for (auto it = copies.begin(); it != copies.end();)
        {
            if (it->first.first != owner)
            {
                ++it;
                continue;
            }
            DestroyCopy(it->second);
            it = copies.erase(it);
        }
    }

    bool AllySync::SpawnCopy(Copy& copy, APawn* ownPawn)
    {
        UObject* loaded = LoadAsset(copy.spawn.cls);
        if (!loaded || !loaded->IsA(UClass::StaticClass()))
        {
            if (logs++ < MaxLogs) Log("союзники: класс %s не загружен — копии не будет", copy.spawn.cls.c_str());
            return false;
        }
        const Snapshot& s = copy.interp.Latest();
        FTransform transform{};
        transform.Rotation.W = 1.0;
        transform.Translation = FVector{ s.pos[0], s.pos[1], s.pos[2] };
        transform.Scale3D = FVector{ 1.0, 1.0, 1.0 };
        AActor* spawned = UGameplayStatics::BeginDeferredActorSpawnFromClass(ownPawn, static_cast<UClass*>(loaded), transform,
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn, nullptr, ESpawnActorScaleMethod::MultiplyWithRoot);
        if (!spawned || !spawned->IsA(ACharacter::StaticClass()))
        {
            if (logs++ < MaxLogs) Log("союзники: не удалось создать копию %s", copy.spawn.cls.c_str());
            if (spawned) spawned->K2_DestroyActor();
            return false;
        }
        // До FinishSpawning: без ИИ-контроллера — копию ведём сами, решения принимает союзник у владельца
        auto* pawn = static_cast<APawn*>(spawned);
        pawn->AutoPossessAI = EAutoPossessAI::Disabled;
        *reinterpret_cast<UClass**>(&pawn->AIControllerClass) = nullptr;
        UGameplayStatics::FinishSpawningActor(spawned, transform, ESpawnActorScaleMethod::MultiplyWithRoot);
        copy.actor = static_cast<ACharacter*>(spawned);
        copy.index = copy.actor->Index;
        copy.havePos = false;
        SetMovementDriven(copy.actor, true);
        // Враги хоста выбирали копию целью и держали её 20 с, даже когда союзник у владельца уже ушёл (автотест 11.11 20:40).
        // Копия ударов не получает, поэтому для ИИ она невидима (как призванная оболочка в игре; на вид тег не влияет)
        AddLooseTag(copy.actor, "State.Invisible");
        copy.effects.clear();
        if (copy.haveLook) ApplyCharacterLook(copy.actor, copy.look, copy.effects);
        // Монтаж, начатый до создания копии (появление союзника — сразу атака с разбега), — с того места, где он сейчас
        if (copy.pendingMontage.play)
        {
            MontageEvent event = copy.pendingMontage;
            event.position += static_cast<float>((GetTickCount64() - copy.pendingMontageTick) / 1000.0) * event.rate;
            ApplyMontageEvent(copy.actor, event);
            copy.pendingMontage = MontageEvent{};
        }
        if (logs++ < MaxLogs)
            Log("союзники: копия %d игрока %d создана — %s в (%.0f, %.0f, %.0f), контроллер %s", copy.spawn.id, copy.spawn.owner,
                copy.actor->GetName().c_str(), s.pos[0], s.pos[1], s.pos[2], NameOf(copy.actor->Controller).c_str());
        return true;
    }

    void AllySync::DestroyCopy(Copy& copy)
    {
        if (copy.actor && IsAlive(copy.actor, copy.index)) copy.actor->K2_DestroyActor();
        copy.actor = nullptr;
    }

    void AllySync::WorldChanged()
    {
        // Своих союзников прежнего мира больше нет — остальным об этом скажет следующий ScanOwn (IsAlive = false).
        // Копии создадутся заново, когда придут снимки
        for (auto& [key, copy] : copies)
        {
            copy.actor = nullptr;
            copy.havePos = false;
            copy.spawnTries = 0;
            copy.nextSpawnTry = 0;
        }
    }

    void AllySync::Reset()
    {
        for (auto& [key, copy] : copies) DestroyCopy(copy);
        copies.clear();
        own.clear();
        logs = 0;
    }
}
