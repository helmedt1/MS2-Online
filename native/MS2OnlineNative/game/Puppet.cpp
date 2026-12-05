#include "Puppet.h"
#include <windows.h>
#include <cmath>
#include <algorithm>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Sparta_classes.hpp"
#include "BP_Shell_Summon_classes.hpp"
#include "ABPL_Locomotion_MotionMatching_classes.hpp"
#pragma warning(pop)
#include "../Log.h"
#include "Unreal.h"

using namespace SDK;

namespace game
{
    // Настройки из config.txt (читает Game.cpp)
    bool PuppetAnimation = true;  // PuppetAnim=0 — без анимации (если она роняет игру)
    std::string PuppetClassPath = "/Game/Sparta/Core/Characters/Player/Common/BP_Shell_Summon.BP_Shell_Summon_C";

    namespace
    {
        constexpr size_t MaxMontages = 16;

        ACharacter* AsCharacter(APawn* pawn)
        {
            return pawn && pawn->IsA(ACharacter::StaticClass()) ? static_cast<ACharacter*>(pawn) : nullptr;
        }
    }

    void TraceStop(ACharacter* character, const char* who, StopTrace& trace, double now)
    {
        constexpr int MaxStops = 6;
        constexpr double TraceTime = 1.0, TraceInterval = 0.1, MovingSpeed = 100.0;
        UCharacterMovementComponent* movement = character ? character->CharacterMovement : nullptr;
        constexpr int MaxRuns = 15;
        constexpr double RunInterval = 1.0, RunSpeed = 300.0;
        if (!movement || !character->Mesh) return;
        FVector v = movement->Velocity;
        FVector a = movement->GetCurrentAcceleration();
        double speed = sqrt(v.X * v.X + v.Y * v.Y), accel = sqrt(a.X * a.X + a.Y * a.Y);
        bool accelerating = accel > 1.0;
        if (trace.count <= MaxStops && trace.wasMoving && !accelerating && speed > MovingSpeed && trace.until < now)
        {
            trace.count++;
            trace.start = now;
            trace.until = now + TraceTime;
            trace.lastLog = 0;
        }
        trace.wasMoving = accelerating;
        // Посреди бега — раз в секунду: что слой локомоции видит не только при торможении
        bool running = accelerating && speed > RunSpeed && trace.runCount < MaxRuns && now - trace.lastRun >= RunInterval;
        if (running)
        {
            trace.runCount++;
            trace.lastRun = now;
        }
        else
        {
            if (now > trace.until || now - trace.lastLog < TraceInterval) return;
            trace.lastLog = now;
        }
        UObject* layerClass = LoadAsset("/Game/Sparta/Characters/Humans/Player/Animations/ABPL_Locomotion_MotionMatching.ABPL_Locomotion_MotionMatching_C");
        auto& linked = character->Mesh->LinkedInstances;
        for (int i = 0; i < linked.Num(); i++)
        {
            if (!linked[i] || linked[i]->Class != layerClass) continue;
            auto* layer = static_cast<UABPL_Locomotion_MotionMatching_C*>(static_cast<UObject*>(linked[i]));
            FVector f = layer->FutureVelocity;
            Log("%s %s +%.2f: скорость %.0f, ускорение %.0f | слой: HasAcceleration %d, HasVelocity %d, Speed2D %.0f, будущая %.0f, походка %s, база %s, тик движения %d",
                running ? "бег" : "стоп", who, now - trace.start, speed, accel, layer->HasAcceleration, layer->HasVelocity, layer->Speed2D,
                sqrt(f.X * f.X + f.Y * f.Y), layer->MovementGait.TagName.ToString().c_str(),
                layer->CurrentSelectedDatabase ? reinterpret_cast<UObject*>(layer->CurrentSelectedDatabase)->GetName().c_str() : "нет",
                movement->IsComponentTickEnabled());
            return;
        }
        Log("стоп %s +%.2f: скорость %.0f, ускорение %.0f | слоя локомоции нет", who, now - trace.start, speed, accel);
    }

    namespace
    {
        constexpr uint8_t GaitWalking = 1, GaitSprinting = 2, GaitBlocking = 4, GaitStrafing = 8;
        constexpr char HealAdditiveMontage[] = "A_Shared_Actions_Healing_01_Additive_Montage";
        constexpr char HealFullMontage[] = "A_Shared_Actions_Healing_01_Montage";

        UABPL_Locomotion_MotionMatching_C* LocomotionLayer(ACharacter* character)
        {
            UObject* layerClass = LoadAsset("/Game/Sparta/Characters/Humans/Player/Animations/ABPL_Locomotion_MotionMatching.ABPL_Locomotion_MotionMatching_C");
            if (!layerClass || !character || !character->Mesh) return nullptr;
            auto& linked = character->Mesh->LinkedInstances;
            for (int i = 0; i < linked.Num(); i++)
                if (linked[i] && linked[i]->Class == layerClass)
                    return static_cast<UABPL_Locomotion_MotionMatching_C*>(static_cast<UObject*>(linked[i]));
            return nullptr;
        }
    }

    uint8_t LocomotionFlags(ACharacter* character)
    {
        UABPL_Locomotion_MotionMatching_C* layer = LocomotionLayer(character);
        if (!layer) return 0;
        return (layer->IsWalking ? GaitWalking : 0) | (layer->IsSprinting ? GaitSprinting : 0) |
            (layer->IsBlocking ? GaitBlocking : 0) | (layer->IsStrafing ? GaitStrafing : 0);
    }

    Puppet::~Puppet()
    {
        Destroy();
    }

    void Puppet::AddSnapshot(const PlayerState& state, double now)
    {
        interp.Add(state.time, state.pos, state.yaw, state.vel, now, state.accel);
        remoteMaxSpeed = state.maxSpeed;
        remoteGait = state.gaitFlags;
        liftId = state.liftId;
        for (int i = 0; i < 3; i++) liftRel[i] = state.liftRel[i];
    }

    std::function<bool(uint32_t, double[3])> Puppet::LiftBase;
    float Puppet::StatueOpacity = 0.4f;

    void Puppet::AddCue(CueKind kind, const std::string& tag)
    {
        if (kind == CueKind::Add) activeCues.insert(tag);
        if (kind == CueKind::Remove) activeCues.erase(tag);
        if (IsSpawned()) ApplyGameplayCue(actor, tag, kind);
    }

    // Траектория слоя анимации строится из предела скорости компонента движения: Max(MaxWalkSpeed × AnalogInputModifier,
    // MinAnalogWalkSpeed). Модификатор считает тик компонента, а у фантома тик выключен: предел 0 → будущая скорость 0,
    // поэтому анимации бега не было. Флаги походки у фантома взять неоткуда (нет тегов) — пишем присланные
    void Puppet::ApplyGait()
    {
        if (UCharacterMovementComponent* movement = actor->CharacterMovement)
        {
            movement->AnalogInputModifier = 1.0f;
            if (remoteMaxSpeed > 0) movement->MaxWalkSpeed = remoteMaxSpeed;
        }
        if (UABPL_Locomotion_MotionMatching_C* layer = LocomotionLayer(actor))
        {
            layer->IsWalking = (remoteGait & GaitWalking) != 0;
            layer->IsSprinting = (remoteGait & GaitSprinting) != 0;
            layer->IsBlocking = (remoteGait & GaitBlocking) != 0;
            layer->IsStrafing = (remoteGait & GaitStrafing) != 0;
        }
    }

    void Puppet::AddMontage(const MontageEvent& event)
    {
        montages.push_back(event);
        while (montages.size() > MaxMontages) montages.pop_front();
    }

    void Puppet::SetAppearance(const AppearanceInfo& info)
    {
        if (haveAppearance && info == appearance) return;
        appearance = info;
        haveAppearance = true;
        appearanceDirty = true;
    }

    bool Puppet::IsSpawned()
    {
        if (!actor) return false;
        // Мир сменился (загрузка) или актор уничтожен игрой — указатель недействителен, не трогаем его
        if (UWorld::GetWorld() != actorWorld || !IsAlive(actor, actorIndex))
        {
            actor = nullptr;
            return false;
        }
        return true;
    }

    void Puppet::RestoreHealth()
    {
        if (!IsSpawned() || !actor->IsA(ASpartaCharacter::StaticClass())) return;
        if (USpartaHealthComponent* health = static_cast<ASpartaCharacter*>(actor)->HealthComponent)
            SetHealth(health, 1.0e6f);
    }

    void Puppet::BlockOwnPawn(APawn* ownPawn, double now)
    {
        ACharacter* own = AsCharacter(ownPawn);
        if (!own || !own->CapsuleComponent || !actor->CapsuleComponent) return;
        UCapsuleComponent* mine = own->CapsuleComponent;
        UCapsuleComponent* theirs = actor->CapsuleComponent;
        if (own == blockedOwn && IsAlive(blockedOwn, blockedOwnIndex))
        {
            // Игроки всё равно проходили сквозь друг друга: логика призыва сама переключает коллизию своей капсулы
            // (появление, невидимость) — раз в секунду проверяем и возвращаем
            if (now - lastCollisionCheck < 1.0) return;
            lastCollisionCheck = now;
            // Фантом погибшего спрятан вместе с коллизией (Game: наблюдение) — не возвращать
            if (!actor->GetActorEnableCollision()) return;
            ECollisionChannel ownChannel = mine->GetCollisionObjectType();
            if (theirs->GetCollisionObjectType() != ownChannel)
            {
                theirs->SetCollisionObjectType(ownChannel);
                Log("фантом: игра сменила тип объекта капсулы — снова как у игрока");
            }
            if (theirs->GetCollisionEnabled() == ECollisionEnabled::NoCollision)
            {
                theirs->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
                Log("фантом: игра выключила коллизию капсулы — включаю снова");
            }
            if (theirs->GetCollisionResponseToChannel(ownChannel) != ECollisionResponse::ECR_Block)
            {
                theirs->SetCollisionResponseToChannel(ownChannel, ECollisionResponse::ECR_Block);
                Log("фантом: игра сбросила столкновение с игроком — ставлю снова");
            }
            if (mine->GetCollisionResponseToChannel(static_cast<ECollisionChannel>(blockedChannel)) != ECollisionResponse::ECR_Block)
                mine->SetCollisionResponseToChannel(static_cast<ECollisionChannel>(blockedChannel), ECollisionResponse::ECR_Block);
            return;
        }
        UnblockOwnPawn();
        lastCollisionCheck = now;
        Log("фантом: коллизия капсулы %d", static_cast<int>(theirs->GetCollisionEnabled()));
        ECollisionChannel puppetChannel = theirs->GetCollisionObjectType();
        ownPreviousResponse = static_cast<uint8_t>(mine->GetCollisionResponseToChannel(puppetChannel));
        mine->SetCollisionResponseToChannel(puppetChannel, ECollisionResponse::ECR_Block);
        theirs->SetCollisionResponseToChannel(mine->GetCollisionObjectType(), ECollisionResponse::ECR_Block);
        blockedOwn = own;
        blockedOwnIndex = own->Index;
        blockedChannel = static_cast<uint8_t>(puppetChannel);
        Log("фантом: столкновения с игроком включены (канал фантома %d, своей капсулы %d, было %d)",
            static_cast<int>(puppetChannel), static_cast<int>(mine->GetCollisionObjectType()), ownPreviousResponse);
    }

    // Прицел и захват не должны брать фантома. Компонентов цели у призыва нет, команда уже своя (Team.Player, отношение
    // «друг»), тег State.Decoy не помог: цели ищутся трассировкой по типу объекта ИИ-персонажей (канал 16,
    // AICharacterObjectType мягкого прицела). Капсула и меш фантома получают тип объекта своего игрока (канал 14) —
    // для трассировок фантом как игрок: враги его бьют, прицел игрока — нет
    void Puppet::RemoveTargetable(ACharacter* own)
    {
        // Массив выделяет движок, SDK его не освобождает — один раз на фантома
        TArray<UActorComponent*> components = actor->K2_GetComponentsByClass(USpartaTargetableComponent::StaticClass());
        int removed = 0;
        for (int i = 0; i < components.Num(); i++)
        {
            if (!components[i]) continue;
            components[i]->K2_DestroyComponent(components[i]);
            removed++;
        }
        int capsule = -1, mesh = -1;
        if (own->CapsuleComponent && actor->CapsuleComponent)
        {
            capsule = static_cast<int>(actor->CapsuleComponent->GetCollisionObjectType());
            actor->CapsuleComponent->SetCollisionObjectType(own->CapsuleComponent->GetCollisionObjectType());
        }
        if (own->Mesh && actor->Mesh)
        {
            mesh = static_cast<int>(actor->Mesh->GetCollisionObjectType());
            actor->Mesh->SetCollisionObjectType(own->Mesh->GetCollisionObjectType());
        }
        Log("фантом: компонентов цели убрано %d; тип объекта капсулы %d → %d, меша %d → %d", removed, capsule,
            actor->CapsuleComponent ? static_cast<int>(actor->CapsuleComponent->GetCollisionObjectType()) : -1, mesh,
            actor->Mesh ? static_cast<int>(actor->Mesh->GetCollisionObjectType()) : -1);
    }

    void Puppet::UnblockOwnPawn()
    {
        if (blockedOwn && IsAlive(blockedOwn, blockedOwnIndex) && blockedOwn->CapsuleComponent)
        {
            blockedOwn->CapsuleComponent->SetCollisionResponseToChannel(static_cast<ECollisionChannel>(blockedChannel),
                static_cast<ECollisionResponse>(ownPreviousResponse));
        }
        blockedOwn = nullptr;
    }

    void Puppet::Destroy()
    {
        UnblockOwnPawn();
        if (streamingActor && IsAlive(streamingActor, streamingIndex)) streamingActor->K2_DestroyActor();
        streamingActor = nullptr;
        if (IsSpawned())
        {
            actor->PlayerState = nullptr;  // чужой (см. Update): разрушение фантома его не касается
            actor->K2_DestroyActor();
            Log("фантом удалён");
        }
        actor = nullptr;
    }

    void Puppet::Update(APawn* ownPawn, double now)
    {
        if (!interp.Ready()) return;
        // Фантом появляется только с полным профилем (облик, слои анимации, оружие) — не чужим обликом
        if (!haveAppearance) return;
        if (!IsSpawned() && !Spawn(ownPawn)) return;
        if (appearanceDirty) ApplyAppearance();
        if (streamingActor && now - lastStreamingCheck >= 10.0 && streamingLogs < 60)
        {
            lastStreamingCheck = now;
            streamingLogs++;
            if (IsAlive(streamingActor, streamingIndex))
            {
                FVector a = streamingActor->K2_GetActorLocation(), b = actor->K2_GetActorLocation();
                Log("источник фантома: загрузка вокруг закончена %d, до фантома %.0f см", StreamingSourceCompleted(streamingActor),
                    sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y)));
            }
            else
            {
                Log("источник фантома: актор уничтожен");
                streamingActor = nullptr;
            }
        }
        if (fading) TickFadeIn(now);
        // Помощник и захватчик — призрачные (0.1.7). Вид призрака сам ставит свои материалы: после него материалы скина больше не трогаем
        if (ghost != Ghost::None && !ghostApplied && !fading)
        {
            ghostApplied = true;
            ghostSince = now;
            hostileSteps = 0;
            bool ok = SetPhantomGhost(actor, ghost == Ghost::Hostile);
            Log("фантом: призрачный вид (%s) %s", ghost == Ghost::Hostile ? "враждебный" : "союзный", ok ? "включён" : "не включился");
        }
        // Захватчик — красный: свой материал призрака на меш фантома. Призыв сам ставит свой голубой (через ~1 с после появления и
        // потом при своих событиях) — проверка 4 раза в секунду, голубой сменяем обратно
        if (ghost == Ghost::Hostile && ghostApplied && now - lastHostileCheck >= 0.25)
        {
            lastHostileCheck = now;
            if (!hostileMaterial || !IsAlive(hostileMaterial, hostileMaterialIndex))
            {
                hostileMaterial = MakeHostileGhostMaterial(actor);
                hostileMaterialIndex = hostileMaterial ? hostileMaterial->Index : -1;
                Log("фантом: красный материал призрака %s", hostileMaterial ? "создан" : "не создан");
            }
            if (hostileMaterial && (hostileSteps == 0 || HasSummonGhostMaterial(actor)))
            {
                ApplyHostileGhostMaterial(actor, hostileMaterial);
                if (hostileSteps++ < 4) Log("фантом: красный материал на фантоме (%d)", hostileSteps);
                if (hostileSteps == 3) Log("фантом: призрак захватчика — %s", CharacterProbeText(actor).c_str());
            }
        }
        // Фантом врага: захват цели и автоприцел ищут цели по типу объекта коллизии — как у живого врага рядом (раз, пока не найден)
        if (enemy && (!collisionMatched || !targetableAdded) && now - lastCollisionMatch >= 2.0)
        {
            lastCollisionMatch = now;
            std::string info;
            if (!collisionMatched && MatchEnemyCollision(actor, info))
            {
                collisionMatched = true;
                Log("фантом врага: коллизия как у врага — %s", info.c_str());
            }
            // Захват цели и автоприцел: компонент цели, как у врагов (у призыва его нет — 19.11 захватчика нельзя было взять в прицел)
            if (!targetableAdded && AddEnemyTargetable(actor, info))
            {
                targetableAdded = true;
                Log("фантом врага: компонент цели добавлен — %s", info.c_str());
            }
        }
        if (now - lastMaterialCheck >= 1.0)
        {
            lastMaterialCheck = now;
            if (!ghostApplied && !statue && !fading) ApplyMaterials(false);
            // Красный — и одежда, маски, оружие (после выбивания из оболочки одежда истинного обличия создаётся заново)
            if (ghost == Ghost::Hostile && hostileMaterial && IsAlive(hostileMaterial, hostileMaterialIndex))
                ApplyGhostMaterialToAttached(actor, hostileMaterial);
            ApplyAttachables();
            ResetShellDetachData("проверка");
            // Шаги, бег, рывки фантома не слышно (17.11, со слов пользователя): фоли фантома — как у своего персонажа
            if (ownPawn && ownPawn->IsA(ACharacter::StaticClass()))
            {
                bool changed = false;
                std::string state = SyncPhantomFoley(static_cast<ACharacter*>(ownPawn), actor, changed);
                if ((changed || foleyLogs == 0) && foleyLogs < 6)
                {
                    foleyLogs++;
                    Log("фантом: звук шагов (фоли) — %s%s", state.c_str(), changed ? " — подтянуто к своему" : "");
                }
            }
            // Вялые враги (замер 05.11): GA_ShellSummon_InvisibilityHandler через 10 с после удара снова накладывает GE_AI_Invisible
            // (State.Invisible), а BT_Base при таком теге у цели стоит в BTTask_Wait_3. Штатный выключатель эффекта — этот тег
            // (его же выдаёт GE_AI_InvisibilityDisable). -ms2keepinvis — оставить как в игре, для сравнения в замере
            static const bool keepInvisibility = wcsstr(GetCommandLineW(), L"-ms2keepinvis") != nullptr;
            if (!keepInvisibility && !statue && GameplayTagCount(actor, "AI.State.Blocking.Invisibility") == 0)
            {
                AddLooseTag(actor, "AI.State.Blocking.Invisibility");
                if (invisibilityLogs++ < 5)
                    Log("фантом: невидимость призыва выключена, тег выдан %d раз, State.Invisible %d", GameplayTagCount(actor, "AI.State.Blocking.Invisibility"),
                        GameplayTagCount(actor, "State.Invisible"));
            }
            // Захваты (08.11): враги не хватают фантома — тег призыва в ExcludeTargetsWithTag у BTD_CheckEnemyType и GA_Attack_Base_Melee_GrabAttack
            static int summonTagLogs = 0;
            int summonTag = GameplayTagCount(actor, "AI.Class.ShellSummon");
            if (summonTag == 0 && summonTagLogs == 0 && actor->IsA(ASpartaCharacter::StaticClass()))
            {
                // Разведка: в ASC тега нет, а BTD_CheckEnemyType смотрит GameplayTagAssetInterface — какие теги отдаёт фантом
                summonTagLogs++;
                Log("фантом: в ASC тега AI.Class.ShellSummon нет; теги персонажа:%s; GetCharacterID %s", OwnedTagsText(actor).c_str(),
                    CharacterIdText(actor).c_str());
            }
            if (summonTag > 0)
            {
                bool removed = RemoveLooseTag(actor, "AI.Class.ShellSummon");
                if (summonTagLogs++ < 5)
                    Log("фантом: тег AI.Class.ShellSummon (%d) снят: %s, осталось %d", summonTag, removed ? "да" : "нет", GameplayTagCount(actor, "AI.Class.ShellSummon"));
            }
        }
        // Статуя — полупрозрачный голубой призрак (20.11: «под 60 % прозрачности»): свой материал на меш, одежду и оружие; внешность
        // и оружие ставятся позже и приносят свои материалы — красим заново дважды в секунду
        // Непрозрачность фигуры: из настроек × затухание по расстоянию (SetStatueFade), 10 ступеней. Сменилась — новый материал
        // (как при установке знака): правка параметра у стоящего материала 20.11 делала фигуру невидимой. Красим сразу, не ждём 0.5 с
        float level = std::round(std::clamp(statueFade, 0.0f, 1.0f) * 10.0f) / 10.0f;
        float effective = StatueOpacity * level;
        bool repaint = false;
        if (statue && effective != statueOpacityApplied)
        {
            statueOpacityApplied = effective;
            bool hide = level <= 0.0f;
            if (actor->bHidden != hide) actor->SetActorHiddenInGame(hide);
            if (!hide)
            {
                statueMaterial = MakeTranslucentGhostMaterial(actor, effective);
                statueMaterialIndex = statueMaterial ? statueMaterial->Index : -1;
                if (statueLogs++ < 3)
                    Log("фигура знака: полупрозрачный материал (непрозрачность %.2f) %s", effective, statueMaterial ? "создан" : "НЕ создан");
                repaint = true;
            }
        }
        if (statue && (repaint || now - lastStatuePaint >= 0.5))
        {
            lastStatuePaint = now;
            if (!statueMaterial || !IsAlive(statueMaterial, statueMaterialIndex))
            {
                statueMaterial = MakeTranslucentGhostMaterial(actor, effective > 0 ? effective : StatueOpacity);
                statueMaterialIndex = statueMaterial ? statueMaterial->Index : -1;
            }
            if (statueMaterial)
            {
                ApplyHostileGhostMaterial(actor, statueMaterial);  // красит все слоты меша — не только для захватчика
                ApplyGhostMaterialToAttached(actor, statueMaterial);
            }
            HideSummonHealthBar(actor);  // над фигурой висела родная полоска здоровья призыва (20.11)
        }
        if (statue)
        {
            // Статуя: игра могла вернуть коллизию призыву (появление, невидимость) — снова выключить; невидимость для врагов держать
            if (actor->GetActorEnableCollision()) actor->SetActorEnableCollision(false);
            if (GameplayTagCount(actor, "State.Invisible") == 0) AddLooseTag(actor, "State.Invisible");
        }
        else if (actor->IsA(ASpartaCharacter::StaticClass())) BlockOwnPawn(ownPawn, now);  // своя пешка могла смениться

        double renderTime = interp.RenderTime(now);
        Snapshot s;
        if (!interp.Sample(renderTime, s)) return;
        // На лифте — высота от своей платформы этого лифта (лифты у игроков трогаются не одновременно); вдоль — как обычно
        double base[3];
        if (liftId && LiftBase && LiftBase(liftId, base))
        {
            s.pos[2] = base[2] + liftRel[2];
            s.vel[2] = 0;
            if (!liftLogged) Log("фантом: на лифте — высота по своей платформе (%.0f над ней)", liftRel[2]);
            liftLogged = true;
        }
        else
        {
            liftLogged = false;
        }
        // Движение фантома ведём мы: тик компонента выключен, режим — ходьба. Игра меняет это сама (16.11, арена TarGolem и кат-сцены):
        // у хоста тик фантома включился, у гостя режим застрял в падении (3), в сцене — полёт (5); анимация тогда не видит ходьбы и бега
        if (UCharacterMovementComponent* movement = actor->CharacterMovement)
            if (movement->IsComponentTickEnabled() || movement->MovementMode != EMovementMode::MOVE_Walking)
            {
                if (movementFixLogs++ < 10)
                    Log("фантом: движение сбито игрой (режим %d, тик %d) — возвращаю ходьбу без тика", static_cast<int>(movement->MovementMode),
                        movement->IsComponentTickEnabled() ? 1 : 0);
                SetMovementDriven(actor, true);
            }
        DriveCharacter(actor, s, lastPos, havePos);
        // Походка слоя локомоции: движется, если IsMoving (у фантома всегда ложно: будущая скорость 0) или IsPathing
        // компонента стрейфа — без игрока и при ненулевой скорости. Поэтому: есть ввод — без PlayerState (бежит), ввода нет —
        // с ним (IsPathing ложно, походка Idle, база остановок). С PlayerState постоянно фантом скользил (тест 04.11)
        bool braking = s.hasAccel && s.accel[0] * s.accel[0] + s.accel[1] * s.accel[1] < 1.0;
        actor->PlayerState = braking ? ownPawn->PlayerState : nullptr;
        FixLocomotionLayer();
        ApplyGait();
        ApplyMontages(renderTime);
    }

    // Плавное появление: материал призрака с проявлением на меш, одежду и оружие (они появляются позже меша — красим 10 раз в секунду,
    // меш — каждый кадр: внешность ставит свои материалы); по окончании — обычный вид
    void Puppet::TickFadeIn(double now)
    {
        if (fadeStart < 0)
        {
            fadeStart = now;
            fadeMaterial = MakeFadeInGhostMaterial(actor, ghost == Ghost::Hostile, static_cast<float>(FadeInTime));
            fadeMaterialIndex = fadeMaterial ? fadeMaterial->Index : -1;
            Log("фантом: плавное появление (%.1f с) %s", FadeInTime, fadeMaterial ? "началось" : "— материал не создан, сразу");
            if (!fadeMaterial)
            {
                fading = false;
                return;
            }
        }
        bool done = now - fadeStart >= FadeInTime + 0.1 || !IsAlive(fadeMaterial, fadeMaterialIndex);
        if (!done)
        {
            ApplyHostileGhostMaterial(actor, fadeMaterial);  // все слоты основного меша
            if (now - lastFadePaint < 0.1) return;
            lastFadePaint = now;
            auto* m = static_cast<UMaterialInterface*>(fadeMaterial);
            auto paint = [&](AActor* owner) {
                // Массив выделяет движок, SDK его не освобождает — не чаще 10 раз в секунду и только 1.5 с
                TArray<UActorComponent*> meshes = owner->K2_GetComponentsByClass(UMeshComponent::StaticClass());
                for (int i = 0; i < meshes.Num(); i++)
                {
                    auto* component = static_cast<UMeshComponent*>(meshes[i]);
                    if (!component || component == actor->Mesh) continue;
                    bool known = false;
                    for (const SavedMaterials& saved : fadeSaved) known |= saved.component == component;
                    if (!known)
                    {
                        SavedMaterials saved;
                        saved.component = component;
                        saved.index = component->Index;
                        for (int s = 0; s < component->GetNumMaterials(); s++) saved.materials.push_back(component->GetMaterial(s));
                        fadeSaved.push_back(std::move(saved));
                    }
                    for (int s = 0; s < component->GetNumMaterials(); s++)
                        if (component->GetMaterial(s) != m) component->SetMaterial(s, m);
                }
            };
            paint(actor);
            TArray<AActor*> attached;
            actor->GetAttachedActors(&attached, true, true);
            for (int i = 0; i < attached.Num(); i++)
                if (attached[i]) paint(attached[i]);
            return;
        }
        // Конец: одежде и оружию — их материалы, основному мешу — материалы ассета и скин игрока; призрачные — свой вид (ниже в Update)
        fading = false;
        int restored = 0;
        for (const SavedMaterials& saved : fadeSaved)
        {
            if (!IsAlive(saved.component, saved.index)) continue;
            auto* component = static_cast<UMeshComponent*>(saved.component);
            for (int s = 0; s < component->GetNumMaterials() && s < static_cast<int>(saved.materials.size()); s++)
                component->SetMaterial(s, static_cast<UMaterialInterface*>(saved.materials[s]));
            restored++;
        }
        fadeSaved.clear();
        // Основной меш — материалы его ассета (слоты без скина), поверх — скин игрока (ApplyMaterials)
        if (actor->Mesh)
            if (USkeletalMesh* asset = actor->Mesh->GetSkeletalMeshAsset())
                for (int s = 0; s < actor->Mesh->GetNumMaterials() && s < asset->Materials.Num(); s++)
                    actor->Mesh->SetMaterial(s, asset->Materials[s].MaterialInterface);
        if (ghost == Ghost::None) ApplyMaterials(false);
        Log("фантом: появился полностью — материалы возвращены (%d компонентов)", restored);
    }

    // Слой motion matching при инициализации берёт компонент стрейфа, только если владелец — BP_PlayerCharacter_C
    // (SetReferences). У призыва такой же компонент есть (BPC_Player_StrafingProto) — подставляем его сами:
    // без направления движения слой не выбирает базу ходьбы и бега (оставались только стойка и остановка)
    void Puppet::FixLocomotionLayer()
    {
        static const std::string summonPath = "/Game/Sparta/Core/Characters/Player/Common/BP_Shell_Summon.BP_Shell_Summon_C";
        static const std::string layerPath =
            "/Game/Sparta/Characters/Humans/Player/Animations/ABPL_Locomotion_MotionMatching.ABPL_Locomotion_MotionMatching_C";
        UObject* summonClass = LoadAsset(summonPath);
        if (!summonClass || !actor->IsA(static_cast<UClass*>(summonClass))) return;
        UBPC_Player_StrafingProto_C* strafing = static_cast<ABP_Shell_Summon_C*>(static_cast<AActor*>(actor))->Strafing_Component;
        if (!strafing) return;
        UObject* layerClass = LoadAsset(layerPath);
        auto& linked = actor->Mesh->LinkedInstances;
        for (int i = 0; i < linked.Num(); i++)
        {
            if (!linked[i] || linked[i]->Class != layerClass) continue;
            auto* layer = static_cast<UABPL_Locomotion_MotionMatching_C*>(static_cast<UObject*>(linked[i]));
            if (layer->StrafingComponent == strafing) continue;
            Log("фантом: в слой локомоции подставлен компонент стрейфа (было %s; Character %s, MovementComponent %s)",
                layer->StrafingComponent ? "задано" : "пусто", layer->Character ? "задан" : "пуст",
                layer->MovementComponent ? "задан" : "пуст");
            layer->StrafingComponent = strafing;
        }
    }

    bool Puppet::Spawn(APawn* ownPawn)
    {
        ACharacter* own = AsCharacter(ownPawn);
        if (!own || !own->Mesh) return false;

        UClass* cls = nullptr;
        if (UObject* loaded = LoadAsset(PuppetClassPath); loaded && loaded->IsA(UClass::StaticClass()))
            cls = static_cast<UClass*>(loaded);
        bool sparta = cls != nullptr;
        if (!cls) cls = ACharacter::StaticClass();

        const Snapshot& s = interp.Latest();
        FTransform transform{};
        transform.Rotation.W = 1.0;
        transform.Translation = FVector{ s.pos[0], s.pos[1], s.pos[2] };
        transform.Scale3D = FVector{ 1.0, 1.0, 1.0 };
        AActor* spawned = UGameplayStatics::BeginDeferredActorSpawnFromClass(ownPawn, cls, transform,
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn, nullptr, ESpawnActorScaleMethod::MultiplyWithRoot);
        if (!spawned)
        {
            Log("фантом: не удалось создать актора %s", cls->GetName().c_str());
            return false;
        }
        // До FinishSpawning: без ИИ-контроллера (у призыва это BP_AIController_Shell с деревом поведения)
        auto* pawn = static_cast<APawn*>(spawned);
        pawn->AutoPossessAI = EAutoPossessAI::Disabled;
        *reinterpret_cast<UClass**>(&pawn->AIControllerClass) = nullptr;
        // Звук шагов: у призыва нет аудиоданных игрока, а подставленные позже компонент не подхватывает (18.11: данные подтянуты,
        // звука всё равно нет) — подставить до появления, пока компонент ещё не готовился
        if (ownPawn && ownPawn->IsA(ACharacter::StaticClass()))
            Log("фантом: звук шагов до появления — %s", PresetPhantomFoley(static_cast<ACharacter*>(ownPawn), static_cast<ACharacter*>(spawned)) ? "данные игрока подставлены" : "компонента или данных нет");
        UGameplayStatics::FinishSpawningActor(spawned, transform, ESpawnActorScaleMethod::MultiplyWithRoot);
        actor = static_cast<ACharacter*>(spawned);
        actorIndex = actor->Index;
        actorWorld = UWorld::GetWorld();

        // Коллизия нужна: попадания определяются по ней — без неё удары врагов хоста проходили сквозь фантома гостя
        // и гость не получал урона. Положение ставим без проверки столкновений, так что фантом не застревает.
        // Простой персонаж (запасной класс) — без коллизии
        if (!sparta) actor->SetActorEnableCollision(false);
        if (!sparta)
        {
            // Простой персонаж: капсула, смещение меша и анимация — как у своего
            if (own->CapsuleComponent && actor->CapsuleComponent)
            {
                actor->CapsuleComponent->SetCapsuleSize(own->CapsuleComponent->GetScaledCapsuleRadius(),
                    own->CapsuleComponent->GetScaledCapsuleHalfHeight(), false);
            }
            actor->Mesh->K2_SetRelativeLocationAndRotation(own->Mesh->RelativeLocation, own->Mesh->RelativeRotation,
                false, nullptr, true);
            if (PuppetAnimation) actor->Mesh->SetAnimInstanceClass(own->Mesh->AnimClass);
        }
        else if (!PuppetAnimation)
        {
            actor->Mesh->SetAnimInstanceClass(nullptr);
        }
        actor->Mesh->SetSkeletalMeshAsset(own->Mesh->GetSkeletalMeshAsset());  // пока не пришла внешность
        // Статуя знака: без коллизии (сквозь неё проходят, удары её не задевают), враги не видят, мир вокруг не грузит
        if (statue)
        {
            actor->SetActorEnableCollision(false);
            AddLooseTag(actor, "State.Invisible");
            Log("фигура знака: коллизия выключена, для врагов невидима");
        }
        if (!statue) {
        // Источник загрузки World Partition: мир подгружается и вокруг другого игрока, вместе с врагами. Иначе враги у
        // гостя вдали от хоста оставались без ключа хоста и были спрятаны (тест 05.11). Уничтожается вместе с фантомом
        FTransform noOffset{};
        noOffset.Scale3D = FVector{ 1.0, 1.0, 1.0 };
        UActorComponent* streaming = actor->AddComponentByClass(UWorldPartitionStreamingSourceComponent::StaticClass(), false, noOffset, false);
        Log("фантом: источник загрузки мира %s, включён %d, обновление костей вне экрана %d", streaming ? "добавлен" : "НЕ добавлен",
            streaming ? static_cast<UWorldPartitionStreamingSourceComponent*>(streaming)->IsStreamingSourceEnabled() : 0,
            static_cast<int>(actor->Mesh->VisibilityBasedAnimTickOption));
        // Враги вдали от хоста появляются, только когда хост смотрит в сторону гостя (пользователь 08.11): источник фантома
        // по умолчанию, а у своего игрока игра задаёт форму и приоритет (BPFL_WorldStreaming). Разведка: все источники в лог
        auto shapesText = [](const TArray<FStreamingSourceShape>& shapes) {
            std::string text;
            char buffer[200];
            for (const FStreamingSourceShape& s : shapes)
            {
                snprintf(buffer, sizeof(buffer), " [сетка %d x%.2f, радиус %.0f, сектор %d %.0f°, смещение (%.0f %.0f %.0f), поворот %.0f]", s.bUseGridLoadingRange,
                    s.LoadingRangeScale, s.Radius, s.bIsSector, s.SectorAngle, s.Location.X, s.Location.Y, s.Location.Z, s.Rotation.Yaw);
                text += buffer;
            }
            return text.empty() ? std::string(" [нет форм]") : text;
        };
        if (auto* controller = static_cast<APlayerController*>(own->Controller); controller && controller->IsA(APlayerController::StaticClass()))
            Log("источник загрузки: контроллер игрока — включён %d, приоритет %d, формы:%s", controller->bEnableStreamingSource,
                static_cast<int>(controller->StreamingSourcePriority), shapesText(controller->StreamingSourceShapes).c_str());
        TArray<UActorComponent*> ownSources = own->K2_GetComponentsByClass(UWorldPartitionStreamingSourceComponent::StaticClass());
        for (UActorComponent* each : ownSources)
        {
            auto* source = static_cast<UWorldPartitionStreamingSourceComponent*>(each);
            Log("источник загрузки: %s на своём персонаже — включён %d, приоритет %d, поведение %d, состояние %d, формы:%s", source->Class->GetName().c_str(),
                source->bStreamingSourceEnabled, static_cast<int>(source->Priority), static_cast<int>(source->TargetBehavior),
                static_cast<int>(source->TargetState), shapesText(source->Shapes).c_str());
        }
        if (streaming)
        {
            auto* phantomSource = static_cast<UWorldPartitionStreamingSourceComponent*>(streaming);
            // Хост отводит камеру от далёкого гостя — у хоста выгружаются участки вокруг фантома вместе с врагами (08.11 20:42:53,
            // 7 врагов в 98–121 м). Источники на своём персонаже у игры — Highest, у фантома был Normal: ставим как у игрока
            phantomSource->Priority = EStreamingSourcePriority::Highest;
            // Прогон 08.11 20:55: враги в 15–40 м от фантома выгружались (актор в (0,0,0)), а спавнеров при этом загружено больше —
            // похоже, участки вокруг фантома только «загружены», но не активны (EndPlay спавнера убирает врага). Нужна активация
            Log("источник загрузки: у фантома было состояние %d — ставлю 1 (Activated)", static_cast<int>(phantomSource->TargetState));
            phantomSource->TargetState = EStreamingSourceTargetState::Activated;
            Log("источник загрузки: у фантома — приоритет %d, поведение %d, формы:%s", static_cast<int>(phantomSource->Priority),
                static_cast<int>(phantomSource->TargetBehavior), shapesText(phantomSource->Shapes).c_str());
        }
        streamingActor = SpawnStreamingSource(actor);
        streamingIndex = streamingActor ? streamingActor->Index : -1;
        Log("фантом: игровой источник загрузки (StreamingSource) %s", streamingActor ? streamingActor->GetName().c_str() : "НЕ создан");
        // Разведка (09.11): на отладочной карте источники фантома стояли в X=-77988 при госте в X≈+78000 — откуда знак
        {
            FVector at = actor->K2_GetActorLocation(), scale = actor->GetActorScale3D();
            FVector sourceAt = streamingActor ? streamingActor->K2_GetActorLocation() : FVector{};
            Log("источник загрузки: фантом в (%.0f %.0f %.0f), масштаб (%.2f %.2f %.2f); игровой источник в (%.0f %.0f %.0f)", at.X, at.Y, at.Z,
                scale.X, scale.Y, scale.Z, sourceAt.X, sourceAt.Y, sourceAt.Z);
        }
        // Форма источников фантома — как у контроллера игрока (без формы источник участков не держит)
        {
            auto* controller = static_cast<APlayerController*>(own->Controller);
            if (controller && controller->IsA(APlayerController::StaticClass()))
            {
                bool component = streaming && CopyControllerStreamingShapes(controller, static_cast<UWorldPartitionStreamingSourceComponent*>(streaming));
                bool gameSource = streamingActor && CopyControllerStreamingShapes(controller, static_cast<AStreamingSource*>(streamingActor)->StreamingSource);
                Log("источник загрузки: форма контроллера скопирована фантому — компонент %d, игровой источник %d", component, gameSource);
            }
        }
        }  // !statue
        SetMovementDriven(actor, true);
        RestoreHealth();
        // Враг (захватчик — для остальных, остальные — для захватчика): своя команда враждебная, захват цели на нём оставляем
        if (sparta && !enemy) RemoveTargetable(own);
        if (enemy)
        {
            bool ok = SetCharacterTeam(actor, EnemyTeam);
            Log("фантом: враг — команда %s %s", EnemyTeam, ok ? "поставлена" : "не поставлена");
        }
        linkedLayers.clear();
        haveApplied = false;
        ghostApplied = false;
        // Плавное появление — у всех, кроме фигуры знака (у неё свой полупрозрачный вид)
        fading = !statue;
        fadeStart = -1;  // время начала — в первом TickFadeIn (после внешности)
        fadeMaterial = nullptr;
        fadeSaved.clear();
        hostileMaterial = nullptr;
        collisionMatched = targetableAdded = false;
        havePos = false;
        appearanceDirty = haveAppearance;

        for (const std::string& tag : activeCues) ApplyGameplayCue(actor, tag, CueKind::Add);
        Log("фантом создан: %s в (%.0f, %.0f, %.0f)", cls->GetName().c_str(), s.pos[0], s.pos[1], s.pos[2]);
        return true;
    }

    void Puppet::ApplyAppearance()
    {
        bool fresh = !haveApplied;
        // Смена слоёв анимации посреди монтажа (добивание, лечение) обрывала его — ждём конца монтажа, но не дольше 3 с (15.11)
        if (!fresh && PuppetAnimation && appearance.layers != applied.layers)
        {
            UAnimInstance* anim = actor->Mesh ? actor->Mesh->GetAnimInstance() : nullptr;
            ULONGLONG nowMs = GetTickCount64();
            if (anim && anim->GetCurrentActiveMontage() && (layerWaitSince == 0 || nowMs - layerWaitSince < 3000))
            {
                if (layerWaitSince == 0) layerWaitSince = nowMs;
                return;  // appearanceDirty остаётся — повтор в следующем кадре
            }
        }
        layerWaitSince = 0;
        appearanceDirty = false;
        bool meshChanged = false;
        if (!appearance.mesh.empty() && (fresh || appearance.mesh != applied.mesh))
        {
            UObject* mesh = LoadAsset(appearance.mesh);
            if (mesh && mesh->IsA(USkeletalMesh::StaticClass()))
            {
                actor->Mesh->SetSkeletalMeshAsset(static_cast<USkeletalMesh*>(mesh));
                meshChanged = !fresh;
                Log("фантом: внешность %s", appearance.mesh.c_str());
            }
            else
            {
                Log("фантом: меш %s не загрузился — остаётся свой", appearance.mesh.c_str());
            }
        }
        if (PuppetAnimation && (fresh || appearance.layers != applied.layers))
        {
            // Слои анимации: отключить ушедшие, подключить новые (локомоция живёт в слое — без него только стойка). Оставшиеся не
            // трогаем: раньше перецеплялись все при каждой смене (слои 4↔5 в бою по 1–2 раза в секунду)
            std::vector<UClass*> wanted;
            for (auto& path : appearance.layers)
            {
                UObject* loaded = LoadAsset(path);
                if (loaded && loaded->IsA(UClass::StaticClass())) wanted.push_back(static_cast<UClass*>(loaded));
            }
            for (auto it = linkedLayers.begin(); it != linkedLayers.end();)
            {
                bool keep = IsAlive(it->first, it->second) && std::find(wanted.begin(), wanted.end(), it->first) != wanted.end();
                if (!keep && IsAlive(it->first, it->second)) actor->Mesh->UnlinkAnimClassLayers(it->first);
                it = keep ? it + 1 : linkedLayers.erase(it);
            }
            for (UClass* cls : wanted)
                if (std::none_of(linkedLayers.begin(), linkedLayers.end(), [&](const auto& l) { return l.first == cls; }))
                {
                    actor->Mesh->LinkAnimClassLayers(cls);
                    linkedLayers.emplace_back(cls, cls->Index);
                }
            Log("фантом: слоёв анимации %zu из %zu", linkedLayers.size(), appearance.layers.size());
        }
        ApplyMaterials(fresh);
        ghostApplied = false;  // материалы скина поставлены заново — призрачный вид поверх них ещё раз
        ApplyWeapons(fresh || !appearance.SameWeaponSet(applied));
        applied = appearance;
        haveApplied = true;
        if (meshChanged) ApplyAttachables();  // видимость одежды — сразу вместе с мешем, а не при следующей проверке (до 1 с)
        if (meshChanged) ResetShellDetachData("смена меша");
    }

    // Материалы истинной формы (MI_DarkBro_*: MI_Uber_Char с USE SHELL DETACH) берут эффект отрыва оболочки из Custom Primitive
    // Data меша: 9 и 15 — сила сдвига вершин, 11 — свечение, 12–14 — вектор отрыва. У игрока их ведут GC_ShellEffect_Severed и
    // Transform и в конце обнуляют (BPFL_VFX::ResetWPOPrimitiveData: 9 и 15 = 0). На фантоме этих эффектов нет (Transform
    // не пропускаем: тряска и постобработка у нас) — после выбивания истинная форма фантома оставалась размазанной полосами (13.11, 15.11).
    // Обнуляем, как игра в покое. Только для истинной формы: у оболочек те же индексы могут значить другое
    void Puppet::ResetShellDetachData(const char* when)
    {
        if (appearance.mesh.find("/Shells/DarkForm") == std::string::npos) return;
        USkeletalMeshComponent* mesh = actor->Mesh;
        const TArray<float>& data = mesh->CustomPrimitiveDataInternal.Data;
        static constexpr int32_t Indices[] = { 9, 11, 12, 13, 14, 15 };
        // Индекса нет в массиве — материал берёт своё значение по умолчанию (не обязательно 0); у игрока сброс их уже записал
        std::string found;
        for (int32_t index : Indices)
            if (index >= data.Num())
                found += " [" + std::to_string(index) + "] нет";
            else if (data[index] != 0.0f)
                found += " [" + std::to_string(index) + "]=" + std::to_string(data[index]);
        if (found.empty()) return;
        if (detachLogs++ < 20) Log("фантом: данные отрыва оболочки на меше (%s, всего %d):%s — обнуляю", when, data.Num(), found.c_str());
        for (int32_t index : Indices) mesh->SetCustomPrimitiveDataFloat(index, 0.0f);
    }

    void Puppet::ApplyAttachables()
    {
        constexpr int MaxLogs = 40;
        std::vector<AttachableSlot> current = ReadAttachables(actor);
        // Лишнее: надето на фантоме, а у игрока в этой ячейке пусто
        for (const AttachableSlot& slot : current)
        {
            bool wanted = std::any_of(appearance.attachables.begin(), appearance.attachables.end(),
                [&](const AttachableInfo& item) { return item.mask == slot.mask && item.category == slot.category; });
            if (wanted) continue;
            if (attachableLogs++ < MaxLogs)
                Log("фантом: снимаю %s %s (категория %d)", slot.mask ? "маску" : "одежду", slot.cls->GetName().c_str(), slot.category);
            SetAttachable(actor, slot.mask, slot.category, nullptr);
        }
        for (const AttachableInfo& item : appearance.attachables)
        {
            auto have = std::find_if(current.begin(), current.end(),
                [&](const AttachableSlot& slot) { return slot.mask == item.mask && slot.category == item.category; });
            UObject* loaded = LoadAsset(item.path);
            if (!loaded || !loaded->IsA(UClass::StaticClass()))
            {
                if (attachableLogs++ < MaxLogs) Log("фантом: предмет %s не загрузился", item.path.c_str());
                continue;
            }
            auto* cls = static_cast<UClass*>(loaded);
            if (have == current.end() || have->cls != cls)
            {
                if (attachableLogs++ < MaxLogs)
                    Log("фантом: надеваю %s %s (категория %d), видимость %d", item.mask ? "маску" : "одежду", cls->GetName().c_str(), item.category, item.visible);
                SetAttachable(actor, item.mask, item.category, cls);
                continue;  // видимость — при следующей проверке, предмет только что появился
            }
            if (have->visible != item.visible)
            {
                if (attachableLogs++ < MaxLogs)
                    Log("фантом: %s %s — видимость %d", item.mask ? "маска" : "одежда", cls->GetName().c_str(), item.visible);
                SetAttachableVisible(actor, item.mask, item.category, item.visible);
            }
        }
    }

    void Puppet::ApplyMaterials(bool logAll)
    {
        constexpr int MaxLogs = 40;
        if (logAll)
        {
            // Разведка: есть ли у игрока другие меши (части скина вне основного меша) — сравнить со строкой в логе второй копии
            TArray<UActorComponent*> meshes = actor->K2_GetComponentsByClass(USkeletalMeshComponent::StaticClass());
            Log("фантом: материалов прислано %zu, слотов у меша %d, скелетных мешей у фантома %d", appearance.materials.size(),
                actor->Mesh->GetNumMaterials(), meshes.Num());
        }
        for (size_t i = 0; i < appearance.materials.size(); i++)
        {
            int32_t slot = static_cast<int32_t>(i);
            if (appearance.materials[i].empty() || slot >= actor->Mesh->GetNumMaterials()) continue;
            UMaterialInterface* current = actor->Mesh->GetMaterial(slot);
            UObject* wanted = LoadAsset(appearance.materials[i]);
            if (!wanted || !wanted->IsA(UMaterialInterface::StaticClass()))
            {
                if (materialLogs++ < MaxLogs) Log("фантом: материал %s не загрузился", appearance.materials[i].c_str());
                continue;
            }
            if (logAll && materialLogs++ < MaxLogs)
                Log("фантом: слот %d — %s, нужен %s", slot, current ? current->GetName().c_str() : "нет", wanted->GetName().c_str());
            if (current == wanted) continue;
            if (!logAll && materialLogs++ < MaxLogs)
                Log("фантом: материал слота %d сменён на %s, возвращаю %s", slot, current ? current->GetName().c_str() : "нет", wanted->GetName().c_str());
            actor->Mesh->SetMaterial(slot, static_cast<UMaterialInterface*>(wanted));
        }
    }

    // Оружие: при смене набора — всё снять и выдать то же, что у игрока (кроме дополнительного: его игра создаёт
    // сама вместе с основным), затем разложить как у игрока: в руки или в ножны — по тем же сокетам.
    // Без оружия в руках motion matching не выбирает базу движений
    void Puppet::ApplyWeapons(bool respawn)
    {
        if (!actor->IsA(ASpartaCharacter::StaticClass())) return;
        UWeaponsComponent* weapons = static_cast<ASpartaCharacter*>(actor)->WeaponsComponent;
        if (!weapons) return;
        if (respawn)
        {
            RemoveAllWeapons(weapons);
            int equipped = 0, wanted = 0;
            for (auto& w : appearance.weapons)
            {
                if (w.additional) continue;
                wanted++;
                UObject* loaded = LoadAsset(w.path);
                if (loaded && loaded->IsA(UClass::StaticClass()) && SpawnAndEquipWeapon(weapons, static_cast<UClass*>(loaded)))
                    equipped++;
            }
            Log("фантом: оружия выдано %d из %d", equipped, wanted);
        }

        std::vector<ASpartaWeapon*> instances = AllWeapons(weapons);
        std::string inHand;
        for (auto& w : appearance.weapons)
        {
            UObject* cls = LoadAsset(w.path);
            auto it = std::find_if(instances.begin(), instances.end(), [&](ASpartaWeapon* i) { return i && i->Class == cls; });
            if (it == instances.end()) continue;
            ASpartaWeapon* weapon = *it;
            *it = nullptr;  // одинаковое оружие — по экземпляру на запись
            // «None» — оружие откреплено (смерть игрока): такую раскладку не повторяем, иначе оружие фантома пропадало
            if (!w.socket.empty() && w.socket != "None")
            {
                if (w.inHand)
                    WeaponPutInHand(weapon, w.socket);
                else
                    WeaponStow(weapon, w.socket);
                // Огнестрел PutInHand не переносит (у игрока его в руки берёт способность прицела) — оставался за
                // спиной. Не тот сокет — прикрепляем сами
                std::string actual = AttachSocket(weapon);
                if (actual != w.socket)
                {
                    AttachWeapon(weapon, actor, w.socket);
                    Log("фантом: %s — игра оставила в %s, прикреплено к %s", weapon->Class->GetName().c_str(),
                        actual.c_str(), AttachSocket(weapon).c_str());
                }
            }
            WeaponHide(weapon, w.hidden);
            // Только сам меш: дочерние формы (хитбоксы оружия) скрыты в игре, с распространением они становились видны
            if (USkeletalMeshComponent* mesh = weapon->WeaponMesh)
            {
                mesh->SetVisibility(!w.meshHidden, false);
                mesh->SetHiddenInGame(w.meshHidden, false);
            }
            if (w.inHand) inHand += (inHand.empty() ? "" : ", ") + weapon->Class->GetName();
        }
        Log("фантом: в руках %s", inHand.empty() ? "ничего" : inHand.c_str());
    }

    void Puppet::ApplyMontages(double renderTime)
    {
        while (!montages.empty() && montages.front().time / 1000.0 <= renderTime)
        {
            MontageEvent event = std::move(montages.front());
            montages.pop_front();
            if (renderTime - event.time / 1000.0 > 1.0) continue;  // накопились, пока фантома не было
            // Лечение у игрока — аддитивный наклон торса: на фантоме он запускался, но его не было видно (тест 05.11).
            // Показываем полный монтаж той же длины (слот UpperBody, ноги продолжают идти)
            for (size_t at; (at = event.path.find(HealAdditiveMontage)) != std::string::npos;)
                event.path.replace(at, sizeof(HealAdditiveMontage) - 1, HealFullMontage);
            ApplyMontageEvent(actor, event);
            // Разведка: монтажи лечения и предметов (тест 05.11: отправляются, но на фантоме не видны)
            if (event.path.find("Healing") != std::string::npos || event.path.find("UseItem") != std::string::npos)
            {
                UAnimInstance* anim = actor->Mesh ? actor->Mesh->GetAnimInstance() : nullptr;
                UAnimMontage* playing = anim ? anim->GetCurrentActiveMontage() : nullptr;
                Log("монтаж фантома: %s, активен %s, скорость %.2f, с %.2f с", event.path.c_str(),
                    playing ? playing->GetName().c_str() : "нет", event.rate, event.position);
            }
        }
    }
}
