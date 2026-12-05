#include "Effects.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Sparta_classes.hpp"
#pragma warning(pop)
#include "../Log.h"
#include "Hits.h"
#include "Unreal.h"

using namespace SDK;

namespace game
{
    namespace
    {
        constexpr size_t MaxBegun = 4096;        // за тик: загрузка ячейки мира даёт тысячи акторов — лишние не смотрим
        constexpr double DuplicateWindow = 2.0;  // с: свой такой же актор недавно появился у копии врага ...
        constexpr double DuplicateDistance = 300.0;  // см: ... рядом — второй не создаём
        constexpr int MaxLogPerClass = 3;
        constexpr float CosmeticLifeSpan = 10.0f;  // с: снаряд для вида, ни во что не попавший, не живёт вечно
        constexpr uint64_t CPF_ExposeOnSpawn = 0x0001000000000000ull;

        // Свойства, задаваемые при создании (ExposeOnSpawn), по всей цепочке классов
        template <typename F>
        void ForEachExposed(UClass* cls, F f)
        {
            for (UStruct* s = cls; s; s = s->SuperStruct)
                for (FField* field = s->ChildProperties; field; field = field->Next)
                {
                    auto* prop = static_cast<FProperty*>(field);
                    if (prop->PropertyFlags & CPF_ExposeOnSpawn) f(prop, field->ClassPrivate->Name.ToString());
                }
        }

        bool IsObjectProperty(const std::string& type)
        {
            return type == "ObjectProperty" || type == "ObjectPtrProperty";
        }

        // Адрес свойства-объекта по имени, по всей цепочке классов (классы блупринтов могут быть не в SDK)
        UObject** ObjectPropertySlot(UObject* object, const char* name)
        {
            for (UStruct* s = object->Class; s; s = s->SuperStruct)
                for (FField* field = s->ChildProperties; field; field = field->Next)
                    if (field->Name.ToString() == name && IsObjectProperty(field->ClassPrivate->Name.ToString()))
                        return reinterpret_cast<UObject**>(reinterpret_cast<uint8_t*>(object) + static_cast<FProperty*>(field)->Offset);
            return nullptr;
        }


        // Значение без указателей и имён — можно переслать байтами
        bool IsRawProperty(FProperty* prop, const std::string& type)
        {
            if (prop->ElementSize * prop->ArrayDim > 255) return false;
            if (type == "FloatProperty" || type == "DoubleProperty" || type == "IntProperty" || type == "Int64Property" ||
                type == "BoolProperty" || type == "ByteProperty" || type == "EnumProperty")
                return true;
            if (type != "StructProperty") return false;
            UStruct* st = static_cast<FStructProperty*>(prop)->Struct;
            std::string name = st ? st->GetName() : "";
            return name == "Vector" || name == "Rotator" || name == "Vector2D" || name == "Quat" || name == "Transform" ||
                name == "LinearColor";
        }
    }

    std::vector<EffectSpawnMsg::Param> EffectSync::ReadParams(AActor* actor) const
    {
        std::vector<EffectSpawnMsg::Param> params;
        auto* base = reinterpret_cast<uint8_t*>(actor);
        ForEachExposed(actor->Class, [&](FProperty* prop, const std::string& type) {
            EffectSpawnMsg::Param p;
            p.name = prop->Name.ToString();
            if (IsObjectProperty(type))
            {
                auto* value = *reinterpret_cast<AActor**>(base + prop->Offset);
                if (!value) return;
                if (uint8_t player = playerOf(value); player != net::InvalidId)
                {
                    p.kind = EffectSpawnMsg::Param::Player;
                    p.data.assign(1, static_cast<char>(player));
                }
                else if (uint16_t id = enemies.HostIdOf(value))
                {
                    p.kind = EffectSpawnMsg::Param::Enemy;
                    p.data.assign(reinterpret_cast<const char*>(&id), 2);
                }
                else
                    return;
            }
            else if (IsRawProperty(prop, type))
                p.data.assign(reinterpret_cast<const char*>(base + prop->Offset), prop->ElementSize * prop->ArrayDim);
            else
                return;
            params.push_back(std::move(p));
        });
        return params;
    }

    void EffectSync::WriteParams(AActor* actor, const std::vector<EffectSpawnMsg::Param>& params) const
    {
        auto* base = reinterpret_cast<uint8_t*>(actor);
        ForEachExposed(actor->Class, [&](FProperty* prop, const std::string& type) {
            std::string name = prop->Name.ToString();
            auto it = std::find_if(params.begin(), params.end(), [&](const EffectSpawnMsg::Param& p) { return p.name == name; });
            if (it == params.end()) return;
            if (it->kind == EffectSpawnMsg::Param::Raw)
            {
                if (IsRawProperty(prop, type) && it->data.size() == static_cast<size_t>(prop->ElementSize * prop->ArrayDim))
                    memcpy(base + prop->Offset, it->data.data(), it->data.size());
                return;
            }
            if (!IsObjectProperty(type) || it->data.empty()) return;
            AActor* value = nullptr;
            if (it->kind == EffectSpawnMsg::Param::Player)
                value = playerActor(static_cast<uint8_t>(it->data[0]));
            else if (it->data.size() == 2)
            {
                uint16_t id;
                memcpy(&id, it->data.data(), 2);
                value = enemies.ClientActorOf(id);
            }
            UClass* expected = static_cast<FObjectPropertyBase*>(prop)->PropertyClass;
            if (value && (!expected || value->IsA(expected))) *reinterpret_cast<AActor**>(base + prop->Offset) = value;
        });
    }

    namespace
    {
        std::string Describe(const std::vector<EffectSpawnMsg::Param>& params)
        {
            std::string text;
            for (auto& p : params)
            {
                text += text.empty() ? "" : ", ";
                text += p.name;
                if (p.kind == EffectSpawnMsg::Param::Player) text += "=игрок " + std::to_string(static_cast<uint8_t>(p.data[0]));
                if (p.kind == EffectSpawnMsg::Param::Enemy) text += "=враг";
            }
            return text.empty() ? "нет" : text;
        }
    }

    uint16_t EffectSync::EnemyOf(AActor* actor, bool host) const
    {
        auto idOf = [&](const AActor* a) -> uint16_t { return host ? enemies.HostIdOf(a) : enemies.ClientIdOf(a); };
        if (uint16_t id = idOf(actor->Instigator)) return id;
        AActor* owner = actor->Owner;
        for (int depth = 0; owner && depth < 4; depth++, owner = owner->Owner)
            if (uint16_t id = idOf(owner)) return id;
        return 0;
    }

    void EffectSync::Process(std::vector<std::pair<AActor*, int32_t>>& begun, bool host, double now, APawn* own, uint8_t ownId)
    {
        if (begun.size() > MaxBegun) begun.resize(MaxBegun);
        for (auto& [actor, index] : begun)
        {
            if (!IsAlive(actor, index)) continue;
            // Свой снаряд: на каждый выстрел новый актор, зачинщик — свой персонаж (автотест 06.11, BP_Projectile_Crossbow_Primary).
            // Снаряд другого игрока создан здесь же с зачинщиком-фантомом, повторно не рассылается
            if (own && actor->Instigator == own && actor->IsA(ASpartaProjectile::StaticClass()))
            {
                FVector p = actor->K2_GetActorLocation();
                FRotator r = actor->K2_GetActorRotation();
                FVector v = actor->GetVelocity();
                PlayerProjectileMsg msg;
                msg.playerId = ownId;
                msg.cls = PathName(actor->Class);
                msg.pos[0] = static_cast<float>(p.X);
                msg.pos[1] = static_cast<float>(p.Y);
                msg.pos[2] = static_cast<float>(p.Z);
                msg.rot[0] = static_cast<float>(r.Pitch);
                msg.rot[1] = static_cast<float>(r.Yaw);
                msg.rot[2] = static_cast<float>(r.Roll);
                msg.vel[0] = static_cast<float>(v.X);
                msg.vel[1] = static_cast<float>(v.Y);
                msg.vel[2] = static_cast<float>(v.Z);
                net::ByteWriter w;
                msg.Write(w);
                send(GameMsg::PlayerProjectile, w, false, net::InvalidId);
                static int logs = 0;
                if (logs++ < 30) Log("снаряд свой: %s, скорость (%.0f, %.0f, %.0f)", actor->Class->GetName().c_str(), v.X, v.Y, v.Z);
                continue;
            }
            // Персонажи, контроллеры и оружие врагов есть у обоих — не эффекты
            if (actor->IsA(APawn::StaticClass()) || actor->IsA(AController::StaticClass()) ||
                actor->IsA(ASpartaWeapon::StaticClass()) || IsSynced(actor))
                continue;
            // Создан самим эффектом (облако → зачинщик урона и т. п.) — у копии эффекта он появится сам
            bool child = false;
            AActor* owner = actor->Owner;
            for (int depth = 0; owner && !child && depth < 4; depth++, owner = owner->Owner) child = IsSynced(owner);
            if (child) continue;
            uint16_t id = EnemyOf(actor, host);
            if (!id) continue;
            // Полоски здоровья и прочий интерфейс врагов (BP_WidgetContainer_C) у гостя свои
            if (actor->Class->GetName().find("Widget") != std::string::npos) continue;
            FVector p = actor->K2_GetActorLocation();
            synced.emplace_back(actor, index);
            if (!host)
            {
                // Своя копия врага создала эффект сама (способность смерти: взрыв облака) — убрать: такой же пришлёт
                // хост, когда враг умрёт у него. Иначе у гостя два взрыва в разное время и разный урон (тест 03.11)
                if (logged[actor->Class]++ < MaxLogPerClass)
                    Log("эффекты (гость): свой %s у копии врага %u — убираю, ждём от хоста", actor->Class->GetName().c_str(), id);
                synced.pop_back();
                actor->K2_DestroyActor();
                continue;
            }
            FRotator r = actor->K2_GetActorRotation();
            EffectSpawnMsg msg;
            msg.enemyId = id;
            msg.cls = PathName(actor->Class);
            msg.pos[0] = static_cast<float>(p.X);
            msg.pos[1] = static_cast<float>(p.Y);
            msg.pos[2] = static_cast<float>(p.Z);
            msg.rot[0] = static_cast<float>(r.Pitch);
            msg.rot[1] = static_cast<float>(r.Yaw);
            msg.rot[2] = static_cast<float>(r.Roll);
            msg.params = ReadParams(actor);
            // Снаряд: данные удара (способность задаёт их при создании). Попадание копии у гостя срабатывает не само
            // (цепочка проверок снаряда завязана на способность врага) — гость наносит удар сам при подлёте
            if (UObject** payload = ObjectPropertySlot(actor, "ProjectileHitPayload"))
                if (*payload) msg.hasHit = ProjectileHitData(*payload, enemies.HostActorOf(id), actor, msg.hit);
            net::ByteWriter w;
            msg.Write(w);
            send(GameMsg::EffectSpawn, w, true, net::InvalidId);
            if (logged[actor->Class]++ < MaxLogPerClass)
                Log("эффекты (хост): %s от врага %u в (%.0f, %.0f, %.0f), параметры: %s", actor->Class->GetName().c_str(), id,
                    p.X, p.Y, p.Z, Describe(msg.params).c_str());
        }
        begun.clear();
        recentLocal.erase(std::remove_if(recentLocal.begin(), recentLocal.end(),
            [&](const LocalSpawn& s) { return now - s.time > DuplicateWindow; }), recentLocal.end());
        synced.erase(std::remove_if(synced.begin(), synced.end(),
            [](const std::pair<AActor*, int32_t>& c) { return !IsAlive(c.first, c.second); }), synced.end());
    }

    void EffectSync::OnSpawn(const EffectSpawnMsg& msg, APawn* own, double now)
    {
        if (!own) return;
        UObject* loaded = LoadAsset(msg.cls);
        if (!loaded || !loaded->IsA(UClass::StaticClass()))
        {
            Log("эффекты (гость): класс %s не загрузился", msg.cls.c_str());
            return;
        }
        auto* cls = static_cast<UClass*>(loaded);
        // Своя копия врага уже создала такой же (например, всплеск при смерти) — второй не нужен
        for (auto& s : recentLocal)
        {
            double dx = s.pos[0] - msg.pos[0], dy = s.pos[1] - msg.pos[1], dz = s.pos[2] - msg.pos[2];
            if (s.cls == cls && now - s.time <= DuplicateWindow && dx * dx + dy * dy + dz * dz < DuplicateDistance * DuplicateDistance)
                return;
        }
        ASpartaAICharacter* enemy = enemies.ClientActorOf(msg.enemyId);
        FTransform transform = UKismetMathLibrary::MakeTransform(FVector{ msg.pos[0], msg.pos[1], msg.pos[2] },
            FRotator{ msg.rot[0], msg.rot[1], msg.rot[2] }, FVector{ 1.0, 1.0, 1.0 });
        AActor* spawned = UGameplayStatics::BeginDeferredActorSpawnFromClass(own, cls, transform,
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn, enemy, ESpawnActorScaleMethod::MultiplyWithRoot);
        if (!spawned)
        {
            Log("эффекты (гость): не удалось создать %s", cls->GetName().c_str());
            return;
        }
        // Запомнить до FinishSpawning: его ReceiveBeginPlay придёт в Process как «свой» актор копии врага
        synced.emplace_back(spawned, spawned->Index);
        if (enemy) spawned->Instigator = enemy;
        WriteParams(spawned, msg.params);
        UGameplayStatics::FinishSpawningActor(spawned, transform, ESpawnActorScaleMethod::MultiplyWithRoot);
        if (logged[cls]++ < MaxLogPerClass)
            Log("эффекты (гость): создан %s у врага %u%s, параметры: %s", cls->GetName().c_str(), msg.enemyId,
                enemy ? "" : " (копии нет)", Describe(msg.params).c_str());
        if (msg.hasHit && tracked.size() < MaxTracked)
            tracked.push_back({ spawned, spawned->Index, own, own->Index, msg.enemyId, msg.hit, now });
    }

    void EffectSync::OnPlayerProjectile(const PlayerProjectileMsg& msg, APawn* own)
    {
        AActor* shooter = playerActor(msg.playerId);
        if (!own || !shooter) return;
        UObject* loaded = LoadAsset(msg.cls);
        if (!loaded || !loaded->IsA(UClass::StaticClass()) || !static_cast<UClass*>(loaded)->IsSubclassOf(ASpartaProjectile::StaticClass()))
        {
            Log("снаряд игрока: класс %s не загрузился", msg.cls.c_str());
            return;
        }
        auto* cls = static_cast<UClass*>(loaded);
        FTransform transform = UKismetMathLibrary::MakeTransform(FVector{ msg.pos[0], msg.pos[1], msg.pos[2] },
            FRotator{ msg.rot[0], msg.rot[1], msg.rot[2] }, FVector{ 1.0, 1.0, 1.0 });
        AActor* spawned = UGameplayStatics::BeginDeferredActorSpawnFromClass(own, cls, transform,
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn, shooter, ESpawnActorScaleMethod::MultiplyWithRoot);
        if (!spawned)
        {
            Log("снаряд игрока: не удалось создать %s", cls->GetName().c_str());
            return;
        }
        // До FinishSpawning: удары снаряда блокируются уже с первого кадра
        cosmetic.emplace_back(spawned, spawned->Index);
        cosmetic.erase(std::remove_if(cosmetic.begin(), cosmetic.end(),
            [](const std::pair<AActor*, int32_t>& c) { return !IsAlive(c.first, c.second); }), cosmetic.end());
        if (shooter->IsA(APawn::StaticClass())) spawned->Instigator = static_cast<APawn*>(shooter);
        UGameplayStatics::FinishSpawningActor(spawned, transform, ESpawnActorScaleMethod::MultiplyWithRoot);
        spawned->SetLifeSpan(CosmeticLifeSpan);
        // Скорость как у настоящего: начальная могла зависеть от данных способности, которых здесь нет
        if (auto* movement = static_cast<UProjectileMovementComponent*>(spawned->GetComponentByClass(UProjectileMovementComponent::StaticClass())))
            if (msg.vel[0] != 0 || msg.vel[1] != 0 || msg.vel[2] != 0)
                movement->Velocity = FVector{ msg.vel[0], msg.vel[1], msg.vel[2] };
        static int logs = 0;
        if (logs++ < 30) Log("снаряд игрока %d: создан %s", msg.playerId, cls->GetName().c_str());
    }

    bool EffectSync::IsCosmetic(const AActor* actor) const
    {
        if (!actor) return false;
        for (auto& [copy, index] : cosmetic)
            if (copy == actor) return true;
        return false;
    }

    void EffectSync::TrackProjectiles(double now)
    {
        for (size_t i = 0; i < tracked.size();)
        {
            Tracked& t = tracked[i];
            if (!IsAlive(t.actor, t.index) || !IsAlive(t.own, t.ownIndex) || now - t.start > TrackTime)
            {
                tracked.erase(tracked.begin() + i);
                continue;
            }
            FVector p = t.actor->K2_GetActorLocation(), o = t.own->K2_GetActorLocation();
            double dx = p.X - o.X, dy = p.Y - o.Y, dz = p.Z - o.Z;
            if (dx * dx + dy * dy > ProjectileHitRadius * ProjectileHitRadius || fabs(dz) > ProjectileHitHeight)
            {
                i++;
                continue;
            }
            HitData hit = t.hit;
            FVector from = t.actor->K2_GetActorLocation();
            hit.from[0] = static_cast<float>(from.X);
            hit.from[1] = static_cast<float>(from.Y);
            hit.from[2] = static_cast<float>(from.Z);
            ASpartaAICharacter* enemy = enemies.ClientActorOf(t.enemyId);
            ApplyRemoteHit(t.own, enemy, hit, false, true);
            t.actor->K2_DestroyActor();
            tracked.erase(tracked.begin() + i);
        }
    }

    bool EffectSync::IsSynced(const AActor* actor) const
    {
        if (!actor) return false;
        for (auto& [copy, index] : synced)
            if (copy == actor) return true;
        return false;
    }

    void EffectSync::Reset()
    {
        synced.clear();
        recentLocal.clear();
        cosmetic.clear();
    }
}
