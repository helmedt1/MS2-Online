#include "Enemies.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <vector>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Sparta_classes.hpp"
#include "Sparta_parameters.hpp"
#include "AIModule_classes.hpp"
#include "AIModule_parameters.hpp"
#include "BP_Spawner_classes.hpp"
#pragma warning(pop)
#include "../Log.h"
#include "Unreal.h"

using namespace SDK;

namespace game
{
    namespace
    {
        // Ячейка мира, в которой лежит актор: Outer актора — уровень, его Outer — мир ячейки World Partition
        std::string CellName(const UObject* actor)
        {
            const UObject* level = actor ? actor->Outer : nullptr;
            const UObject* world = level ? level->Outer : nullptr;
            return world ? world->GetName() : "?";
        }

        std::string Describe(const AActor* actor)
        {
            if (!actor) return "нет";
            FVector p = const_cast<AActor*>(actor)->K2_GetActorLocation();
            char text[96];
            sprintf_s(text, " [%s] (%.0f, %.0f, %.0f) ячейка ", actor->Class->GetName().c_str(), p.X, p.Y, p.Z);
            return actor->GetName() + text + CellName(actor);
        }
    }

    void DumpEnemies(APawn* own, double radiusMeters)
    {
        if (!own)
        {
            Log("враги: нет своего персонажа");
            return;
        }
        // Массив заполняет движок, SDK его не освобождает — только по клавише
        TArray<AActor*> actors;
        UGameplayStatics::GetAllActorsOfClass(own, ASpartaAICharacter::StaticClass(), &actors);
        FVector center = own->K2_GetActorLocation();

        struct Row
        {
            double distance;
            ASpartaAICharacter* actor;
        };
        std::vector<Row> rows;
        for (int i = 0; i < actors.Num(); i++)
        {
            auto* actor = static_cast<ASpartaAICharacter*>(actors[i]);
            if (!actor) continue;
            FVector p = actor->K2_GetActorLocation();
            double d = sqrt((p.X - center.X) * (p.X - center.X) + (p.Y - center.Y) * (p.Y - center.Y) +
                (p.Z - center.Z) * (p.Z - center.Z)) / 100.0;
            if (d <= radiusMeters) rows.push_back({ d, actor });
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.distance < b.distance; });
        Log("==== враги в радиусе %.0f м: %zu (всего ИИ-персонажей в мире %d), я в (%.0f, %.0f, %.0f)", radiusMeters,
            rows.size(), actors.Num(), center.X, center.Y, center.Z);
        for (auto& row : rows)
        {
            ASpartaAICharacter* a = row.actor;
            FVector p = a->K2_GetActorLocation();
            std::string health = "нет компонента";
            if (a->HealthComponent)
            {
                char text[64];
                sprintf_s(text, "%.0f/%.0f, смерть %d", Health(a->HealthComponent), MaxHealth(a->HealthComponent),
                    DeathState(a->HealthComponent));
                health = text;
            }
            Log("  %5.1f м  %s  [%s]  (%.0f, %.0f, %.0f)  HP %s  контроллер %s  команда %s", row.distance,
                a->GetName().c_str(), a->Class->GetName().c_str(), p.X, p.Y, p.Z, health.c_str(),
                a->Controller ? a->Controller->Class->GetName().c_str() : "нет", a->Team.TagName.ToString().c_str());
            // Кандидаты в устойчивый ключ врага на двух ПК: имена самих врагов — номера объектов, разные в каждом запуске
            Log("         ячейка %s | владелец %s | инстигатор %s", CellName(a).c_str(), Describe(a->Owner).c_str(),
                Describe(a->Instigator).c_str());
        }
    }

    namespace
    {
        constexpr double ScanInterval = 2.0;       // хост: как часто искать новых/пропавших врагов
        // хост: состояние врагов рядом с игроками. 15 раз в секунду, как у игроков: при 10 между снимками проходило
        // 100 мс + кадр хоста, а показ отстаёт на 120 (Interp::InterpDelay) — один поздний снимок, и копия шла по прямой
        constexpr double StateInterval = 1.0 / 15;
        constexpr double MontageInterval = 0.05;   // хост: проверка монтажей (атак) врагов рядом с игроками
        constexpr double SyncRadius = 100.0 * 100; // см: дальше от всех игроков — не рассылаем
        constexpr double MatchInterval = 1.0;      // гость: поиск своих врагов для ключей хоста
        constexpr double MatchDistance = 100.0;    // см: допуск совпадения точки появления
        // см: запасной допуск, если точного совпадения нет. 60 м давали рассинхрон: копия садилась на чужой ключ за 29–51 м и
        // прыгала к нему, а настоящая пара оставалась без ключа (тест 05.11)
        constexpr double LooseMatchDistance = 1500.0;
        // Враг хоста рядом с гостем, а копии нет (своя пара появилась дальше допуска): он бил невидимкой (автотест 06.11, ToxicStalker,
        // свой спрятан за 28.9 м). Копией становится свой спрятанный того же класса. Не создаём нового: мир мог ещё догрузиться
        // (настоящая пара появлялась через ~10 с), а без спавнера у врага здоровье 0 и нет контроллера. Радиус мал: дальше ключ не срочен
        constexpr double MissingCopyRadius = 1200.0;  // см: от своего персонажа
        constexpr double MissingCopyDelay = 8.0;      // с: сначала даём шанс своему спавнеру (ClientRequestSpawners)
        constexpr float HealthTolerance = 5.0f;    // гость: расхождение здоровья с хостом, после которого выравниваем
        constexpr double AuditInterval = 3.0;      // хост: снимок для сверки
        constexpr double AuditSummaryInterval = 15.0;  // гость: итог сверки в лог
        constexpr int AuditMaxLogs = 300;          // гость: строк о расхождениях за запуск

        UAnimMontage* ActiveMontage(ASpartaAICharacter* actor)
        {
            UAnimInstance* anim = actor->Mesh ? actor->Mesh->GetAnimInstance() : nullptr;
            return anim ? anim->GetCurrentActiveMontage() : nullptr;
        }

        // Есть ли part в text без учёта регистра (латиница: имена ассетов пишут то HitReaction, то Hitreactions)
        bool ContainsNoCase(const std::string& text, const std::string& part)
        {
            auto it = std::search(text.begin(), text.end(), part.begin(), part.end(),
                [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
            return it != text.end();
        }

        std::string ClassPath(UClass* cls)
        {
            static std::map<UClass*, std::string> cache;  // PathName отдаёт строку движка — не чаще раза на класс
            auto it = cache.find(cls);
            if (it != cache.end()) return it->second;
            return cache[cls] = PathName(cls);
        }

        // Враждебный ИИ-персонаж (не NPC, не фантом игрока — у фантома нет контроллера)
        bool IsSyncedEnemy(ASpartaAICharacter* actor)
        {
            return actor->Controller && actor->Team.TagName.ToString().rfind("Team.Hostile", 0) == 0;
        }

        // Точка появления: ИИ-контроллер остаётся там, где враг появился, и совпадает на обоих ПК
        FVector SpawnPoint(ASpartaAICharacter* actor)
        {
            return actor->Controller ? actor->Controller->K2_GetActorLocation() : actor->K2_GetActorLocation();
        }

        // Спавнер закончил настройку врага: до этого нет контроллера и здоровье 0, а сам он далеко от своей точки (автотест 06.11, 1300–1400 м)
        bool EnemySpawnReady(ASpartaAICharacter* actor)
        {
            return actor->Controller && actor->HealthComponent && Health(actor->HealthComponent) > 0.0f;
        }

        // Все спавнеры загруженной части мира (BP_Spawner_C и наследники). Массив заполняет движок, SDK его не освобождает — звать раз в секунды
        std::vector<ABP_Spawner_C*> AllSpawners(APawn* context)
        {
            std::vector<ABP_Spawner_C*> result;
            UClass* cls = ABP_Spawner_C::StaticClass();  // класс блупринта: его может ещё не быть
            if (!cls) return result;
            TArray<AActor*> actors;
            UGameplayStatics::GetAllActorsOfClass(context, cls, &actors);
            for (int i = 0; i < actors.Num(); i++)
                if (actors[i]) result.push_back(static_cast<ABP_Spawner_C*>(actors[i]));
            return result;
        }

        std::vector<ASpartaAICharacter*> AllAICharacters(APawn* context)
        {
            // Массив заполняет движок, SDK его не освобождает — звать раз в секунды
            TArray<AActor*> actors;
            UGameplayStatics::GetAllActorsOfClass(context, ASpartaAICharacter::StaticClass(), &actors);
            std::vector<ASpartaAICharacter*> result;
            for (int i = 0; i < actors.Num(); i++)
                if (actors[i]) result.push_back(static_cast<ASpartaAICharacter*>(actors[i]));
            return result;
        }

        double DistSq(const FVector& a, const std::array<double, 3>& b)
        {
            return (a.X - b[0]) * (a.X - b[0]) + (a.Y - b[1]) * (a.Y - b[1]) + (a.Z - b[2]) * (a.Z - b[2]);
        }

        bool SameKey(const EnemyInfoMsg& a, const EnemyInfoMsg& b)
        {
            FVector p{ a.spawn[0], a.spawn[1], a.spawn[2] };
            return a.cls == b.cls && DistSq(p, { b.spawn[0], b.spawn[1], b.spawn[2] }) <= MatchDistance * MatchDistance;
        }

        // Враг из той же точки появления снова жив (возрождение врагов при перезагрузке ячейки мира) — его ключ больше
        // не «убит», иначе гость убивал свою копию нового врага по старой смерти
        void ForgetDeath(std::vector<EnemyInfoMsg>& deadKeys, const EnemyInfoMsg& alive)
        {
            std::erase_if(deadKeys, [&](const EnemyInfoMsg& key) { return SameKey(key, alive); });
        }
    }

    // ---------------- хост ----------------

    // Цель прыгала между игроками по 2–4 раза в секунду (тест 05.11: цель 25.9 м ↔ 49.6 м), враг срывал погоню и атаку и
    // выглядел так, будто не видит гостя. Держим ближайшего, сменяем только на заметно более близкого. Только у врагов,
    // которые уже выбрали целью одного из игроков (без этого враг не сагрится сам); дальше 60 м не держим, чтобы мог забыть
    void EnemySync::HostStartRiposte(uint16_t id, const MontageEvent& event, AActor* phantom, double now)
    {
        for (HostEnemy& enemy : hostEnemies)
        {
            if (enemy.info.id != id || !IsAlive(enemy.actor, enemy.index)) continue;
            // Голый монтаж ИИ перебивал атакой через 0.2 с (тест 12.11: Riposte → Headbutt, у гостя тоже), поэтому — как в игре:
            // парная анимация жертвы (GA_PairedAnimation), её ведёт способность, жертва подтягивается к фантому
            bool paired = phantom && TriggerPairedParticipantOnly(phantom, enemy.actor, LoadAsset(event.path));
            UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
            UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
            bool playing = montage && montage->GetName().find("Riposte") != std::string::npos;
            if (!playing) ApplyMontageEvent(enemy.actor, event);
            enemy.riposte = true;
            enemy.riposteAt = now;
            Log("добивание: гость, враг %d %s, монтаж %s — %s", id, enemy.actor->Class->GetName().c_str(),
                event.path.substr(event.path.rfind('.') + 1).c_str(),
                playing ? "парная анимация" : paired ? "парная не запустилась, голый монтаж" : "голый монтаж");
            return;
        }
    }

    bool EnemySync::HostIsRiposting(uint16_t id) const
    {
        for (const HostEnemy& enemy : hostEnemies)
            if (enemy.info.id == id) return enemy.riposte;
        return false;
    }

    void EnemySync::HostDeferKill(uint16_t id)
    {
        for (HostEnemy& enemy : hostEnemies)
            if (enemy.info.id == id) enemy.deferKill = true;
    }

    void EnemySync::HostFinishRipostes(double now)
    {
        constexpr double MinTime = 0.3, MaxTime = 15.0;
        for (HostEnemy& enemy : hostEnemies)
        {
            if (!enemy.riposte || !IsAlive(enemy.actor, enemy.index) || now - enemy.riposteAt < MinTime) continue;
            UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
            UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
            if (montage && montage->GetName().find("Riposte") != std::string::npos && now - enemy.riposteAt < MaxTime) continue;
            enemy.riposte = false;
            if (!enemy.deferKill || !enemy.actor->HealthComponent) continue;
            enemy.deferKill = false;
            Log("добивание: монтаж кончился — смерть врага %d", enemy.info.id);
            SetHealth(enemy.actor->HealthComponent, 0.0f);
            SendDeathEvent(enemy.actor);
        }
    }

    std::vector<std::array<double, 3>> EnemySync::ClientFreeKeys() const
    {
        std::vector<std::array<double, 3>> keys;
        for (const auto& [id, enemy] : clientEnemies)
            // С именем спавнера — точный путь (ClientRequestSpawners), здесь только запасной поиск по расстоянию
            if (!enemy.actor && !enemy.killed && enemy.info.spawner.empty()) keys.push_back({ enemy.info.spawn[0], enemy.info.spawn[1], enemy.info.spawn[2] });
        return keys;
    }

    // Гость добивает: монтаж жертвы на копии (его запускает способность игрока) — хосту, иначе у него обычная смерть (тест 05.11)
    void EnemySync::ClientSendRiposte(double now, APawn* own)
    {
        constexpr double FallbackDelay = 0.15, NearDistance = 800.0;
        auto* character = own && own->IsA(ACharacter::StaticClass()) ? static_cast<ACharacter*>(own) : nullptr;
        UAnimInstance* ownAnim = character && character->Mesh ? character->Mesh->GetAnimInstance() : nullptr;
        UAnimMontage* ownMontage = ownAnim ? ownAnim->GetCurrentActiveMontage() : nullptr;
        if (!ownMontage || ownMontage->GetName().find("Riposte") == std::string::npos)
        {
            ownRiposteMontage = nullptr;
            return;
        }
        if (ownMontage != ownRiposteMontage)
        {
            ownRiposteMontage = ownMontage;
            ownRiposteStart = now;
            riposteSent = false;
        }
        if (riposteSent) return;
        FVector from = own->K2_GetActorLocation();
        uint16_t nearestId = 0;
        ASpartaAICharacter* nearest = nullptr;
        double best = NearDistance * NearDistance;
        auto send = [&](uint16_t id, const std::string& path, float position, float rate) {
            MontageEvent event;
            event.time = static_cast<uint32_t>(now * 1000.0);
            event.play = true;
            event.path = path;
            event.position = position;
            event.rate = rate;
            net::ByteWriter w;
            w.U16(id);
            event.Write(w);
            Send(GameMsg::EnemyRiposte, w, true);
            riposteSent = true;
            lastOwnRiposteId = id;
            lastOwnRiposteAt = now;
            Log("добивание: сообщаю хосту, враг %d, монтаж %s", id, path.substr(path.rfind('.') + 1).c_str());
        };
        for (auto& [id, enemy] : clientEnemies)
        {
            if (!enemy.actor || !IsAlive(enemy.actor, enemy.index)) continue;
            UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
            UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
            if (montage && montage->GetName().find("Riposte") != std::string::npos)
            {
                send(id, PathName(montage), anim->Montage_GetPosition(montage), anim->Montage_GetPlayRate(montage));
                return;
            }
            FVector p = enemy.actor->K2_GetActorLocation();
            double d = (p.X - from.X) * (p.X - from.X) + (p.Y - from.Y) * (p.Y - from.Y);
            if (d < best)
            {
                best = d;
                nearest = enemy.actor;
                nearestId = id;
            }
        }
        // На копии монтажа нет — имя по образцу A_X_Riposte_Player_Montage → A_X_Riposte_<Враг>_Montage
        if (!nearest || now - ownRiposteStart < FallbackDelay) return;
        std::string path = PathName(ownMontage), cls = nearest->Class->GetName();
        if (cls.rfind("BP_", 0) == 0) cls = cls.substr(3);
        if (cls.size() > 2 && cls.compare(cls.size() - 2, 2, "_C") == 0) cls.resize(cls.size() - 2);
        const std::string from2 = "_Player_Montage", to = "_" + cls + "_Montage";
        for (size_t at; (at = path.find(from2)) != std::string::npos;) path.replace(at, from2.size(), to);
        send(nearestId, path, static_cast<float>(now - ownRiposteStart), 1.0f);
    }

    void EnemySync::SetAggroTest(int mode, const std::string& label)
    {
        if (aggroMode >= 0)
        {
            std::string names;
            int started = 0;
            for (const auto& [name, count] : aggro.montages)
            {
                started += count;
                names += " " + name + "=" + std::to_string(count);
            }
            constexpr double SampleSeconds = 0.25;
            double seconds = aggro.samples * SampleSeconds;
            Log("замер: %s — враго-секунд %.0f, цель верна %.0f%%, движется %.0f%%, в монтаже %.0f%%, среднее расстояние %.1f м, монтажей %d, попаданий по хосту %d, по фантому %d;%s",
                aggroLabel.c_str(), seconds, aggro.samples ? 100.0 * aggro.onTarget / aggro.samples : 0.0,
                aggro.samples ? 100.0 * aggro.moving / aggro.samples : 0.0, aggro.samples ? 100.0 * aggro.inMontage / aggro.samples : 0.0,
                aggro.samples ? aggro.distance / aggro.samples / 100.0 : 0.0, started, aggro.hitsOwn, aggro.hitsPhantom, names.c_str());
            Log("замер: %s — у цели State.Invisible %.0f%%, State.Death %.0f%% (проверок %d)", aggroLabel.c_str(),
                aggro.targetChecks ? 100.0 * aggro.targetInvisible / aggro.targetChecks : 0.0,
                aggro.targetChecks ? 100.0 * aggro.targetDeath / aggro.targetChecks : 0.0, aggro.targetChecks);
            for (const auto& [name, c] : aggro.classes)
                Log("замер: %s — класс %s: замеров %d, до цели ≤2 м %.0f%%, ≤4 м %.0f%%, ≤5 м %.0f%%, FightTarget верен %.0f%%", aggroLabel.c_str(), name.c_str(), c.samples,
                    100.0 * c.within200 / c.samples, 100.0 * c.within400 / c.samples, 100.0 * c.within500 / c.samples, 100.0 * c.fightTarget / c.samples);
            for (const auto& [name, c] : aggro.classes)
                if (c.zone)
                    Log("замер: %s — зона 2–5 м, %s: замеров %d, 2–3 м %d, 3–4 м %d, 4–5 м %d, движется %.0f%%, в монтаже %.0f%%, повёрнут к цели (≤30°) %.0f%%, средний угол %.0f°, MoveTo idle/wait/pause/moving %d/%d/%d/%d",
                        aggroLabel.c_str(), name.c_str(), c.zone, c.bin23, c.bin34, c.bin45, 100.0 * c.zoneMoving / c.zone, 100.0 * c.zoneMontage / c.zone,
                        100.0 * c.facing / c.zone, c.angle / c.zone, c.moveStatus[0], c.moveStatus[1], c.moveStatus[2], c.moveStatus[3]);
            for (const auto& [name, c] : aggro.classes)
            {
                std::string tasks;
                for (const auto& [task, count] : c.tasks) tasks += " [" + task + "]=" + std::to_string(count);
                if (!tasks.empty()) Log("замер: %s — задачи в зоне, %s:%s", aggroLabel.c_str(), name.c_str(), tasks.c_str());
            }
            for (const auto& [name, count] : aggro.decorators)
                Log("замер: %s — проверка %s: прошла %d, не прошла %d", aggroLabel.c_str(), name.c_str(), count.first, count.second);
            std::string abilities;
            for (const auto& [name, count] : aggro.abilities) abilities += " " + name + "=" + std::to_string(count);
            Log("замер: %s — способности:%s", aggroLabel.c_str(), abilities.c_str());
        }
        aggro = AggroStats{};
        aggroMode = mode;
        aggroLabel = label;
        if (mode < 0) aggroTarget = nullptr;
    }

    void EnemySync::AggroNoteCall(UObject* object, bool isDecorator, void* params)
    {
        if (!aggroTarget) return;
        if (!isDecorator)
        {
            aggro.abilities[object->Class->GetName()]++;
            return;
        }
        if (!params) return;
        auto* check = static_cast<Params::BTDecorator_BlueprintBase_PerformConditionCheckAI*>(params);
        if (!check->ControlledPawn || HostIdOf(check->ControlledPawn) == 0) return;
        auto* enemy = static_cast<ASpartaAICharacter*>(check->ControlledPawn);
        if (enemy->CurrentTarget != aggroTarget) return;
        auto& count = aggro.decorators[enemy->Class->GetName() + " / " + object->Class->GetName()];
        if (check->ReturnValue) count.first++;
        else count.second++;
    }

    void EnemySync::AggroNoteHit(bool onOwn)
    {
        if (aggroMode < 0) return;
        if (onOwn) aggro.hitsOwn++;
        else aggro.hitsPhantom++;
    }

    void EnemySync::HostHoldTargets(double now, const std::vector<AActor*>& targets)
    {
        constexpr double Interval = 0.25, Refresh = 1.0, HoldDistance = 6000.0, SwitchRatio = 1.3, SwitchMargin = 300.0;
        // Замена выбывшей цели — только на напарника рядом: при 60 м враги бежали к далёкому хосту (пользователь 08.11, в логах 20–52 м)
        constexpr double ReplaceDistance = 2000.0;
        constexpr float OverrideTime = 2.0f;
        if (now - lastTargetHold < Interval) return;
        lastTargetHold = now;
        auto distance = [](const FVector& a, AActor* target) {
            FVector b = target->K2_GetActorLocation();
            return sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y));
        };
        aggroTarget = aggroMode >= 0 && aggroMode < static_cast<int>(targets.size()) ? targets[aggroMode] : nullptr;
        if (aggroTarget)
        {
            aggro.targetChecks++;
            if (GameplayTagCount(aggroTarget, "State.Invisible") > 0) aggro.targetInvisible++;
            if (GameplayTagCount(aggroTarget, "State.Death") > 0) aggro.targetDeath++;
        }
        for (HostEnemy& enemy : hostEnemies)
        {
            if (enemy.dead || !IsAlive(enemy.actor, enemy.index)) continue;
            AActor* current = enemy.actor->CurrentTarget;
            FVector from = enemy.actor->K2_GetActorLocation();
            // Цель погибла, а второй игрок жив и рядом: враг выходил из боя, пока его ИИ сам не найдёт новую (тест 06.11). Только если он уже дрался
            if (current && std::find(targets.begin(), targets.end(), current) == targets.end() && !aggroTarget)
            {
                AActor* next = nullptr;
                double nextDistance = ReplaceDistance;
                for (AActor* each : targets)
                {
                    double d = distance(from, each);
                    if (d < nextDistance)
                    {
                        next = each;
                        nextDistance = d;
                    }
                }
                if (next && current->IsA(ACharacter::StaticClass()))
                {
                    static int logs = 0;
                    if (logs++ < 40) Log("цель врага %d %s: прежняя цель выбыла — сразу %s, до неё %.1f м", enemy.info.id, enemy.actor->Class->GetName().c_str(),
                        next->Class->GetName().c_str(), nextDistance / 100.0);
                    SetEnemyTargetOverride(enemy.actor, next, OverrideTime);
                    enemy.overrideTarget = next;
                    enemy.overrideAt = now;
                }
                continue;
            }
            if (!current || std::find(targets.begin(), targets.end(), current) == targets.end()) continue;
            if (aggroTarget)
            {
                constexpr double AggroRadius = 2500.0;  // см: дальше враг в счёт фазы не идёт
                // Опыт: хватает ли билетов — у фантома их всегда с запасом (-ms2tickets=N)
                static const int forcedTickets = [] {
                    const wchar_t* found = wcsstr(GetCommandLineW(), L"-ms2tickets=");
                    return found ? _wtoi(found + 12) : 0;
                }();
                if (forcedTickets > 0)
                    for (AActor* each : targets)
                        if (each->IsA(ASpartaCharacter::StaticClass()) && !SetAvailableTickets(enemy.actor, each, "AI.Ticket.Approach", forcedTickets) && aggro.ticketFails++ < 3)
                            Log("замер: билеты для %s не заданы", each->Class->GetName().c_str());
                double toTarget = distance(from, aggroTarget);
                if (toTarget > AggroRadius) continue;
                if (now - enemy.overrideAt >= Refresh || enemy.overrideTarget != aggroTarget)
                {
                    SetEnemyTargetOverride(enemy.actor, aggroTarget, OverrideTime);
                    enemy.overrideTarget = aggroTarget;
                    enemy.overrideAt = now;
                }
                FVector v = enemy.actor->GetVelocity();
                aggro.samples++;
                if (current == aggroTarget) aggro.onTarget++;
                if (v.X * v.X + v.Y * v.Y > 50.0 * 50.0) aggro.moving++;
                if (ActiveMontage(enemy.actor)) aggro.inMontage++;
                aggro.distance += toTarget;
                AggroStats::PerClass& perClass = aggro.classes[enemy.actor->Class->GetName()];
                perClass.samples++;
                if (toTarget <= 200.0) perClass.within200++;
                if (toTarget <= 400.0) perClass.within400++;
                if (toTarget <= 500.0) perClass.within500++;
                if (BlackboardActor(enemy.actor, "FightTarget") == aggroTarget) perClass.fightTarget++;
                if (toTarget > 200.0 && toTarget <= 500.0)
                {
                    perClass.zone++;
                    if (toTarget <= 300.0) perClass.bin23++;
                    else if (toTarget <= 400.0) perClass.bin34++;
                    else perClass.bin45++;
                    if (v.X * v.X + v.Y * v.Y > 50.0 * 50.0) perClass.zoneMoving++;
                    if (ActiveMontage(enemy.actor)) perClass.zoneMontage++;
                    uint8_t status = EnemyMoveStatus(enemy.actor);
                    if (status < 4) perClass.moveStatus[status]++;
                    perClass.tasks[(ActiveMontage(enemy.actor) ? "монтаж: " : "") + ActiveBTTask(enemy.actor)]++;
                    FVector t = aggroTarget->K2_GetActorLocation();
                    double toYaw = atan2(t.Y - from.Y, t.X - from.X) * 180.0 / 3.14159265358979;
                    double delta = fabs(fmod(toYaw - enemy.actor->K2_GetActorRotation().Yaw + 540.0, 360.0) - 180.0);
                    perClass.angle += delta;
                    if (delta <= 30.0) perClass.facing++;
                }
                continue;
            }
            AActor* nearest = nullptr;
            double nearestDist = 0;
            for (AActor* target : targets)
            {
                double d = distance(from, target);
                if (!nearest || d < nearestDist)
                {
                    nearest = target;
                    nearestDist = d;
                }
            }
            if (nearestDist > HoldDistance) continue;
            // Держать выбранного раньше: current сам прыгает, поэтому сравниваем с нашим
            AActor* held = enemy.overrideTarget && std::find(targets.begin(), targets.end(), enemy.overrideTarget) != targets.end()
                ? enemy.overrideTarget : current;
            AActor* best = distance(from, held) > nearestDist * SwitchRatio + SwitchMargin ? nearest : held;
            if (best == enemy.overrideTarget && now - enemy.overrideAt < Refresh) continue;
            SetEnemyTargetOverride(enemy.actor, best, OverrideTime);
            enemy.overrideTarget = best;
            enemy.overrideAt = now;
        }
    }

    ASpartaAICharacter* NearestHostileEnemy(APawn* own, double& distance)
    {
        ASpartaAICharacter* nearest = nullptr;
        FVector from = own->K2_GetActorLocation();
        for (ASpartaAICharacter* actor : AllAICharacters(own))
        {
            if (!IsSyncedEnemy(actor) || actor->bHidden) continue;
            if (!actor->HealthComponent || DeathState(actor->HealthComponent) != 0) continue;
            FVector p = actor->K2_GetActorLocation();
            double dx = p.X - from.X, dy = p.Y - from.Y, dz = p.Z - from.Z;
            double d = sqrt(dx * dx + dy * dy + dz * dz);
            if (!nearest || d < distance)
            {
                nearest = actor;
                distance = d;
            }
        }
        return nearest;
    }

    void EnemySync::HostTick(double now, APawn* own, const std::vector<std::array<double, 3>>& players,
        const std::vector<AActor*>& targets)
    {
        if (!own) return;
        ActivatePendingEnemies(now, own);
        // Пока есть гость — без бюджета анимации: враги у гостя вне экрана хоста должны играть монтажи. Раз в секунду:
        // бюджет свой у каждого мира, и игра может включить его снова (тогда «включён тик меша» в логе не упадёт до нуля)
        if (now - lastBudgetSet >= 1.0)
        {
            lastBudgetSet = now;
            bool wantOff = targets.size() > 1;
            if (wantOff || budgetOff)
            {
                bool done = SetAnimationBudgetEnabled(own, !wantOff);
                if (wantOff != budgetOff)
                    Log("враги (хост): бюджет анимации движка %s%s", wantOff ? "выключен — в сессии есть гость" : "включён снова — гостей нет",
                        done ? "" : " (функция не найдена)");
                budgetOff = wantOff;
            }
        }
        if (now - lastCoopTune >= 1.0)
        {
            lastCoopTune = now;
            HostCoopTune(own, targets, players.size() > 1);  // первый в players — свой персонаж
        }
        HostHoldTargets(now, targets);
        HostKeepNearPhantoms(now, own, players);
        HostFinishRipostes(now);
        if (targets.size() > 1 && now - lastTicketCheck >= 10.0)
        {
            lastTicketCheck = now;
            CheckTickets(own, targets);
        }
        if (now - lastScan >= ScanInterval)
        {
            lastScan = now;
            scanPlayers = players;
            HostScan(own);
            if (players.size() > 1) HostCheckTarGolemDeath(now);
        }
        if (now - lastStates >= StateInterval)
        {
            lastStates = now;
            HostSendStates(now, players);
        }
        if (now - lastMontageCheck >= MontageInterval)
        {
            lastMontageCheck = now;
            HostKeepAnimating(now);
            HostCheckMontages(now);
        }
        if (now - lastAudit >= AuditInterval)
        {
            lastAudit = now;
            HostSendAudit(now);
        }
        // Разведка: кого враг считает целью (тест 05.11: гостя атакуют вяло — «атаковал и пошёл по своим делам»)
        if (now - lastTargetCheck >= 0.25)
        {
            lastTargetCheck = now;
            for (HostEnemy& enemy : hostEnemies)
            {
                if (enemy.dead || !IsAlive(enemy.actor, enemy.index) || enemy.actor->CurrentTarget == enemy.lastTarget) continue;
                AActor* target = enemy.actor->CurrentTarget;
                if (targetLogs++ < 300)
                {
                    FVector a = enemy.actor->K2_GetActorLocation();
                    double dist = -1;
                    if (target)
                    {
                        FVector b = target->K2_GetActorLocation();
                        dist = sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y)) / 100.0;
                    }
                    Log("цель врага %d %s: %s, до неё %.1f м", enemy.info.id, enemy.actor->Class->GetName().c_str(),
                        target ? target->Class->GetName().c_str() : "нет", dist);
                }
                enemy.lastTarget = target;
            }
        }
    }

    // Враги возле далёкого гостя исчезали (09.11): GA_AllEnemies_RetreatAndDespawn уводит врага домой и уничтожает, если игрок
    // (GetPlayerCharacter — только хост) не в триггере его спавна. Обе способности уборки не запускаются при теге
    // AI.Options.DisableLeashAndDespawn — вешаем его врагам у фантома и снимаем, когда фантом ушёл
    void EnemySync::HostKeepNearPhantoms(double now, APawn* own, const std::vector<std::array<double, 3>>& players)
    {
        constexpr double KeepRadius = 5000.0, ReleaseRadius = 7000.0;  // см
        if (now - lastKeepNear < 1.0) return;
        lastKeepNear = now;
        FVector ownPos = own->K2_GetActorLocation();
        lastOwn = { ownPos.X, ownPos.Y, ownPos.Z };
        lastPlayers = players;
        int added = 0, removed = 0;
        for (HostEnemy& enemy : hostEnemies)
        {
            if (enemy.dead || !IsAlive(enemy.actor, enemy.index)) continue;
            FVector at = enemy.actor->K2_GetActorLocation();
            double nearest = -1;
            for (const auto& p : players)
            {
                if (fabs(p[0] - ownPos.X) + fabs(p[1] - ownPos.Y) < 1.0) continue;  // это я
                double d = sqrt((at.X - p[0]) * (at.X - p[0]) + (at.Y - p[1]) * (at.Y - p[1]));
                if (nearest < 0 || d < nearest) nearest = d;
            }
            if (!enemy.noDespawn && nearest >= 0 && nearest < KeepRadius)
            {
                AddLooseTag(enemy.actor, "AI.Options.DisableLeashAndDespawn");
                enemy.noDespawn = true;
                added++;
            }
            else if (enemy.noDespawn && (nearest < 0 || nearest > ReleaseRadius))
            {
                RemoveLooseTag(enemy.actor, "AI.Options.DisableLeashAndDespawn");
                enemy.noDespawn = false;
                removed++;
            }
        }
        static int logs = 0;
        if ((added || removed) && logs++ < 40) Log("враги (хост): не убирать у фантома — повешено %d, снято %d", added, removed);
    }

    bool EnemySync::ObserveTarGolemDeath(UObject* actor)
    {
        for (auto& enemy : hostEnemies)
        {
            if (!enemy.trackedLiveGolem || enemy.actor != actor) continue;
            if (enemy.golemEventSeen) return true;
            enemy.golemEventSeen = true;
            Log("Тарголем: хост получил сюжетное событие смерти");
            break;
        }
        return false;
    }

    void EnemySync::HostCheckTarGolemDeath(double now)
    {
        for (auto& enemy : hostEnemies)
        {
            if (!enemy.trackedLiveGolem || !enemy.dead || enemy.golemEventSeen) continue;
            if (enemy.golemEventDue < 0) enemy.golemEventDue = now + 2.0;
            if (now < enemy.golemEventDue || !IsAlive(enemy.actor, enemy.index)) continue;
            auto* boss = enemy.actor;
            UFunction* event = boss->Class->GetFunction("BP_TarGolem_C", TarGolemDeathHandler);
            if (!event)
            {
                enemy.trackedLiveGolem = false;
                Log("Тарголем: обработчик сюжетной смерти не найден");
                continue;
            }
            // ProcessEvent проходит через тот же хук, что и штатный OnBossDeath.
            Log("Тарголем: босс умер без сюжетного события — вызываю OnBossDeath у хоста");
            enemy.golemEventDue = (std::numeric_limits<double>::max)();
            boss->ProcessEvent(event, nullptr);
            return;
        }
    }

    void EnemySync::HostScan(APawn* own)
    {
        // Пропавшие (выгружены с ячейкой мира, уничтожены)
        for (auto it = hostEnemies.begin(); it != hostEnemies.end();)
        {
            bool alive = IsAlive(it->actor, it->index);
            // Ячейка мира выгружена, но объект ещё жив до сборки мусора: в начале координат, без контроллера и тика. Снимков по нему нет («далеко от игроков»),
            // и копия гостя застывала: не дерётся и не умирает, удары шли по цели с нулём здоровья (тест 06.11)
            bool unloaded = alive && !it->dead && !it->actor->Controller && !it->actor->IsActorTickEnabled();
            if (alive && !unloaded)
            {
                ++it;
                continue;
            }
            if (unloaded)
            {
                FVector ownPos = own->K2_GetActorLocation();
                double dx = it->info.spawn[0] - ownPos.X, dy = it->info.spawn[1] - ownPos.Y;
                // Разведка (08.11): выгрузка участка или заместитель врага (UnitProxy спавнера)? Где актор (выгруженный — в (0,0,0)),
                // спрятан ли он и как далеко от другого игрока (фантома)
                FVector at = it->actor->K2_GetActorLocation();
                double nearestOther = -1;
                for (const auto& p : scanPlayers)
                {
                    double ox = it->info.spawn[0] - p[0], oy = it->info.spawn[1] - p[1];
                    double d = sqrt(ox * ox + oy * oy) / 100.0;
                    if (fabs(p[0] - ownPos.X) + fabs(p[1] - ownPos.Y) < 1.0) continue;  // это я
                    if (nearestOther < 0 || d < nearestOther) nearestOther = d;
                }
                static int logs = 0;
                if (logs++ < 60)
                    Log("враги (хост): враг %d %s выгружен с участком мира, его точка в %.0f м от меня и в %.0f м от другого игрока; актор в (%.0f %.0f %.0f), спрятан %d",
                        it->info.id, it->actor->Class->GetName().c_str(), sqrt(dx * dx + dy * dy) / 100.0, nearestOther, at.X, at.Y, at.Z, it->actor->bHidden);
            }
            net::ByteWriter w;
            w.U16(it->info.id);
            Send(GameMsg::EnemyGone, w, true);
            it = hostEnemies.erase(it);
        }
        // Убитые: запомнить (новым гостям — тоже) и сказать гостям
        for (auto& enemy : hostEnemies)
        {
            if (enemy.dead || !enemy.actor->HealthComponent || DeathState(enemy.actor->HealthComponent) == 0) continue;
            enemy.dead = true;
            deadKeys.push_back(enemy.info);
            net::ByteWriter w;
            enemy.info.Write(w);
            Send(GameMsg::EnemyDead, w, true);
            UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
            UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
            Log("враги (хост): убит %s, монтаж %s", enemy.info.cls.c_str(), montage ? montage->GetName().c_str() : "нет");
        }
        // Новые
        int added = 0;
        int bonesChanged = 0, bonesWas = -1, withoutSpawner = 0;
        std::vector<ABP_Spawner_C*> spawners;
        bool spawnersLoaded = false;
        for (ASpartaAICharacter* actor : AllAICharacters(own))
        {
            if (!IsSyncedEnemy(actor)) continue;
            bool known = std::any_of(hostEnemies.begin(), hostEnemies.end(),
                [&](const HostEnemy& e) { return e.actor == actor && e.index == actor->Index; });
            if (known) continue;
            // Спавнер создал актора, но не закончил: он лежит в начале координат мира, без здоровья и контроллера. Гость получал ключ и снимки: копия
            // прыгала на 1300–1400 м и исчезала, а удары шли по цели с нулём здоровья, которая не умирает (автотест 06.11). Найдём при следующем поиске
            if (!EnemySpawnReady(actor)) continue;
            // Хост может не видеть врага, который бьёт гостя: без этого кости вне экрана не обновляются, оружие-рука
            // стоит на месте и удар проходит мимо, а снаряды (корни) работают — предположение по тесту 05.11, см. лог
            if (actor->Mesh && actor->Mesh->VisibilityBasedAnimTickOption != EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones)
            {
                bonesWas = static_cast<int>(actor->Mesh->VisibilityBasedAnimTickOption);
                actor->Mesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
                bonesChanged++;
            }
            HostEnemy enemy;
            enemy.actor = actor;
            enemy.index = actor->Index;
            enemy.info.id = nextId++;
            enemy.info.cls = ClassPath(actor->Class);
            FVector spawn = SpawnPoint(actor);
            enemy.info.spawn[0] = static_cast<float>(spawn.X);
            enemy.info.spawn[1] = static_cast<float>(spawn.Y);
            enemy.info.spawn[2] = static_cast<float>(spawn.Z);
            if (!spawnersLoaded)
            {
                spawnersLoaded = true;
                spawners = AllSpawners(own);
            }
            for (ABP_Spawner_C* spawner : spawners)
            {
                if (reinterpret_cast<UObject*>(spawner->SpawnedAICharacter) != actor) continue;
                enemy.info.spawner = spawner->GetName();
                // Разведка (09.11): участки сетки вокруг фантома загружены, а враги возле него выгружаются — в каком уровне (ячейка, слой
                // данных) лежит спавнер и сам враг
                static int levelLogs = 0;
                if (levelLogs++ < 60)
                {
                    UObject* spawnerLevel = spawner->Outer;
                    UObject* spawnerPackage = spawnerLevel ? spawnerLevel->Outer : nullptr;
                    UObject* enemyLevel = actor->Outer;
                    UObject* enemyPackage = enemyLevel ? enemyLevel->Outer : nullptr;
                    // В World Partition у каждой ячейки свой уровень «PersistentLevel» — отличаются пакетом; сверка с уровнем мира
                    UObject* spawnerFile = spawnerPackage ? spawnerPackage->Outer : nullptr;
                    UWorld* world = UWorld::GetWorld();
                    bool persistent = world && spawnerLevel == reinterpret_cast<UObject*>(world->PersistentLevel);
                    Log("враги (хост): уровень спавнера %s — %s / %s, пакет %s, постоянный уровень мира %d; врага — %s / %s", spawner->GetName().c_str(),
                        spawnerLevel ? spawnerLevel->GetName().c_str() : "нет", spawnerPackage ? spawnerPackage->GetName().c_str() : "нет",
                        spawnerFile ? spawnerFile->GetName().c_str() : "нет", persistent,
                        enemyLevel ? enemyLevel->GetName().c_str() : "нет", enemyPackage ? enemyPackage->GetName().c_str() : "нет");
                }
                break;
            }
            if (enemy.info.spawner.empty()) withoutSpawner++;
            if (!enemy.actor->HealthComponent || DeathState(enemy.actor->HealthComponent) == 0)
                ForgetDeath(deadKeys, enemy.info);
            net::ByteWriter w;
            enemy.info.Write(w);
            Send(GameMsg::EnemyInfo, w, true);
            enemy.trackedLiveGolem = actor->Class->GetName() == "BP_TarGolem_C" && actor->HealthComponent &&
                DeathState(actor->HealthComponent) == 0;
            hostEnemies.push_back(enemy);
            added++;
        }
        if (added) Log("враги (хост): новых %d, из них спавнер неизвестен у %d, всего %zu; кости вне экрана включены у %d (было %d)", added, withoutSpawner, hostEnemies.size(), bonesChanged, bonesWas);
    }

    void EnemySync::HostGuestHitApplied(uint8_t guest)
    {
        if (guest >= 1 && guest < net::MaxPlayers) hostGuestHits[guest - 1]++;
    }

    void EnemySync::ClientHitSent(uint8_t id, double now)
    {
        ownId = id;
        ownHitsSent++;
        ownHitAt = now;
    }

    void EnemySync::ResetHitCounters()
    {
        memset(hostGuestHits, 0, sizeof(hostGuestHits));
        ownHitsSent = 0;
        ownId = net::InvalidId;
        ownHitAt = -100;
    }

    void EnemySync::SendAllInfos(uint8_t to)
    {
        if (to >= 1 && to < net::MaxPlayers) hostGuestHits[to - 1] = 0;  // новый гость считает свои удары с нуля
        for (auto& enemy : hostEnemies)
        {
            enemy.lastIdle = nullptr;  // новому гостю — и позы покоя (HostCheckMontages разошлёт заново)
            if (enemy.dead) continue;
            net::ByteWriter w;
            enemy.info.Write(w);
            Send(GameMsg::EnemyInfo, w, true, to);
        }
        for (auto& key : deadKeys)
        {
            net::ByteWriter w;
            key.Write(w);
            Send(GameMsg::EnemyDead, w, true, to);
        }
    }

    void EnemySync::HostSendStates(double now, const std::vector<std::array<double, 3>>& players)
    {
        for (auto& enemy : hostEnemies)
        {
            if (!IsAlive(enemy.actor, enemy.index)) continue;
            FVector p = enemy.actor->K2_GetActorLocation();
            enemy.inRange = std::any_of(players.begin(), players.end(),
                [&](const std::array<double, 3>& pl) { return DistSq(p, pl) <= SyncRadius * SyncRadius; });
            if (!enemy.inRange) continue;
            EnemyStateMsg state;
            state.id = enemy.info.id;
            state.time = static_cast<uint32_t>(now * 1000.0);
            FRotator r = enemy.actor->K2_GetActorRotation();
            FVector v = enemy.actor->GetVelocity();
            state.pos[0] = static_cast<float>(p.X);
            state.pos[1] = static_cast<float>(p.Y);
            state.pos[2] = static_cast<float>(p.Z);
            state.yaw = static_cast<float>(r.Yaw);
            state.vel[0] = static_cast<float>(v.X);
            state.vel[1] = static_cast<float>(v.Y);
            state.vel[2] = static_cast<float>(v.Z);
            if (enemy.actor->HealthComponent)
            {
                state.health = Health(enemy.actor->HealthComponent);
                state.maxHealth = MaxHealthValue(enemy.actor->HealthComponent);
                state.death = DeathState(enemy.actor->HealthComponent);
            state.montage = enemy.lastMontage ? 1 : 0;
            }
            memcpy(state.guestHits, hostGuestHits, sizeof(hostGuestHits));
            net::ByteWriter w;
            state.Write(w);
            Send(GameMsg::EnemyState, w, false);
        }
    }

    // Сверка: снимок врагов рядом с игроками (см. Audit.h)
    void EnemySync::HostSendAudit(double now)
    {
        std::vector<AuditEntry> entries;
        for (auto& enemy : hostEnemies)
        {
            if (!enemy.inRange || !IsAlive(enemy.actor, enemy.index)) continue;
            AuditEntry entry;
            entry.id = enemy.info.id;
            FVector p = enemy.actor->K2_GetActorLocation();
            entry.pos[0] = static_cast<float>(p.X);
            entry.pos[1] = static_cast<float>(p.Y);
            entry.pos[2] = static_cast<float>(p.Z);
            if (enemy.actor->HealthComponent)
            {
                entry.health = Health(enemy.actor->HealthComponent);
                entry.dead = DeathState(enemy.actor->HealthComponent) != 0;
            }
            entry.hidden = enemy.actor->bHidden;
            if (UAnimMontage* montage = ActiveMontage(enemy.actor)) entry.montage = AuditHash(montage->GetName());
            if (auditFault && entries.empty()) entry.health += 100.0f;
            entries.push_back(entry);
        }
        for (size_t start = 0; start < entries.size(); start += AuditPerPacket)
        {
            size_t count = (std::min)(entries.size() - start, AuditPerPacket);
            net::ByteWriter w;
            w.U32(static_cast<uint32_t>(now * 1000.0));
            w.U16(static_cast<uint16_t>(hostEnemies.size()));
            w.U8(static_cast<uint8_t>(count));
            for (size_t i = 0; i < count; i++) entries[start + i].Write(w);
            Send(GameMsg::EnemyAudit, w, false);
        }
    }

    // Разведка (10.11): пользователь 09.11 видел, что враги «дёргаются»; в его логе гость 37 раз за 6 с запускал на копии
    // A_ParasiteKnight_Locomotion_PreAggro_Idle_Montage (у хоста каждый раз позиция 0.00). Почему хост так часто рассылает один
    // монтаж: 4+ рассылки за 2 с → строка в лог (не чаще раза в 10 с на врага)
    void EnemySync::NoteMontageBurst(HostEnemy& enemy, double now, UAnimMontage* montage, float position, float rate, bool changed, bool restarted, bool jumped)
    {
        if (now - enemy.burstStart > 2.0)
        {
            enemy.burstStart = now;
            enemy.burstSends = enemy.burstNew = enemy.burstRestart = enemy.burstJump = enemy.burstEmpty = 0;
        }
        enemy.burstSends++;
        // Последние монтажи и цель на момент каждой рассылки: не скачет ли цель между хостом и фантомом (ComeUp ↔ GoUnderground)
        {
            AActor* target = enemy.actor->CurrentTarget;
            std::string entry = (montage ? montage->GetName() : std::string("нет")) + "→" + (target ? target->Class->GetName() : std::string("нет"));
            if (enemy.burstTrail.size() >= 6) enemy.burstTrail.erase(enemy.burstTrail.begin());
            enemy.burstTrail.push_back(entry);
        }
        if (!montage) enemy.burstEmpty++;
        else if (changed) enemy.burstNew++;
        if (restarted) enemy.burstRestart++;
        if (jumped) enemy.burstJump++;
        if (enemy.burstSends < 4 || now - enemy.burstLogged < 10.0) return;
        enemy.burstLogged = now;
        FVector at = enemy.actor->K2_GetActorLocation();
        double toMe = -1, toOther = -1;
        toMe = sqrt((at.X - lastOwn[0]) * (at.X - lastOwn[0]) + (at.Y - lastOwn[1]) * (at.Y - lastOwn[1])) / 100.0;
        for (const auto& p : lastPlayers)
        {
            if (fabs(p[0] - lastOwn[0]) + fabs(p[1] - lastOwn[1]) < 1.0) continue;  // это я
            double d = sqrt((at.X - p[0]) * (at.X - p[0]) + (at.Y - p[1]) * (at.Y - p[1])) / 100.0;
            if (toOther < 0 || d < toOther) toOther = d;
        }
        USkeletalMeshComponent* mesh = enemy.actor->Mesh;
        Log("частый монтаж: враг %u %s, %d рассылок за 2 с (новый %d, пусто %d, заново %d, скачок %d), сейчас %s, позиция %.2f, скорость %.2f, "
            "замедление %.2f, тег не убирать %d, до меня %.0f м, до другого %.0f м, отрисован %d, тик анимации %d",
            enemy.info.id, enemy.actor->Class->GetName().c_str(), enemy.burstSends, enemy.burstNew, enemy.burstEmpty, enemy.burstRestart, enemy.burstJump,
            montage ? montage->GetName().c_str() : "нет", position, rate, enemy.actor->CustomTimeDilation, enemy.noDespawn ? 1 : 0, toMe, toOther,
            enemy.actor->WasRecentlyRendered(0.5f) ? 1 : 0, mesh ? static_cast<int>(mesh->VisibilityBasedAnimTickOption) : -1);
        std::string trail;
        for (const auto& e : enemy.burstTrail) trail += " | " + e;
        Log("частый монтаж, последние (монтаж→цель):%s", trail.c_str());
    }

    // Ручная игра 10.11 07:27 (строки «частый монтаж»): враги до агро в 100+ м от хоста и рядом с гостем (с тегом «не убирать»)
    // включали и выключали PreAggro_Idle по 7–8 раз за 2 с, позиция монтажа всегда 0.00 — анимация у хоста не идёт. Версия: игра
    // (UOptimizationSubsystem: прокси мешей, частота обновления по расстоянию до игрока-хоста) останавливает меш далёкого врага; без мода
    // такой враг ушёл бы домой и исчез, а тег держит его. Врагам у фантома меш не даём останавливать; что было выключено — в лог
    void EnemySync::SetCoopTuning(int healthPercent, int extraTickets)
    {
        coopHealthPercent = (std::max)(healthPercent, 10);
        coopTickets = (std::max)(extraTickets, 0);
        Log("сложность вдвоём: здоровье врагов %d%%, билетов атаки +%d на игрока", coopHealthPercent, coopTickets);
    }

    // Пока в мире есть гость — враги крепче и нападают плотнее (билеты UTicketSubsystem: сколько врагов сразу лезут на цель)
    // coop — в моём мире есть гость (и погибший: он наблюдает и вернётся после отдыха — не по живым целям, автотест 13.11)
    void EnemySync::HostCoopTune(APawn* own, const std::vector<AActor*>& targets, bool coop)
    {
        static const char* TicketTags[] = { "AI.Ticket.Approach", "AI.Ticket.OpportunityAttack" };
        float want = coop ? coopHealthPercent / 100.0f : 1.0f;
        int scaled = 0;
        for (auto& enemy : hostEnemies)
        {
            if (enemy.dead || fabsf(enemy.healthScale - want) < 0.001f || !IsAlive(enemy.actor, enemy.index)) continue;
            USpartaHealthComponent* health = enemy.actor->HealthComponent;
            if (!health || DeathState(health) != 0 || enemy.riposte) continue;
            ScaleMaxHealth(health, want / enemy.healthScale);
            enemy.healthScale = want;
            scaled++;
        }
        if (scaled) Log("сложность вдвоём: здоровье врагов ×%.2f у %d врагов", want, scaled);
        // Билеты: прибавить новым целям (свой персонаж после отдыха — новый актор), снять, когда гостей не стало
        auto boosted = [&](AActor* a) {
            return std::find(ticketBoosted.begin(), ticketBoosted.end(), std::make_pair(a, a->Index)) != ticketBoosted.end();
        };
        if (coop && coopTickets > 0)
        {
            for (AActor* target : targets)
            {
                if (!target || boosted(target)) continue;
                bool ok = true;
                for (const char* tag : TicketTags) ok &= AddAvailableTickets(own, target, tag, coopTickets);
                if (!ok) continue;  // цель ещё не в подсистеме (CheckTickets добавит) — в следующий раз
                ticketBoosted.push_back({ target, target->Index });
                Log("сложность вдвоём: билеты атаки +%d для %s", coopTickets, target->Class->GetName().c_str());
            }
        }
        else if (!ticketBoosted.empty())
        {
            for (AActor* target : targets)
                if (target && boosted(target))
                    for (const char* tag : TicketTags) AddAvailableTickets(own, target, tag, -coopTickets);
            ticketBoosted.clear();
            Log("сложность вдвоём: билеты атаки сняты — гостей нет");
        }
    }

    void EnemySync::RestoreCoopTuning(UObject* context)
    {
        int restored = 0;
        for (auto& enemy : hostEnemies)
        {
            if (enemy.healthScale == 1.0f || !IsAlive(enemy.actor, enemy.index) || !enemy.actor->HealthComponent) continue;
            ScaleMaxHealth(enemy.actor->HealthComponent, 1.0f / enemy.healthScale);
            enemy.healthScale = 1.0f;
            restored++;
        }
        for (auto& [actor, index] : ticketBoosted)
            if (context && IsAlive(actor, index))
                for (const char* tag : { "AI.Ticket.Approach", "AI.Ticket.OpportunityAttack" }) AddAvailableTickets(context, actor, tag, -coopTickets);
        if (restored || !ticketBoosted.empty()) Log("сложность вдвоём: сессия кончилась — здоровье возвращено %d врагам, билеты сняты", restored);
        ticketBoosted.clear();
    }

    void EnemySync::RestoreAnimationBudget(UObject* context)
    {
        if (!budgetOff) return;
        budgetOff = false;
        if (context && SetAnimationBudgetEnabled(context, true)) Log("враги (хост): бюджет анимации движка включён снова — сессия кончилась");
    }

    void EnemySync::HostKeepAnimating(double now)
    {
        for (auto& enemy : hostEnemies)
        {
            if (!enemy.noDespawn || enemy.dead || !IsAlive(enemy.actor, enemy.index)) continue;
            USkeletalMeshComponent* mesh = enemy.actor->Mesh;
            if (!mesh) continue;
            bool tick = mesh->IsComponentTickEnabled();
            bool pause = mesh->bPauseAnims, skeleton = mesh->bNoSkeletonUpdate;
            if (tick && !pause && !skeleton) continue;
            if (animFixLogs < 30)
            {
                animFixLogs++;
                Log("анимация врага у фантома была остановлена: враг %u %s, тик меша %d, пауза анимаций %d, без обновления скелета %d, URO %d, тик актора %d",
                    enemy.info.id, enemy.actor->Class->GetName().c_str(), tick ? 1 : 0, pause ? 1 : 0, skeleton ? 1 : 0,
                    mesh->bEnableUpdateRateOptimizations ? 1 : 0, enemy.actor->IsActorTickEnabled() ? 1 : 0);
            }
            if (!tick) { mesh->SetComponentTickEnabled(true); animFixTick++; }
            if (pause) { mesh->bPauseAnims = false; animFixPause++; }
            if (skeleton) { mesh->bNoSkeletonUpdate = false; animFixSkeleton++; }
        }
        if (now - lastAnimFixLog >= 5.0 && (animFixTick || animFixPause || animFixSkeleton))
        {
            lastAnimFixLog = now;
            Log("анимация врагов у фантома за 5 с: включён тик меша %d раз, снята пауза %d, включён скелет %d", animFixTick, animFixPause, animFixSkeleton);
            animFixTick = animFixPause = animFixSkeleton = 0;
        }
    }

    // Атаки и прочие действия врагов — монтажи; как у своего персонажа: новый или начатый заново — начало, пропал — конец
    void EnemySync::HostCheckMontages(double now)
    {
        for (auto& enemy : hostEnemies)
        {
            if (!enemy.inRange || !IsAlive(enemy.actor, enemy.index)) continue;
            UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
            UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
            float position = montage ? anim->Montage_GetPosition(montage) : 0.0f;
            if (aggroTarget && montage && montage != enemy.lastMontage && enemy.actor->CurrentTarget == aggroTarget) aggro.montages[montage->GetName()]++;
            // Скорость с учётом замедления времени актора (CSTimeDilation в монтаже): без него положение «убегало» от
            // ожидаемого, и GoUnderground рассылался заново по 20 раз в секунду — скелет дёргался (тест 05.11)
            float rate = montage ? anim->Montage_GetPlayRate(montage) * enemy.actor->CustomTimeDilation : 1.0f;
            // Монтаж может идти назад (HeadTree выходит из-под земли: GoUnderground со скоростью -1): без учёта этого каждая проверка казалась перезапуском, 20 рассылок в секунду (автотест 07.11)
            bool restarted = montage && montage == enemy.lastMontage &&
                (rate >= 0 ? position + 0.05f < enemy.lastMontagePosition : position - 0.05f > enemy.lastMontagePosition);
            // Способность перешла к другой секции того же монтажа (корни: прошли цель → возврат в обычное состояние):
            // у копии секция сама не сменится — застывала на петле
            float expected = enemy.lastMontagePosition + static_cast<float>(now - enemy.lastMontageTime) * rate;
            bool jumped = montage && montage == enemy.lastMontage && fabsf(position - expected) > MontageJumpTolerance &&
                now - enemy.lastMontageJump >= MontageJumpMinInterval;
            if (jumped) enemy.lastMontageJump = now;
            enemy.lastMontageTime = now;
            // Поза покоя: способности (GoUnderground, ComeUp) меняют её только у хоста — копия оставалась наверху
            // Видимость оружия (18.11: камень в руке громилы BP_Brigand_Ranged — оружие WP_Brigand_Ranged_BigRock, его прячет и
            // показывает способность — у копии гостя камня не было видно)
            if (now - enemy.lastWeaponCheck >= 0.5 && enemy.actor->WeaponsComponent)
            {
                enemy.lastWeaponCheck = now;
                uint32_t mask = 0;
                std::vector<ASpartaWeapon*> weapons = AllWeapons(enemy.actor->WeaponsComponent);
                for (size_t i = 0; i < weapons.size() && i < 32; i++)
                    if (WeaponIsHidden(weapons[i])) mask |= 1u << i;
                if (mask != enemy.weaponHiddenMask && !weapons.empty())
                {
                    enemy.weaponHiddenMask = mask;
                    net::ByteWriter w;
                    w.U16(enemy.info.id);
                    w.U32(mask);
                    Send(GameMsg::EnemyWeapons, w, true);
                }
            }
            if (UObject* idle = EnemyIdleAnimation(enemy.actor); idle && idle != enemy.lastIdle)
            {
                enemy.lastIdle = idle;
                net::ByteWriter w;
                w.U16(enemy.info.id);
                w.Str(PackPath(PathName(idle)));
                Send(GameMsg::EnemyIdle, w, true);
            }
            if (montage != enemy.lastMontage || restarted || jumped)
            {
                MontageEvent event;
                event.time = static_cast<uint32_t>(now * 1000.0);
                event.play = montage != nullptr;
                if (montage)
                {
                    event.path = PathName(montage);
                    event.position = position;
                    event.rate = rate;
                }
                net::ByteWriter w;
                w.U16(enemy.info.id);
                event.Write(w);
                Send(GameMsg::EnemyMontage, w, true);
                NoteMontageBurst(enemy, now, montage, position, rate, montage != enemy.lastMontage, restarted, jumped);
            }
            enemy.lastMontage = montage;
            enemy.lastMontagePosition = position;
        }
    }

    // ---------------- гость ----------------

    void EnemySync::OnInfo(const EnemyInfoMsg& info)
    {
        ClientEnemy& enemy = clientEnemies[info.id];
        if (enemy.actor) Release(enemy);
        enemy = ClientEnemy{};
        enemy.info = info;
        auditTracker.Forget(info.id);
        ForgetDeath(deadKeys, info);  // ключи шлются только живых врагов
        lastMatch = -100;  // искать сразу
    }

    void EnemySync::OnState(const EnemyStateMsg& state, double now)
    {
        auto it = clientEnemies.find(state.id);
        if (it == clientEnemies.end()) return;
        ClientEnemy& enemy = it->second;
        // Снимки ненадёжные: Interp старые отбрасывает, а здоровье ниже поднимается только из свежего
        bool stale = state.time < enemy.lastStateTime;
        if (stale && staleStateLogs++ < 30)
            Log("сверка: снимок врага %d пришёл не по порядку, опоздал на %u мс", state.id, enemy.lastStateTime - state.time);
        if (!stale) enemy.lastStateTime = state.time;
        enemy.lastStateAt = now;
        enemy.interp.Add(state.time, state.pos, state.yaw, state.vel, now);
        enemy.death = state.death;
        if (state.montage)
            enemy.noMontageSince = -1;
        else if (enemy.noMontageSince < 0)
            enemy.noMontageSince = now;
        if (!enemy.actor || enemy.killed || !IsAlive(enemy.actor, enemy.index) || !enemy.actor->HealthComponent) return;
        // Удары хоста повторяются у нас по-настоящему (EnemyHit) — здоровье только подтягиваем при заметном
        // расхождении: прямая запись атрибута не двигает полоску здоровья
        enemy.health = state.health;
        // Максимум — как у хоста (враги крепче вдвоём): до здоровья, иначе снимок упрётся в старый максимум
        if (state.maxHealth > 0.0f)
        {
            float localMax = MaxHealthValue(enemy.actor->HealthComponent);
            if (enemy.ownMaxHealth < 0.0f) enemy.ownMaxHealth = localMax;
            if (fabsf(localMax - state.maxHealth) > 0.5f) SetMaxHealthValue(enemy.actor->HealthComponent, state.maxHealth);
        }
        float local = Health(enemy.actor->HealthComponent);
        if (state.death == 0 && fabsf(local - state.health) > HealthTolerance)
        {
            // Снимок отправлен раньше, чем хост применил свой удар: подняв здоровье, он отменил бы удар до следующего снимка
            bool unacked = ownId >= 1 && ownId < net::MaxPlayers && state.guestHits[ownId - 1] != ownHitsSent && now - ownHitAt < OwnHitAckTimeout;
            if (state.health > local && (stale || unacked))
            {
                if (healthHeldLogs++ < 60)
                    Log("сверка: снимок не поднял здоровье копии %d: %.0f, в снимке %.0f (%s)", state.id, local, state.health, stale ? "опоздал" : "удар не подтверждён");
            }
            else
            {
                if (state.health > local && healthRaiseLogs++ < 60)
                    Log("сверка: здоровье копии %d поднято снимком: %.0f → %.0f", state.id, local, state.health);
                SetHealth(enemy.actor->HealthComponent, state.health);
            }
        }
        if (state.death != 0)
        {
            Log("враги (гость): %s умер у хоста", enemy.actor->GetName().c_str());
            enemy.killed = true;
            // Смерть — по часам хоста, в ClientTick: тогда в том же кадре за ней проигрывается монтаж смерти хоста
            // и перекрывает тот, что выбрала своя способность смерти (иначе анимации смерти у хоста и гостя разные).
            // Ведём и мёртвого: своя способность смерти тянула бы врага к своей цели — падал бы не там, где у хоста
            enemy.deathAt = state.time / 1000.0;
        }
    }

    void EnemySync::OnDead(const EnemyInfoMsg& key)
    {
        deadKeys.push_back(key);
        lastMatch = -100;  // найти и убить у себя сразу
    }

    // Смерть как от урона: Event.Death запускает способность смерти врага (анимация, отключение коллизии)
    void EnemySync::Kill(ASpartaAICharacter* actor, bool driven)
    {
        // Состояние смерти способность меняет не сразу — помним, кого уже убили, чтобы не слать событие повторно
        bool already = std::any_of(killedLocal.begin(), killedLocal.end(),
            [&](const auto& k) { return k.first == actor && k.second == actor->Index; });
        if (already || !actor->HealthComponent || DeathState(actor->HealthComponent) != 0) return;
        killedLocal.emplace_back(actor, actor->Index);
        if (!driven) SetMovementDriven(actor, false);  // своей смерти (падению, рэгдоллу) нужен компонент движения
        SendDeathEvent(actor);
        SetHealth(actor->HealthComponent, 0.0f);
        // У копии способность смерти состояние «умирает» не ставит (лог: «состояние после события 0») — иначе захват цели
        // оставался на трупе, и труп можно было захватить снова
        MarkDying(actor->HealthComponent);
        ReleaseLockOn(UGameplayStatics::GetPlayerPawn(actor, 0), actor);
        UAnimInstance* anim = actor->Mesh ? actor->Mesh->GetAnimInstance() : nullptr;
        UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
        Log("враги (гость): смерть %s — состояние после события %d, свой монтаж %s", actor->GetName().c_str(),
            DeathState(actor->HealthComponent), montage ? montage->GetName().c_str() : "нет");
    }

    void EnemySync::OnIdle(uint16_t id, const std::string& path)
    {
        auto it = clientEnemies.find(id);
        if (it == clientEnemies.end()) return;
        it->second.idlePath = path;
        if (it->second.actor && IsAlive(it->second.actor, it->second.index)) SetEnemyIdleAnimation(it->second.actor, path);
        if (path.find("Underground") == std::string::npos) MarkSurfaced(id, it->second);
        else it->second.surfaced = false;
    }

    namespace
    {
        void ApplyWeaponMask(ASpartaAICharacter* actor, uint32_t mask)
        {
            if (!actor || !actor->WeaponsComponent) return;
            std::vector<ASpartaWeapon*> weapons = AllWeapons(actor->WeaponsComponent);
            for (size_t i = 0; i < weapons.size() && i < 32; i++)
            {
                bool hidden = (mask >> i) & 1u;
                if (WeaponIsHidden(weapons[i]) != hidden) WeaponHide(weapons[i], hidden);
            }
        }
    }

    void EnemySync::OnWeapons(uint16_t id, uint32_t hiddenMask)
    {
        auto it = clientEnemies.find(id);
        if (it == clientEnemies.end()) return;
        it->second.weaponHiddenMask = hiddenMask;
        it->second.haveWeaponMask = true;
        if (it->second.actor && IsAlive(it->second.actor, it->second.index)) ApplyWeaponMask(it->second.actor, hiddenMask);
    }

    void EnemySync::OnMontage(uint16_t id, const MontageEvent& event)
    {
        auto it = clientEnemies.find(id);
        if (it == clientEnemies.end()) return;
        if (event.play) it->second.lastMontagePath = event.path;
        it->second.lastEvent = event;
        it->second.haveLastEvent = true;
        if (!it->second.actor) return;
        it->second.montages.push_back(event);
        while (it->second.montages.size() > 16) it->second.montages.pop_front();
    }

    void EnemySync::OnGone(uint16_t id)
    {
        auto it = clientEnemies.find(id);
        if (it == clientEnemies.end()) return;
        // Хост убрал труп: у нас его некому убрать (ИИ и способности копии остановлены)
        if (it->second.killed && it->second.actor && IsAlive(it->second.actor, it->second.index))
        {
            it->second.actor->SetActorHiddenInGame(true);
            it->second.actor->SetActorEnableCollision(false);
            Log("враги (гость): хост убрал труп %s — прячу", it->second.actor->GetName().c_str());
        }
        Release(it->second);
        clientEnemies.erase(it);
        auditTracker.Forget(id);
    }

    void EnemySync::OnAudit(net::ByteReader& payload)
    {
        double time = payload.U32() / 1000.0;
        auditHostTotal = payload.U16();
        int count = payload.U8();
        for (int i = 0; i < count; i++)
        {
            AuditEntry entry;
            if (!entry.Read(payload)) return;
            auto it = clientEnemies.find(entry.id);
            if (it != clientEnemies.end())
            {
                it->second.audit = entry;
                it->second.auditTime = time;
                continue;
            }
            // Ключа нет: EnemyInfo надёжное и должно было прийти раньше
            auditChecked++;
            auditMissing++;
            ClientAuditReport(entry.id, "ключа нет", entry, AuditLocal{}, nullptr);
        }
    }

    void EnemySync::ClientCheckAudit(uint16_t id, ClientEnemy& enemy, APawn* own)
    {
        AuditLocal local;
        if (enemy.actor && IsAlive(enemy.actor, enemy.index))
        {
            local.found = true;
            FVector p = enemy.actor->K2_GetActorLocation();
            local.pos[0] = static_cast<float>(p.X);
            local.pos[1] = static_cast<float>(p.Y);
            local.pos[2] = static_cast<float>(p.Z);
            if (enemy.actor->HealthComponent)
            {
                local.health = Health(enemy.actor->HealthComponent);
                local.dead = DeathState(enemy.actor->HealthComponent) != 0;
            }
            local.dead = local.dead || enemy.deathStarted;
            local.hidden = enemy.actor->bHidden;
            if (UAnimMontage* montage = ActiveMontage(enemy.actor)) local.montage = AuditHash(montage->GetName());
        }
        enemy.auditTime = -1;
        ClientAuditReport(id, enemy.info.cls.substr(enemy.info.cls.rfind('.') + 1), enemy.audit, local, own);
        auditChecked++;
        if (!local.found) auditMissing++;
    }

    void EnemySync::ClientAuditReport(uint16_t id, const std::string& cls, const AuditEntry& host, const AuditLocal& local, APawn* own)
    {
        uint8_t mask = AuditCompare(host, local);
        if (mask) auditDiffering++;
        AuditTracker::Result result = auditTracker.Update(id, mask);
        if (!result.fresh && !result.resolved) return;
        if (auditLogs >= AuditMaxLogs) return;
        if (++auditLogs == AuditMaxLogs) Log("сверка: достигнут предел строк, дальше только итоги");
        if (result.resolved) Log("сверка: враг %d %s снова совпадает: %s", id, cls.c_str(), AuditFieldNames(result.resolved).c_str());
        if (!result.fresh) return;
        auto found = clientEnemies.find(id);
        std::string lastMontage = found != clientEnemies.end() ? found->second.lastMontagePath : "";
        lastMontage = lastMontage.empty() ? "нет данных" : lastMontage.substr(lastMontage.rfind('.') + 1);
        if (!local.found)
        {
            // Расстояние — вдруг у гостя просто не подгружен участок мира
            double dist = -1;
            if (own)
                dist = sqrt(DistSq(own->K2_GetActorLocation(), { host.pos[0], host.pos[1], host.pos[2] })) / 100.0;
            Log("сверка: враг %d %s: нет копии у гостя (у хоста в (%.0f, %.0f, %.0f), до меня %.1f м, спрятан у хоста %d)", id, cls.c_str(),
                host.pos[0], host.pos[1], host.pos[2], dist, host.hidden);
            return;
        }
        float dx = host.pos[0] - local.pos[0], dy = host.pos[1] - local.pos[1], dz = host.pos[2] - local.pos[2];
        std::string ownMontage = "нет";
        if (found != clientEnemies.end() && found->second.actor && IsAlive(found->second.actor, found->second.index))
            if (UAnimMontage* montage = ActiveMontage(found->second.actor)) ownMontage = montage->GetName();
        Log("сверка: враг %d %s разошёлся: %s; расстояние %.1f м, здоровье хост %.0f / гость %.0f, мёртв %d/%d, спрятан %d/%d, "
            "монтаж у хоста %s (последний присланный %s), у гостя %s",
            id, cls.c_str(), AuditFieldNames(result.fresh).c_str(), sqrt(dx * dx + dy * dy + dz * dz) / 100.0, host.health, local.health,
            host.dead, local.dead, host.hidden, local.hidden, host.montage ? "есть" : "нет", lastMontage.c_str(), ownMontage.c_str());
    }

    void EnemySync::ClientAuditSummary(double now)
    {
        if (now - lastAuditSummary < AuditSummaryInterval) return;
        lastAuditSummary = now;
        if (!auditChecked) return;  // 0 проверок — хост не шлёт снимков или рядом с игроками нет врагов
        Log("сверка: проверено %d, с расхождением %d, из них без копии %d; ключей у гостя %zu, врагов у хоста %u, своих спрятанных %zu",
            auditChecked, auditDiffering, auditMissing, clientEnemies.size(), auditHostTotal, frozen.size());
        auditChecked = auditDiffering = auditMissing = 0;
    }

    void EnemySync::ClientTick(double now, APawn* own)
    {
        if (!own) return;
        ClientAuditSummary(now);
        ClientSendRiposte(now, own);
        if (now - lastMatch >= MatchInterval)
        {
            lastMatch = now;
            ClientMatch(own);
        }
        if (now - lastSpawnerRequest >= 2.0)
        {
            lastSpawnerRequest = now;
            ClientRequestSpawners(now, own);
        }
        ActivatePendingEnemies(now, own);
        for (auto& [id, enemy] : clientEnemies)
        {
            if (!enemy.actor)
            {
                if (enemy.auditTime >= 0) ClientCheckAudit(id, enemy, own);
                ClientPairMissing(id, enemy, now, own);
                continue;
            }
            if (!IsAlive(enemy.actor, enemy.index))
            {
                enemy.actor = nullptr;  // выгружен у нас — найдём заново, когда появится
                continue;
            }
            if (!enemy.interp.Ready()) continue;  // хост пока не шлёт (далеко от игроков) — стоит как есть
            double renderTime = enemy.interp.RenderTime(now);
            Snapshot s;
            if (enemy.interp.Sample(renderTime, s)) DriveCharacter(enemy.actor, s, enemy.lastPos, enemy.havePos);
            if (enemy.deathAt >= 0 && !enemy.deathStarted && renderTime >= enemy.deathAt)
            {
                enemy.deathStarted = true;
                Kill(enemy.actor, true);
            }
            // Мой удар сыграл копии реакцию (её выбирает игра у меня), а у хоста враг удар выдержал и атакует дальше: копия стояла
            // в реакции, а удары хоста по мне шли «без анимации» (17.11, через Steam: 13 из 55 ударов по гостю — в реакции копии).
            // Атака хоста ещё идёт — вернуть её копии с того места, где она у хоста
            // 18.11: только лёгкие реакции и только через 0.4 с — оглушение после парирования и слом стойки (Stun, KneeDrop) снимать
            // нельзя: добивание после парирования стало невозможным (враг бил дальше). За 0.4 с успевает прийти своя реакция хоста.
            // Так же — монтаж жертвы добивания хоста (враг лежит): мой удар по лежащему не должен его поднимать
            bool restored = false;
            if (!enemy.catchUp && !enemy.deathStarted && enemy.haveLastEvent && enemy.lastEvent.play && enemy.lastEvent.rate > 0 &&
                (ContainsNoCase(enemy.lastEvent.path, "Attack") || ContainsNoCase(enemy.lastEvent.path, "Riposte")))
                if (UObject* active = ActiveMontage(enemy.actor))
                {
                    std::string name = active->GetName();
                    static const char* heavy[] = { "Stun", "Knee", "Parr", "Stagger", "Knock", "Break", "Fall", "Death", "Riposte" };
                    bool light = ContainsNoCase(name, "HitReaction");
                    for (const char* h : heavy) light = light && !ContainsNoCase(name, h);
                    if (light && !ContainsNoCase(enemy.lastEvent.path, name))
                    {
                        if (enemy.localReactionSince < 0) enemy.localReactionSince = now;
                        UObject* asset = LoadAsset(enemy.lastEvent.path);
                        float length = asset && asset->IsA(UAnimMontage::StaticClass()) ? static_cast<UAnimMontage*>(asset)->SequenceLength : 0.0f;
                        double elapsed = renderTime - enemy.lastEvent.time / 1000.0;
                        if (now - enemy.localReactionSince >= 0.4 && length > 0.0f &&
                            enemy.lastEvent.position + elapsed * enemy.lastEvent.rate < length - 0.2f)
                        {
                            enemy.catchUp = true;
                            restored = true;
                            Log("монтаж копии %d: моя реакция %s перебила монтаж хоста — возвращаю его", id, name.c_str());
                        }
                        else restored = true;  // ждём: реакция ещё может прийти от хоста
                    }
                }
            if (!restored) enemy.localReactionSince = -1;
            if (enemy.catchUp) enemy.localReactionSince = -1;
            // Копию взяли, когда монтаж у хоста уже шёл: запустить его с того места, где он у хоста сейчас (зацикленный — по кругу)
            if (enemy.catchUp)
            {
                enemy.catchUp = false;
                UObject* asset = !enemy.deathStarted ? LoadAsset(enemy.lastEvent.path) : nullptr;
                if (asset && asset->IsA(UAnimMontage::StaticClass()))
                {
                    MontageEvent event = enemy.lastEvent;
                    float length = static_cast<UAnimMontage*>(asset)->SequenceLength;
                    double elapsed = (std::max)(0.0, renderTime - event.time / 1000.0);
                    float position = event.position + static_cast<float>(elapsed * event.rate);
                    if (length > 0.0f && position >= length) position = fmodf(position, length);
                    event.position = (std::max)(position, 0.0f);
                    ApplyMontageEvent(enemy.actor, event);
                    Log("монтаж копии %d %s: догоняю монтаж хоста %s с %.2f с (начат %.1f с назад)", id, enemy.actor->Class->GetName().c_str(),
                        event.path.substr(event.path.rfind('.') + 1).c_str(), event.position, elapsed);
                }
            }
            while (!enemy.montages.empty() && enemy.montages.front().time / 1000.0 <= renderTime)
            {
                MontageEvent event = std::move(enemy.montages.front());
                enemy.montages.pop_front();
                if (renderTime - event.time / 1000.0 > 1.0) continue;
                // Конец монтажа смерти у хоста: снятие монтажа подняло бы труп в стойку (тест 06.11, скелет из болота стоял после смерти)
                if (enemy.deathStarted && !event.play) continue;
                if (event.play && event.rate >= 0 && event.path.find("GoUnderground") != std::string::npos) enemy.surfaced = false;  // назад — это выход, не уход
                else if (event.play && event.path.find("Attack") != std::string::npos) MarkSurfaced(id, enemy);
                if (enemy.deathStarted && event.play)
                    Log("враги (гость): %s — монтаж хоста после смерти %s", enemy.actor->GetName().c_str(), event.path.c_str());
                // Копия уже играет этот монтаж почти с той же позиции (захват: гость сам запустил парную анимацию по EnemyGrab) —
                // перезапуск прерывал GA_PairedAnimation копии, а с ней и захват у гостя (прогон 08.11 08:23)
                if (event.play)
                {
                    UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
                    UAnimMontage* playing = anim ? anim->GetCurrentActiveMontage() : nullptr;
                    if (playing && event.path.size() > playing->GetName().size() &&
                        event.path.compare(event.path.size() - playing->GetName().size(), std::string::npos, playing->GetName()) == 0 &&
                        event.path[event.path.size() - playing->GetName().size() - 1] == '.')
                    {
                        float position = anim->Montage_GetPosition(playing);
                        if (fabs(position - event.position) < 0.5f)
                        {
                            if (clientMontageLogs++ < 60)
                                Log("монтаж копии %d %s: %s уже играет (%.2f, у хоста %.2f) — не перезапускаю", id, enemy.actor->Class->GetName().c_str(),
                                    playing->GetName().c_str(), position, event.position);
                            continue;
                        }
                    }
                }
                ApplyMontageEvent(enemy.actor, event);
                // Разведка: враги, появившиеся вдали от хоста, били без анимации (тест 05.11)
                if (event.play && clientMontageLogs++ < 60)
                {
                    UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
                    UAnimMontage* playing = anim ? anim->GetCurrentActiveMontage() : nullptr;
                    Log("монтаж копии %d %s: %s, активен %s, спрятан %d, анимация %s, кости вне экрана %d", id,
                        enemy.actor->Class->GetName().c_str(), event.path.substr(event.path.rfind('.') + 1).c_str(),
                        playing ? playing->GetName().c_str() : "нет", enemy.actor->bHidden, anim ? anim->Class->GetName().c_str() : "нет",
                        enemy.actor->Mesh ? static_cast<int>(enemy.actor->Mesh->VisibilityBasedAnimTickOption) : -1);
                }
            }
            // Монтаж смерти сам кончится плавным выходом в стойку: копия не знает, что дальше, поэтому держим его последнюю позу
            if (enemy.deathStarted && !enemy.corpseHeld)
            {
                constexpr float HoldBeforeEnd = 0.3f;  // с: раньше выхода из монтажа
                UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
                UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr;
                if (montage && montage->GetName().find("Death") != std::string::npos)
                {
                    enemy.deathMontage = montage;
                    enemy.deathPosition = anim->Montage_GetPosition(montage);
                    if (enemy.deathPosition >= montage->SequenceLength - HoldBeforeEnd)
                    {
                        anim->Montage_Pause(montage);
                        enemy.corpseHeld = true;
                        Log("враги (гость): поза трупа %s закреплена, монтаж %s", enemy.actor->GetName().c_str(), montage->GetName().c_str());
                    }
                }
                else if (anim && enemy.deathMontage)
                {
                    // Монтаж смерти сняли раньше конца (скелет из болота, TarredVestige): вернуть его в том же месте и остановить
                    Log("враги (гость): монтаж смерти %s снят на %.2f с из %.2f, сейчас %s — возвращаю позу", enemy.actor->GetName().c_str(), enemy.deathPosition,
                        enemy.deathMontage->SequenceLength, montage ? montage->GetName().c_str() : "нет");
                    anim->Montage_Play(enemy.deathMontage, 1.0f, EMontagePlayReturnType::MontageLength, enemy.deathPosition, true);
                    anim->Montage_Pause(enemy.deathMontage);
                    enemy.corpseHeld = true;
                }
            }
            // У хоста монтажа нет, а у копии свой: поза «до агрессии» (PreAggroIdle: скелет в болоте), которую копия
            // запускает сама при появлении. Конец монтажа хоста она могла пропустить — гость грузился (тест 04.11)
            if (enemy.noMontageSince >= 0 && now - enemy.noMontageSince >= StaleMontageDelay && !enemy.killed && !enemy.deathStarted &&
                enemy.montages.empty())
            {
                UAnimInstance* anim = enemy.actor->Mesh ? enemy.actor->Mesh->GetAnimInstance() : nullptr;
                if (UAnimMontage* montage = anim ? anim->GetCurrentActiveMontage() : nullptr)
                {
                    Log("враги (гость): %s — у хоста нет монтажа, снимаю свой %s", enemy.actor->GetName().c_str(), montage->GetName().c_str());
                    MontageEvent stop;
                    ApplyMontageEvent(enemy.actor, stop);
                }
            }
            // Сверка — когда копия показывает момент снимка: положение и монтажи этого кадра уже применены
            if (enemy.auditTime >= 0 && renderTime >= enemy.auditTime) ClientCheckAudit(id, enemy, own);
        }
    }

    void EnemySync::ClientMatch(APawn* own)
    {
        // Каждый раз (раз в MatchInterval): и найти пары ключам хоста, и остановить ИИ новым своим врагам без пары
        std::vector<ASpartaAICharacter*> local = AllAICharacters(own);
        int matched = 0, killed = 0, newlyFrozen = 0;
        std::erase_if(frozen, [](const auto& f) { return !IsAlive(f.first, f.second); });
        size_t hostile = 0;
        // Чей враг какого спавнера: скелеты стоят кучно, и по расстоянию копия садилась на чужой ключ, а её ключ оставался без копии (хост бил
        // невидимого врага, автотест 06.11: «занят ключом»). Только пока есть свободные ключи с именем: массив не освобождается
        std::map<const AActor*, std::string> spawnerOf;
        if (std::any_of(clientEnemies.begin(), clientEnemies.end(), [](const auto& pair) { return !pair.second.actor && !pair.second.info.spawner.empty(); }))
            for (ABP_Spawner_C* spawner : AllSpawners(own))
                if (spawner->SpawnedAICharacter) spawnerOf[reinterpret_cast<const AActor*>(spawner->SpawnedAICharacter)] = spawner->GetName();
        for (ASpartaAICharacter* actor : local)
        {
            if (!IsSyncedEnemy(actor)) continue;
            hostile++;
            bool used = std::any_of(clientEnemies.begin(), clientEnemies.end(),
                [&](const auto& pair) { return pair.second.actor == actor; });
            if (used) continue;
            // Свой мёртвый (труп ещё лежит) — не пара новому врагу хоста из той же точки
            if (actor->HealthComponent && DeathState(actor->HealthComponent) != 0) continue;
            // Спавнер ещё настраивает: подождать до следующего поиска
            if (!EnemySpawnReady(actor)) continue;
            std::string cls = ClassPath(actor->Class);
            FVector spawn = SpawnPoint(actor);
            // Убит у хоста (в том числе до нашего подключения) — убить и у себя
            bool dead = std::any_of(deadKeys.begin(), deadKeys.end(), [&](const EnemyInfoMsg& key) {
                std::array<double, 3> p{ key.spawn[0], key.spawn[1], key.spawn[2] };
                return key.cls == cls && DistSq(spawn, p) <= MatchDistance * MatchDistance;
            });
            if (dead)
            {
                size_t before = killedLocal.size();
                std::erase_if(frozen, [&](const auto& f) { return f.first == actor; });
                Kill(actor, false);
                if (killedLocal.size() != before) killed++;
                continue;
            }
            bool paired = false;
            auto ownSpawner = spawnerOf.find(actor);
            bool named = ownSpawner != spawnerOf.end();
            if (named)
                for (auto& [id, enemy] : clientEnemies)
                {
                    if (enemy.actor || enemy.info.cls != cls || enemy.info.spawner != ownSpawner->second) continue;
                    TakeControl(enemy, actor);
                    matched++;
                    paired = true;
                    break;
                }
            for (auto& [id, enemy] : clientEnemies)
            {
                if (paired) break;
                // Известен спавнер и у врага, и у ключа: разные — не пара, как бы близко они ни стояли
                if (enemy.actor || enemy.info.cls != cls || (named && !enemy.info.spawner.empty())) continue;
                std::array<double, 3> hostSpawn{ enemy.info.spawn[0], enemy.info.spawn[1], enemy.info.spawn[2] };
                if (DistSq(spawn, hostSpawn) > MatchDistance * MatchDistance) continue;
                TakeControl(enemy, actor);
                matched++;
                paired = true;
                break;
            }
            // Точка появления не совпала — ближайший свободный ключ того же класса: иначе копия спрятана как «без пары»,
            // а враг хоста бьёт невидимкой (тест 04.11). Перепутать двух одинаковых не страшно: ведёт всё равно хост
            if (!paired)
            {
                ClientEnemy* nearest = nullptr;
                double best = LooseMatchDistance * LooseMatchDistance;
                for (auto& [id, enemy] : clientEnemies)
                {
                    if (enemy.actor || enemy.info.cls != cls || (named && !enemy.info.spawner.empty())) continue;
                    std::array<double, 3> hostSpawn{ enemy.info.spawn[0], enemy.info.spawn[1], enemy.info.spawn[2] };
                    double d = DistSq(spawn, hostSpawn);
                    if (d < best)
                    {
                        best = d;
                        nearest = &enemy;
                    }
                }
                if (nearest)
                {
                    Log("враги (гость): %s — точка появления не совпала на %.1f м, беру ближайший ключ", actor->GetName().c_str(),
                        sqrt(best) / 100.0);
                    TakeControl(*nearest, actor);
                    matched++;
                    paired = true;
                }
            }
            auto isFrozen = [&](const auto& f) { return f.first == actor; };
            if (paired)
            {
                std::erase_if(frozen, isFrozen);  // ИИ уже остановлен — теперь его ведёт хост
            }
            else if (std::none_of(frozen.begin(), frozen.end(), isFrozen) && StopAI(actor))
            {
                frozen.emplace_back(actor, actor->Index);
                // У хоста такого врага нет (его спавнер срабатывает только от персонажа хоста): застывшая копия
                // выглядела рассинхроном — пусть её не будет и у гостя, пока хост не подойдёт
                actor->SetActorHiddenInGame(true);
                actor->SetActorEnableCollision(false);
                newlyFrozen++;
                Log("враги (гость): спрятан %s, точка появления (%.0f, %.0f, %.0f)", cls.c_str(), spawn.X, spawn.Y, spawn.Z);
            }
        }
        if (newlyFrozen) Log("враги (гость): без пары у хоста %d — ИИ остановлен до ключа хоста", newlyFrozen);
        // Разведка: почему спрятанные остаются без пары, когда хост уже рядом (ближайший ключ того же класса)
        if (!frozen.empty() && lastMatch - lastUnmatchedLog >= 15.0)
        {
            lastUnmatchedLog = lastMatch;
            int lines = 0;
            for (const auto& f : frozen)
            {
                if (lines++ >= 8) break;
                std::string cls = ClassPath(f.first->Class);
                FVector spawn = SpawnPoint(f.first);
                double best = -1;
                bool bestFree = false;
                for (const auto& [id, enemy] : clientEnemies)
                {
                    if (enemy.info.cls != cls) continue;
                    std::array<double, 3> p{ enemy.info.spawn[0], enemy.info.spawn[1], enemy.info.spawn[2] };
                    double d = sqrt(DistSq(spawn, p)) / 100.0;
                    if (best < 0 || d < best)
                    {
                        best = d;
                        bestFree = enemy.actor == nullptr;
                    }
                }
                Log("враги (гость): без пары %s — ближайший ключ %.1f м, %s", f.first->Class->GetName().c_str(), best,
                    best < 0 ? "ключей класса нет" : bestFree ? "свободен" : "занят");
            }
        }
        size_t controlled = std::count_if(clientEnemies.begin(), clientEnemies.end(),
            [](const auto& pair) { return pair.second.actor != nullptr; });
        unmatchedLocal = hostile > controlled ? hostile - controlled : 0;
        if (killed) Log("враги (гость): убито у себя %d — они мертвы у хоста", killed);
        if (matched)
        {
            Log("враги (гость): найдено %d, под управлением хоста %zu из %zu ключей; своих без пары %zu", matched,
                controlled, clientEnemies.size(), unmatchedLocal);
        }
    }

    // Спавнер активирует врага, только когда мир вокруг точки загружен (HandleWorldStreaming): у нас вдали от своего персонажа этого может не случиться,
    // и враг у хоста стоял с нулём здоровья, не дрался и не умирал (тест 06.11). Рядом игрок — включаем сами
    void EnemySync::ActivatePendingEnemies(double now, APawn* own)
    {
        constexpr double Wait = 3.0;  // с: дать игре сделать это самой
        if (now - lastPendingCheck < 2.0) return;
        lastPendingCheck = now;
        for (ABP_Spawner_C* spawner : AllSpawners(own))
        {
            int pending = spawner->PendingSpawnedEnemies.Num();
            if (pending == 0)
            {
                pendingSince.erase(spawner);
                continue;
            }
            auto [it, added] = pendingSince.try_emplace(spawner, now);
            if (it->second < 0 || now - it->second < Wait) continue;
            float before = -1;
            for (int i = 0; i < pending; i++)
                if (ASpartaCharacter* each = spawner->PendingSpawnedEnemies[i]; each && each->HealthComponent) before = Health(each->HealthComponent);
            SpawnerActivateEnemies(spawner);
            float after = -1;
            for (int i = 0; i < pending; i++)
            {
                ASpartaCharacter* each = spawner->PendingSpawnedEnemies[i];
                if (!each) continue;
                each->SetActorTickEnabled(true);
                if (each->HealthComponent) after = Health(each->HealthComponent);
            }
            it->second = -1;
            static int logs = 0;
            if (logs++ < 60) Log("враги: спавнер %s ждал загрузки мира, активирую врагов %d; здоровье %.0f → %.0f", spawner->GetName().c_str(), pending, before, after);
        }
    }

    // У хоста враг есть, у нас нет копии: тот же спавнер у нас либо уже создал его (точка появления разошлась с ключом), либо ещё не срабатывал
    // (хост прошёл рядом, а мы нет). Запускает сама игра: здоровье, ИИ и оружие настроит спавнер
    void EnemySync::ClientRequestSpawners(double now, APawn* own)
    {
        // Повтор — не раньше, чем спавнер успеет догрузить оружие (этап «Load Weapon»): частые запуски плодили лишних врагов (автотест 06.11: 87 запусков, 56 спрятано)
        constexpr double NearOwn = 15000.0, RetryDelay = 20.0, SpawnFinishTimeout = 6.0;  // см, с, с
        constexpr int MaxTries = 2;
        if (spawnersPaused) return;
        FVector ownPos = own->K2_GetActorLocation();
        std::vector<std::pair<uint16_t, ClientEnemy*>> wanted;
        for (auto& [id, enemy] : clientEnemies)
            if (!enemy.actor && !enemy.killed && enemy.death == 0 && !enemy.info.spawner.empty() &&
                enemy.info.cls.find("Summon") == std::string::npos &&  // вызванный: спавнер чужой (некроманта), запуск дал бы лишнего врага
                DistSq(ownPos, { enemy.info.spawn[0], enemy.info.spawn[1], enemy.info.spawn[2] }) <= NearOwn * NearOwn)
                wanted.emplace_back(id, &enemy);
        if (wanted.empty()) return;
        std::vector<ABP_Spawner_C*> spawners = AllSpawners(own);
        for (auto& [id, enemy] : wanted)
        {
            auto found = std::find_if(spawners.begin(), spawners.end(), [&, e = enemy](ABP_Spawner_C* s) { return s->GetName() == e->info.spawner; });
            if (found == spawners.end()) continue;  // участок мира ещё не загружен
            ABP_Spawner_C* spawner = *found;
            auto* spawned = reinterpret_cast<ASpartaAICharacter*>(spawner->SpawnedAICharacter);
            if (spawned && IsAlive(spawned, spawned->Index) && ClassPath(spawned->Class) == enemy->info.cls &&
                (!spawned->HealthComponent || DeathState(spawned->HealthComponent) == 0) &&
                std::none_of(clientEnemies.begin(), clientEnemies.end(), [&](const auto& pair) { return pair.second.actor == spawned; }))
            {
                // Спавнер ещё настраивает врага: у него нет контроллера и здоровья (0), сам он далеко от своей точки (автотест 06.11, 1400 м)
                if (enemy->spawnedSeenAt < 0) enemy->spawnedSeenAt = now;
                // FinishedSpawn после возрождения остаётся от прошлого раза (ключи после отдыха расходились на 1300 м), поэтому ещё и по самому врагу
                bool ready = spawner->FinishedSpawn && EnemySpawnReady(spawned);
                if (!ready)
                {
                    // Неготового не брать: 15.11 (игра втроём) пять ToxicStalker взяты через 6 с с «готов 0» — копии висели в 1 км с
                    // нулём здоровья, а свои враги рядом прятались как «занятые». Враг спавнера ждёт загрузки мира вокруг себя —
                    // один раз включаем ему движение, как спавнер после загрузки, и ждём дальше; не готов — копии нет, как раньше
                    // Разведка 15.11: после общей смерти враги спавнеров гостя не достраивались минутами (нет контроллера и здоровья) —
                    // на каком шаге стоит спавнер: до включения движения и через 30 с
                    auto state = [&](const char* when) {
                        static int logs = 0;
                        if (logs++ >= 60) return;
                        FVector p = spawned->K2_GetActorLocation();
                        double dx = p.X - enemy->info.spawn[0], dy = p.Y - enemy->info.spawn[1], dz = p.Z - enemy->info.spawn[2];
                        bool pending = false;
                        for (int32_t i = 0; i < spawner->PendingSpawnedEnemies.Num(); i++)
                            if (spawner->PendingSpawnedEnemies[i] == spawned) pending = true;
                        Log("враги (гость): враг %d %s — спавнер %s: шаг %d, закончил %d, ждёт загрузки мира %d (в списке ждущих %d, всего %d), "
                            "отложенный %d, пытался %d, провал %d, мёртв %d, уничтожен %d; враг: контроллер %d, здоровье %.0f, до точки появления %.0f м, "
                            "скрыт %d, тик %d", id, when, spawner->GetName().c_str(), spawner->SpawnerStepNum, spawner->FinishedSpawn,
                            spawner->WaitForStreaming, pending, spawner->PendingSpawnedEnemies.Num(), spawner->Allow_Defer,
                            spawner->DebugAttemptedEnemySpawn, spawner->DebugFailedToSpawnEnemy, spawner->IsSpawnedEnemyDead,
                            spawner->IsSpawnedEnemyDestroyed, spawned->Controller != nullptr,
                            spawned->HealthComponent ? Health(spawned->HealthComponent) : -1.0f, sqrt(dx * dx + dy * dy + dz * dz) / 100.0,
                            spawned->bHidden, spawned->PrimaryActorTick.bCanEverTick);
                    };
                    if (now - enemy->spawnedSeenAt >= SpawnFinishTimeout && !enemy->spawnActivated)
                    {
                        enemy->spawnActivated = true;
                        state("не готов за 6 с");
                        SpawnerActivateEnemies(spawner);
                        static int logs = 0;
                        if (logs++ < 40)
                            Log("враги (гость): враг %d — враг спавнера %s не готов за %.0f с, включаю ему движение и жду", id,
                                spawner->GetName().c_str(), SpawnFinishTimeout);
                    }
                    else if (now - enemy->spawnedSeenAt >= 30.0 && !enemy->spawnStuckLogged)
                    {
                        enemy->spawnStuckLogged = true;
                        state("не готов и через 30 с");
                    }
                    continue;
                }
                std::erase_if(frozen, [&](const auto& f) { return f.first == spawned; });
                TakeControl(*enemy, spawned);
                Log("враги (гость): враг %d — взят по спавнеру %s, готов %d, ждал %.1f с", id, spawner->GetName().c_str(), ready, now - enemy->spawnedSeenAt);
                continue;
            }
            // Спавнер ещё не готов (данные не загружены, свой враг уже есть): запуск всё равно ничего не даст
            bool canSpawn = SpawnerCanSpawn(spawner);
            if (enemy->spawnerTries >= MaxTries || !canSpawn)
            {
                if (enemy->missingSpawnerSince < 0) enemy->missingSpawnerSince = now;
                if (!enemy->spawnerReported && (canSpawn || now - enemy->missingSpawnerSince >= RetryDelay))
                {
                    enemy->spawnerReported = true;
                    Log("враги (гость): спавнер %s не дал врага %d: этап «%s», шаг %d, закончил %d, не удалось %d, убит %d", spawner->GetName().c_str(), id,
                        spawner->DebugSpawnStage.ToString().c_str(), spawner->SpawnerStepNum, spawner->FinishedSpawn, spawner->DebugFailedToSpawnEnemy, spawner->IsSpawnedEnemyDead);
                }
                continue;
            }
            if (now - enemy->spawnerTriggeredAt < RetryDelay) continue;
            enemy->spawnerTriggeredAt = now;
            enemy->spawnerTries++;
            Log("враги (гость): враг %d без копии — запускаю спавнер %s (попытка %d)", id, spawner->GetName().c_str(), enemy->spawnerTries);
            TriggerSpawner(spawner, false);
        }
    }

    // Хост показал, что враг наверху (поза покоя не подземная, атака). Монтаж ComeUp копия могла не проиграть: её ещё не было или событие устарело
    void EnemySync::MarkSurfaced(uint16_t id, ClientEnemy& enemy)
    {
        if (enemy.surfaced) return;
        enemy.surfaced = true;
        if (!enemy.actor || !IsAlive(enemy.actor, enemy.index)) return;
        int removed = RemoveUndergroundEffects(enemy.actor);
        static int logs = 0;
        if (removed > 0 && logs++ < 40) Log("враги (гость): копия %d %s вышла, снято эффектов подземного состояния %d", id, enemy.actor->Class->GetName().c_str(), removed);
    }

    void EnemySync::ClientPairMissing(uint16_t id, ClientEnemy& enemy, double now, APawn* own)
    {
        // Вызванному врагу (без спавнера) своего спавнера ждать незачем: копию — быстрее и с большего расстояния (гренадёры
        // некроманта стреляют издали, 25–35 м)
        // 18.11: у гренадёров некроманта хост записал спавнер (видимо, самого некроманта) — копия не создавалась ни разу. Вызванный —
        // и тот, у кого в имени класса «Summon» (BP_Horde_Brigand_Grenadier_Summon_C)
        bool summoned = enemy.info.spawner.empty() || enemy.info.cls.find("Summon") != std::string::npos;
        double radius = summoned ? 4000.0 : MissingCopyRadius, delay = summoned ? 1.5 : MissingCopyDelay;
        bool wanted = enemy.interp.Ready() && now - enemy.lastStateAt < 1.0 && !enemy.killed && enemy.death == 0;
        if (wanted)
        {
            const Snapshot& s = enemy.interp.Latest();
            wanted = DistSq(own->K2_GetActorLocation(), { s.pos[0], s.pos[1], s.pos[2] }) <= radius * radius;
        }
        if (!wanted)
        {
            enemy.missingSince = -1;
            return;
        }
        if (enemy.missingSince < 0) enemy.missingSince = now;
        if (now - enemy.missingSince < delay) return;
        enemy.missingSince = -1;
        const Snapshot& s = enemy.interp.Latest();
        auto best = frozen.end();
        double bestDist = 0;
        for (auto it = frozen.begin(); it != frozen.end(); ++it)
        {
            if (!IsAlive(it->first, it->second) || ClassPath(it->first->Class) != enemy.info.cls) continue;
            double d = DistSq(it->first->K2_GetActorLocation(), { s.pos[0], s.pos[1], s.pos[2] });
            if (best == frozen.end() || d < bestDist)
            {
                best = it;
                bestDist = d;
            }
        }
        if (best == frozen.end())
        {
            // Враг хоста без спавнера — вызванный другим врагом (гренадёры некроманта, 16–17.11): у меня его не будет никогда,
            // а он бьёт невидимкой. Создаём копию сами — того же класса, там же, где он у хоста; дальше её ведёт хост, как любую
            if (summoned && !enemy.copySpawned)
            {
                enemy.copySpawned = true;  // одна попытка на врага: не плодить копии, если создание не удалось
                UObject* loaded = LoadAsset(enemy.info.cls);
                if (loaded && loaded->IsA(UClass::StaticClass()))
                {
                    FTransform transform = UKismetMathLibrary::MakeTransform(FVector{ s.pos[0], s.pos[1], s.pos[2] }, FRotator{ 0.0, s.yaw, 0.0 },
                        FVector{ 1.0, 1.0, 1.0 });
                    AActor* spawned = UGameplayStatics::BeginDeferredActorSpawnFromClass(own, static_cast<UClass*>(loaded), transform,
                        ESpawnActorCollisionHandlingMethod::AdjustIfPossibleButAlwaysSpawn, nullptr, ESpawnActorScaleMethod::MultiplyWithRoot);
                    if (spawned) spawned = UGameplayStatics::FinishSpawningActor(spawned, transform, ESpawnActorScaleMethod::MultiplyWithRoot);
                    if (spawned && spawned->IsA(ASpartaAICharacter::StaticClass()))
                    {
                        TakeControl(enemy, static_cast<ASpartaAICharacter*>(spawned));
                        Log("враги (гость): враг %d %s без спавнера (вызванный) — создал копию %s", id, enemy.info.cls.c_str(), spawned->GetName().c_str());
                        return;
                    }
                }
                Log("враги (гость): враг %d %s без спавнера — копию создать не удалось", id, enemy.info.cls.c_str());
                return;
            }
            if (missingCopyLogs++ < 30) Log("враги (гость): враг %d %s рядом, копии нет, своего спрятанного такого нет", id, enemy.info.cls.c_str());
            return;
        }
        ASpartaAICharacter* actor = best->first;
        frozen.erase(best);
        TakeControl(enemy, actor);
        Log("враги (гость): враг %d рядом без копии — беру своего спрятанного %s, он был за %.1f м", id, actor->GetName().c_str(), sqrt(bestDist) / 100.0);
    }

    void EnemySync::TakeControl(ClientEnemy& enemy, ASpartaAICharacter* actor)
    {
        enemy.actor = actor;
        enemy.index = actor->Index;
        enemy.ownMaxHealth = -1;
        enemy.havePos = false;
        enemy.montages.clear();
        // Монтаж хоста, начатый до копии и ещё идущий (по снимкам), — догнать в тике
        enemy.catchUp = enemy.haveLastEvent && enemy.lastEvent.play && enemy.noMontageSince < 0;
        enemy.noMontageSince = -1;
        actor->SetActorHiddenInGame(false);  // мог быть спрятан как враг без пары
        actor->SetActorEnableCollision(true);
        // Анимацию копии ведёт хост, кости нужны и вне экрана (значение 3: только монтажи, и только пока враг на экране)
        if (actor->Mesh) actor->Mesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
        if (!enemy.idlePath.empty()) SetEnemyIdleAnimation(actor, enemy.idlePath);
        if (enemy.haveWeaponMask) ApplyWeaponMask(actor, enemy.weaponHiddenMask);
        // Копия появилась, когда враг у хоста уже вышел
        enemy.surfaced = false;
        if (!enemy.idlePath.empty() && enemy.idlePath.find("Underground") == std::string::npos) MarkSurfaced(enemy.info.id, enemy);
        bool stopped = StopAI(actor);
        SetMovementDriven(actor, true);
        if (!stopped) Log("враги (гость): у %s не удалось остановить ИИ", actor->GetName().c_str());
    }

    void EnemySync::Release(ClientEnemy& enemy)
    {
        if (enemy.actor && !enemy.killed && IsAlive(enemy.actor, enemy.index))
        {
            SetMovementDriven(enemy.actor, false);
            RestartAI(enemy.actor);
            // Максимум был от хоста (враги крепче вдвоём) — вернуть свой, доля здоровья та же
            USpartaHealthComponent* health = enemy.actor->HealthComponent;
            float max = health ? MaxHealthValue(health) : 0.0f;
            if (health && enemy.ownMaxHealth > 0.0f && max > 0.0f && fabsf(max - enemy.ownMaxHealth) > 0.5f)
                ScaleMaxHealth(health, enemy.ownMaxHealth / max);
        }
        enemy.ownMaxHealth = -1;
        enemy.actor = nullptr;
    }

    void EnemySync::HostWorldChanged()
    {
        if (!hostEnemies.empty() || !deadKeys.empty()) Send(GameMsg::EnemyReset, net::ByteWriter{}, true);
        hostEnemies.clear();
        deadKeys.clear();
        lastScan = -100;
    }

    void EnemySync::Rested()
    {
        // Отдых возрождает врагов в том же мире: список убитых до отдыха устарел. Иначе гость сразу убивал возрождённых
        // («убито у себя 9 — они мертвы у хоста»), а потом брал новые ключи хоста на эти трупы — врагов у гостя не было (08.11 20:30)
        if (!deadKeys.empty() || !killedLocal.empty())
            Log("враги: отдых — забываю убитых до него (%zu ключей, своих убитых %zu)", deadKeys.size(), killedLocal.size());
        deadKeys.clear();
        killedLocal.clear();
    }

    void EnemySync::ClientWorldChanged()
    {
        // Враги прошлого мира уничтожены вместе с ним: ИИ им не возвращаем, просто забываем указатели
        for (auto& [id, enemy] : clientEnemies)
        {
            enemy.actor = nullptr;
            enemy.killed = false;
            enemy.health = -1;
            enemy.auditTime = -1;
        }
        auditTracker.Clear();
        killedLocal.clear();
        frozen.clear();
        lastMatch = -100;
    }

    void EnemySync::Reset()
    {
        size_t released = 0;
        for (auto& [id, enemy] : clientEnemies)
        {
            if (enemy.actor) released++;
            Release(enemy);
        }
        for (const auto& [actor, index] : frozen)
        {
            if (!IsAlive(actor, index)) continue;
            actor->SetActorHiddenInGame(false);
            actor->SetActorEnableCollision(true);
            RestartAI(actor);
            released++;
        }
        frozen.clear();
        if (released) Log("враги (гость): ИИ возвращён %zu врагам", released);
        clientEnemies.clear();
        hostEnemies.clear();
        deadKeys.clear();
        killedLocal.clear();
        auditTracker.Clear();
        lastScan = lastMatch = -100;
    }

    bool EnemySync::HostKeptNearPhantom(const AActor* actor) const
    {
        for (const HostEnemy& enemy : hostEnemies)
            if (enemy.actor == actor) return enemy.noDespawn && !enemy.dead;
        return false;
    }

    uint16_t EnemySync::HostIdOf(const AActor* actor) const
    {
        for (auto& e : hostEnemies)
            if (actor && e.actor == actor && IsAlive(e.actor, e.index)) return e.info.id;
        return 0;
    }

    ASpartaAICharacter* EnemySync::HostActorOf(uint16_t id) const
    {
        for (auto& e : hostEnemies)
            if (e.info.id == id && IsAlive(e.actor, e.index)) return e.actor;
        return nullptr;
    }

    uint16_t EnemySync::ClientIdOf(const AActor* actor) const
    {
        for (auto& [id, e] : clientEnemies)
            if (actor && e.actor == actor && IsAlive(e.actor, e.index)) return id;
        return 0;
    }

    ASpartaAICharacter* EnemySync::ClientActorOf(uint16_t id) const
    {
        auto it = clientEnemies.find(id);
        return it != clientEnemies.end() && IsAlive(it->second.actor, it->second.index) ? it->second.actor : nullptr;
    }

    void EnemySync::PrintStatus() const
    {
        if (!hostEnemies.empty())
        {
            size_t inRange = std::count_if(hostEnemies.begin(), hostEnemies.end(), [](const HostEnemy& e) { return e.inRange; });
            Log("  враги (хост): известно %zu, рядом с игроками %zu", hostEnemies.size(), inRange);
        }
        if (!clientEnemies.empty())
        {
            size_t controlled = std::count_if(clientEnemies.begin(), clientEnemies.end(),
                [](const auto& pair) { return pair.second.actor != nullptr; });
            Log("  враги (гость): ключей от хоста %zu, под управлением хоста %zu, своих без пары %zu",
                clientEnemies.size(), controlled, unmatchedLocal);
        }
    }
}
