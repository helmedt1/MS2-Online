#include "Hits.h"
#include <windows.h>
#include <psapi.h>
#include <cmath>
#include <map>
#include "MinHook.h"
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Sparta_classes.hpp"
#include "GameplayAbilities_classes.hpp"
#pragma warning(pop)
#include "../Log.h"
#include "Unreal.h"

#pragma comment(lib, "psapi.lib")

using namespace SDK;

namespace game
{
    int HitHookMode = 2;

    namespace
    {
        constexpr int SlotApplyPayloadInstigator = 0x2D0 / 8;

        using ApplyInstigatorFn = void(__fastcall*)(USpartaHitPayload* self, AActor* target, UAbilitySystemComponent* asc,
            const FHitResult* hit, AActor* causer, const void* effectContext);

        ApplyInstigatorFn ApplyInstigatorOrig = nullptr;
        bool Done = false;
        HitFilter Filter;
        HitObserver Observer;
        int Failures = 0;  // сбои в обработке: после нескольких — перестаём (не повторить лавину лога)
        constexpr int MaxFailures = 5;

        bool InImage(const void* p)
        {
            static uintptr_t base = 0, size = 0;
            if (!base)
            {
                MODULEINFO info{};
                GetModuleInformation(GetCurrentProcess(), GetModuleHandleW(nullptr), &info, sizeof(info));
                base = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
                size = info.SizeOfImage;
            }
            auto a = reinterpret_cast<uintptr_t>(p);
            return a >= base && a < base + size;
        }

        unsigned long long Rva(const void* p)
        {
            return reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        }

        std::string ClassPath(UClass* cls)
        {
            static std::map<UClass*, std::string> cache;  // PathName отдаёт строку движка — не чаще раза на класс
            if (!cls) return "";
            auto it = cache.find(cls);
            if (it != cache.end()) return it->second;
            return cache[cls] = PathName(cls);
        }

        float HealthOf(AActor* target)
        {
            if (!target || !target->IsA(ASpartaCharacter::StaticClass())) return -1.0f;
            auto* character = static_cast<ASpartaCharacter*>(target);
            return character->HealthComponent ? Health(character->HealthComponent) : -1.0f;
        }

        AActor* AttackerOf(UAbilitySystemComponent* asc)
        {
            if (!asc) return nullptr;
            return asc->AvatarActor ? asc->AvatarActor : asc->OwnerActor;
        }

        HitData Describe(USpartaHitPayload* p, AActor* attacker)
        {
            HitData d;
            d.payloadClass = ClassPath(p->Class);
            d.effect = ClassPath(p->DamageEffect.Get());
            std::string reaction = p->ChosenReactionTag.TagName.ToString();
            if (reaction.empty() || reaction == "None") reaction = p->ReactionTag.TagName.ToString();
            d.reaction = reaction == "None" ? "" : reaction;
            d.damage = p->CalculatedDamage;
            d.poise = p->CalculatedPoiseDamage;
            d.breakDamage = p->CalculatedBreakDamage;
            d.dealt = p->DamageDealt;
            ReadPayloadExtras(p, d);
            if (attacker)
            {
                FVector from = attacker->K2_GetActorLocation();
                d.from[0] = static_cast<float>(from.X);
                d.from[1] = static_cast<float>(from.Y);
                d.from[2] = static_cast<float>(from.Z);
            }
            return d;
        }

        // Запас здоровья на время удара, который нельзя добить (HitVerdict::AllowNoKill): с ним игра не запускает смерть.
        // Поднимать надо и максимум: иначе игра срезает здоровье до максимума, «урон» выходит огромным и цель остаётся
        // с 1 здоровья (так в 22:07 один выстрел гостя оставил Vestige 1 из 550 — у гостя и у хоста)
        // 18.11: запас был 1e5 — у Tarred Vestige часть урона идёт от максимума здоровья, и удар хоста на 0.5 по копии у гостя снимал
        // 808 (цифра на экране огромная). Теперь запас — до прежнего максимума, а если цель почти мертва — немного сверху
        constexpr float GuardHealth = 1.0e5f;  // предел запаса
        float GuardUsed = 0;                   // запас текущего удара (для GuardOff)

        USpartaHealthComponent* HealthComponentOf(AActor* target)
        {
            return target && target->IsA(ASpartaCharacter::StaticClass()) ? static_cast<ASpartaCharacter*>(target)->HealthComponent
                                                                          : nullptr;
        }

        // Возвращает прежний максимум (для GuardOff), < 0 — не получилось
        float GuardOn(AActor* target, float before)
        {
            USpartaHealthComponent* health = HealthComponentOf(target);
            if (!health) return -1.0f;
            float max = MaxHealthValue(health);
            // Здоровье поднимаем до прежнего максимума (максимум не трогаем); если до максимума мало — на 500 сверху (и максимум с ним)
            GuardUsed = (std::min)(GuardHealth, (std::max)(max - before, 500.0f));
            if (before + GuardUsed > max) SetMaxHealthValue(health, before + GuardUsed);
            SetHealth(health, before + GuardUsed);
            return max;
        }

        // Урон по запасу → здоровье «было минус урон», но не ниже 1; максимум — как был. Запас не всегда срабатывает: игра
        // срезает здоровье до прежнего максимума, и «урон» выходит огромным (35 → 479, враг с 480 здоровья оставался с 1 —
        // тест 04.11). reported ≥ 0 — сколько сообщил сам удар: заметно больше не бывает
        float GuardOff(AActor* target, float before, float savedMax, float afterGuarded, float reported)
        {
            USpartaHealthComponent* health = HealthComponentOf(target);
            float dealt = before + GuardUsed - afterGuarded;
            if (reported >= 0 && dealt > reported * 2.0f + 1.0f) dealt = reported;
            float after = before - dealt > 1.0f ? before - dealt : 1.0f;
            if (health)
            {
                SetMaxHealthValue(health, savedMax);
                SetHealth(health, after);
            }
            return after;
        }

        // Разведка 18.11 (шкала стойки до оглушения/добивания — у каждого своя? удары гостя у хоста её почти не снимают?):
        // стойка (Poise) и сопротивление пробою (BreakResistance) цели; −1 — нет
        void PoiseOf(AActor* target, float& poise, float& breakRes)
        {
            poise = breakRes = -1.0f;
            USpartaHealthComponent* health = HealthComponentOf(target);
            if (!health || !health->HealthSet) return;
            poise = health->HealthSet->Poise.CurrentValue;
            breakRes = health->HealthSet->BreakResistance.CurrentValue;
        }

        void SafePoise(AActor* target, float& poise, float& breakRes)
        {
            __try
            {
                PoiseOf(target, poise, breakRes);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                poise = breakRes = -1.0f;
            }
        }

        float PoiseBefore = -1, BreakBefore = -1;  // перед текущим ударом (игровой поток, удары не вложены)

        // Части обработки — отдельными функциями под SEH (в функции с __try нельзя объектов с деструкторами)
        HitVerdict RunFilter(const LocalHit& hit)
        {
            return Filter ? Filter(hit) : HitVerdict::Allow;
        }

        void RunObserver(const LocalHit& hit, USpartaHitPayload* payload, float before, float after)
        {
            HitData data = Describe(payload, hit.attacker);
            if (hit.asc) CalculatePayloadDamage(payload, hit.asc, hit.causer, data.rawDamage, data.rawPoise, data.rawBreak);
            // Дробь (NailShotgun): попадания в одну цель игра сливает в один удар (MergedPayloads), а DamageDealt —
            // за одну дробинку (7 при 70–84 по факту). Итог — по фактическому изменению здоровья, если оно больше
            if (before >= 0 && after >= 0 && before - after > data.dealt) data.dealt = before - after;
            float poiseAfter, breakAfter;
            PoiseOf(hit.target, poiseAfter, breakAfter);
            Log("удар: %s ← %s (%s) | урон %.1f (атака %.1f, нанесено %.1f, слито %d), реакция %s | здоровье %.1f → %.1f | стойка %.0f → %.0f (атака %.1f), пробой %.0f → %.0f (атака %.1f)",
                hit.target ? hit.target->GetName().c_str() : "?", hit.attacker ? hit.attacker->GetName().c_str() : "?",
                hit.causer ? hit.causer->Class->GetName().c_str() : "?", data.damage, data.rawDamage, data.dealt,
                payload->MergedPayloads,
                data.reaction.empty() ? "нет" : data.reaction.c_str(), before, after, PoiseBefore, poiseAfter, data.rawPoise,
                BreakBefore, breakAfter, data.rawBreak);
            if (Observer) Observer(hit, data, before, after);
        }

        HitVerdict SafeFilter(const LocalHit& hit)
        {
            if (Failures >= MaxFailures) return HitVerdict::Allow;
            __try
            {
                return RunFilter(hit);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (++Failures <= MaxFailures) Log("ИСКЛЮЧЕНИЕ 0x%08X в фильтре удара", GetExceptionCode());
                return HitVerdict::Allow;
            }
        }

        float SafeGuardOn(AActor* target, float before)
        {
            __try
            {
                return GuardOn(target, before);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1.0f;
            }
        }

        float SafeGuardOff(AActor* target, float before, float savedMax, float afterGuarded, float reported)
        {
            __try
            {
                return GuardOff(target, before, savedMax, afterGuarded, reported);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return afterGuarded;
            }
        }

        float SafeHealth(AActor* target)
        {
            if (Failures >= MaxFailures) return -1.0f;
            __try
            {
                return HealthOf(target);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                Failures++;
                return -2.0f;
            }
        }

        AActor* SafeAttacker(UAbilitySystemComponent* asc)
        {
            __try
            {
                return AttackerOf(asc);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        void SafeObserver(const LocalHit& hit, USpartaHitPayload* payload, float before, float after)
        {
            if (Failures >= MaxFailures) return;
            __try
            {
                RunObserver(hit, payload, before, after);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                if (++Failures <= MaxFailures) Log("ИСКЛЮЧЕНИЕ 0x%08X в обработке удара", GetExceptionCode());
                if (Failures == MaxFailures) Log("удары: слишком много сбоев — обработка ударов выключена");
            }
        }

        void __fastcall ApplyInstigatorHook(USpartaHitPayload* self, AActor* target, UAbilitySystemComponent* asc,
            const FHitResult* hit, AActor* causer, const void* effectContext)
        {
            LocalHit local;
            local.target = target;
            local.attacker = SafeAttacker(asc);
            local.causer = causer;
            local.asc = asc;
            HitVerdict verdict = SafeFilter(local);
            if (verdict == HitVerdict::Block) return;  // удар запрещён (например, копия врага у гостя бьёт гостя — решает хост)
            float before = SafeHealth(target);
            SafePoise(target, PoiseBefore, BreakBefore);
            // Не добить: на время удара — большой запас здоровья (и максимума), после — здоровье минус урон, не ниже 1
            float savedMax = verdict == HitVerdict::AllowNoKill && before > 0 ? SafeGuardOn(target, before) : -1.0f;
            ApplyInstigatorOrig(self, target, asc, hit, causer, effectContext);
            float after = SafeHealth(target);
            if (savedMax >= 0)
                after = SafeGuardOff(target, before, savedMax, after, self->DamageDealt * (self->MergedPayloads > 1 ? self->MergedPayloads : 1));
            SafeObserver(local, self, before, after);
        }
    }

    void SetHitHandlers(HitFilter filter, HitObserver observer)
    {
        Filter = std::move(filter);
        Observer = std::move(observer);
    }

    namespace
    {
        // Слот vtable — из кода самой игры, а не зашитым числом: патч, добавивший виртуальную функцию, сдвинул бы слот, и хук
        // встал бы на чужую функцию. exec-обёртка ApplyPayloadInstigator (UFunction::ExecFunction) берёт функцию так:
        //   mov rax,[this] ; mov rdi,[rax+0x2D0] ; … ; call rdi      (48 8B B8 D0 02 00 00, CL98314)
        // Ищем в ней единственную загрузку «mov reg,[rax+смещение]» со смещением, похожим на слот. Возвращает слот или -1
        int SlotFromExec(const uint8_t* code, std::string& note)
        {
            constexpr int MaxScan = 0x600;
            if (!InImage(code) || !InImage(code + MaxScan))
            {
                note = "обёртка не в образе игры";
                return -1;
            }
            int found = -1, count = 0;
            for (int i = 0; i + 7 <= MaxScan; i++)
            {
                if (i >= 0x40 && code[i] == 0xCC && code[i + 1] == 0xCC && code[i + 2] == 0xCC && code[i + 3] == 0xCC) break;  // конец функции
                // REX.W (48) или REX.WR (4C), 8B, ModRM: mod=10, rm=000 (база rax), любой регистр-приёмник
                if ((code[i] != 0x48 && code[i] != 0x4C) || code[i + 1] != 0x8B || (code[i + 2] & 0xC7) != 0x80) continue;
                int32_t disp;
                memcpy(&disp, code + i + 3, sizeof(disp));
                if (disp < 0x200 || disp >= 0x1000 || disp % 8 != 0) continue;
                if (found != disp / 8) count++;
                found = disp / 8;
            }
            if (count == 1) return found;
            note = count == 0 ? "в обёртке нет загрузки слота" : "в обёртке несколько похожих загрузок";
            return -1;
        }
    }

    void InstallHitHooks()
    {
        if (Done || HitHookMode == 0) return;
        UObject* cdo = USpartaHitPayload::GetDefaultObj();
        if (!cdo) return;  // класс ещё не найден — попробуем позже
        Done = true;
        void** vtable = *reinterpret_cast<void***>(cdo);
        int slot = SlotApplyPayloadInstigator;
        {
            UFunction* function = cdo->Class->GetFunction("SpartaHitPayload", "ApplyPayloadInstigator");
            std::string note = "нет UFunction ApplyPayloadInstigator";
            int scanned = function ? SlotFromExec(reinterpret_cast<const uint8_t*>(function->ExecFunction), note) : -1;
            if (scanned < 0)
                Log("удары: слот из кода игры не определён (%s) — беру прежний %d (+0x%X); после патча игры проверить", note.c_str(), slot, slot * 8);
            else if (scanned != slot)
            {
                Log("удары: слот ApplyPayloadInstigator в этой сборке игры — %d (+0x%X), был %d (+0x%X)", scanned, scanned * 8, slot, slot * 8);
                slot = scanned;
            }
        }
        void* target = InImage(vtable) ? vtable[slot] : nullptr;
        if (!InImage(target))
        {
            Log("удары: у USpartaHitPayload не похоже на vtable (RVA 0x%llX) — хук не ставлю", Rva(vtable));
            return;
        }
        Log("удары: ApplyPayloadInstigator RVA 0x%llX (vtable RVA 0x%llX)%s", Rva(target), Rva(vtable),
            HitHookMode == 2 ? " — без хука, только адрес" : "");
        if (HitHookMode != 1) return;
        bool ok = MH_CreateHook(target, reinterpret_cast<void*>(&ApplyInstigatorHook),
                      reinterpret_cast<void**>(&ApplyInstigatorOrig)) == MH_OK && MH_EnableHook(target) == MH_OK;
        Log(ok ? "удары: хук поставлен" : "удары: не удалось поставить хук");
    }

    namespace
    {
        // Во сколько раз игра меняет урон Float для цели (бонусы атакующего-представителя, защита цели): подбираем
        // величину так, чтобы итог совпал с итогом у атакующего. Запоминается по последнему удару по цели
        // По виду врага (имя класса), а не по экземпляру: первый удар по каждому новому врагу шёл без подбора, и игра показывала
        // цифру в 10–14 раз больше настоящей (18.11, некромант у гостя: удар хоста на 47 снимал 669)
        std::map<std::string, float> Ratios;
    }

    bool ProjectileHitData(UObject* payload, ASpartaCharacter* attacker, AActor* causer, HitData& out)
    {
        if (!payload || !attacker || !attacker->AbilitySystemComponent || !payload->IsA(USpartaHitPayload::StaticClass())) return false;
        auto* p = static_cast<USpartaHitPayload*>(payload);
        out = Describe(p, attacker);
        CalculatePayloadDamage(p, attacker->AbilitySystemComponent, causer, out.rawDamage, out.rawPoise, out.rawBreak);
        if (out.rawDamage < 0) return false;
        out.damage = out.rawDamage;
        if (out.rawPoise >= 0) out.poise = out.rawPoise;
        if (out.rawBreak >= 0) out.breakDamage = out.rawBreak;
        Log("эффекты (хост): удар снаряда %s — урон %.1f, реакция %s", causer ? causer->Class->GetName().c_str() : "?", out.damage,
            out.reaction.empty() ? "нет" : out.reaction.c_str());
        return true;
    }

    bool ApplyRemoteHit(AActor* target, ASpartaCharacter* attacker, const HitData& data, bool exact, bool owner)
    {
        if (!ApplyInstigatorOrig || !target || !target->IsA(ASpartaCharacter::StaticClass())) return false;
        auto* victim = static_cast<ASpartaCharacter*>(target);
        // Класс удара и эффект урона: нет в данных (удар без образца — добивание PvP, 20.11) — стандартные игры. Без эффекта урона
        // игра не создаёт спецификацию эффекта и сама падает на нулевом указателе (0x5B626C8) — такой удар не применяем
        static constexpr const char* DefaultPayload = "/Game/Sparta/Core/Ability/BP_SpartaHitPayload.BP_SpartaHitPayload_C";
        static constexpr const char* DefaultEffect = "/Game/Sparta/Core/Effects/GE_MeleeDamageBase.GE_MeleeDamageBase_C";
        UClass* cls = USpartaHitPayload::StaticClass();
        if (UObject* loaded = LoadAsset(data.payloadClass.empty() ? DefaultPayload : data.payloadClass); loaded && loaded->IsA(UClass::StaticClass()))
            cls = static_cast<UClass*>(loaded);
        auto* payload = static_cast<USpartaHitPayload*>(UGameplayStatics::SpawnObject(cls, target));
        if (!payload) return false;

        // Урон — величина атакующего (Float), реакция — по механике игры у цели
        float ratio = 1.0f;
        std::string ratioKey = target->Class ? target->Class->GetName() : std::string();
        if (auto it = Ratios.find(ratioKey); it != Ratios.end()) ratio = it->second;
        float value = exact && data.dealt > 0 ? data.dealt / ratio : data.damage;
        payload->HealthDamage.Type = EHealthDamageType::Float;
        payload->HealthDamage.FloatValue = value;
        payload->HealthDamage.Multiplier = 1.0f;
        payload->PoiseDamageOption.Type = EHealthDamageType::Float;
        payload->PoiseDamageOption.FloatValue = data.poise;
        payload->PoiseDamageOption.Multiplier = 1.0f;
        payload->BreakDamageOption.Type = EHealthDamageType::Float;
        payload->BreakDamageOption.FloatValue = data.breakDamage;
        payload->BreakDamageOption.Multiplier = 1.0f;
        if (UObject* effect = LoadAsset(data.effect.empty() ? DefaultEffect : data.effect); effect && effect->IsA(UClass::StaticClass()))
            payload->DamageEffect = static_cast<UClass*>(effect);
        if (!payload->DamageEffect)
        {
            Log("удар из сети: нет эффекта урона (%s) — не применяю", data.effect.empty() ? "пусто" : data.effect.c_str());
            return false;
        }
        if (!data.reaction.empty()) SetGameplayTag(payload->ReactionTag, data.reaction);
        // Свойства экземпляра удара (v31). Дополнительные эффекты — только настоящей цели: копия врага у гостя под управлением
        // хоста, её состояния приходят от него
        ApplyPayloadExtras(payload, data, owner);
        {
            static int logs = 0;
            if (logs < 40 && (!data.extras.empty() || !data.tags.empty() || data.strike != 0))
            {
                logs++;
                std::string extras, tags;
                for (const HitData::Extra& extra : data.extras) extras += " " + extra.effect.substr(extra.effect.rfind('.') + 1);
                for (const std::string& tag : data.tags) tags += " " + tag;
                Log("удар из сети, свойства: направление %d, эффекты%s%s, теги%s, наборы %d", data.strike, extras.empty() ? " нет" : extras.c_str(),
                    owner ? "" : " (копии не ставлю)", tags.empty() ? " нет" : tags.c_str(), data.stacks);
            }
        }

        UAbilitySystemComponent* asc = attacker && attacker->AbilitySystemComponent
            ? static_cast<UAbilitySystemComponent*>(attacker->AbilitySystemComponent)
            : static_cast<UAbilitySystemComponent*>(victim->AbilitySystemComponent);
        if (!asc) return false;

        // Причина урона — оружие в руках атакующего (как в обычном ударе: по нему игра выбирает эффекты попадания)
        AActor* causer = attacker;
        if (attacker && attacker->WeaponsComponent)
            if (ASpartaWeapon* weapon = WeaponInHand(attacker->WeaponsComponent)) causer = weapon;

        // Удар «прилетел» со стороны атакующего
        FVector to = target->K2_GetActorLocation();
        FVector from{ data.from[0], data.from[1], data.from[2] };
        double dx = from.X - to.X, dy = from.Y - to.Y, dz = from.Z - to.Z;
        double len = sqrt(dx * dx + dy * dy + dz * dz);
        FVector normal = len > 1.0 ? FVector{ dx / len, dy / len, dz / len } : FVector{ 1.0, 0.0, 0.0 };
        FHitResult hit{};
        hit.Location.X = hit.ImpactPoint.X = to.X + normal.X * 40.0;
        hit.Location.Y = hit.ImpactPoint.Y = to.Y + normal.Y * 40.0;
        hit.Location.Z = hit.ImpactPoint.Z = to.Z + normal.Z * 40.0;
        hit.Normal.X = hit.ImpactNormal.X = normal.X;
        hit.Normal.Y = hit.ImpactNormal.Y = normal.Y;
        hit.Normal.Z = hit.ImpactNormal.Z = normal.Z;
        hit.TraceStart.X = from.X;
        hit.TraceStart.Y = from.Y;
        hit.TraceStart.Z = from.Z;
        hit.TraceEnd.X = to.X;
        hit.TraceEnd.Y = to.Y;
        hit.TraceEnd.Z = to.Z;

        hit.bBlockingHit = true;
        alignas(16) unsigned char context[0x18] = {};
        PayloadEffectContext(payload, asc, causer, hit, context);

        float before = HealthOf(target);
        float poiseBefore, breakBefore, poiseAfter, breakAfter;
        PoiseOf(target, poiseBefore, breakBefore);
        // У гостя (не хозяин цели) копия врага не умирает от удара — смерть присылает хост, с его анимацией
        float savedMax = !owner && before > 0 ? GuardOn(target, before) : -1.0f;
        // Удар врага по своему персонажу: блок и парирование (GA_ActiveBlock) ждут этих событий, а в прямом вызове их нет —
        // гость нажимал блок за 26 мс до удара и получал полный урон (тест 05.11)
        bool enemyHitsMe = owner && !exact;
        if (enemyHitsMe) SendHitEvent(target, "Event.Hit.Received", attacker, payload);
        ApplyInstigatorOrig(payload, target, asc, &hit, causer, context);  // в обход хука — без повторной рассылки
        if (enemyHitsMe) SendHitEvent(target, "Event.Hit.Complete", attacker, payload);
        float after = HealthOf(target);
        if (savedMax >= 0) after = GuardOff(target, before, savedMax, after, -1.0f);
        float actual = before - after;
        // Доля, которую игра пропускает у этой цели (броня, сопротивления), — в пределах. Без них множитель разгонялся: снаряд лютни
        // у гостя бил некроманта на 100 (уязвимость ×10), у хоста удар от фантома снимал 7, и подбор рос ×14 за удар — до 1.2e10
        // за 0.4 с (тест 13.11). Такой удар убил бы следующую цель сразу. Остаток добирает выравнивание здоровья ниже
        // Снизу — 1: урон удара не завышаем. У мини-боссов игра режет урон от призыва-фантома в ~10–30 раз, подбор доходил до ×4,
        // и хост видел цифры урона 210–420 при настоящих 35–105 (тестер 16.11); остаток всё равно ставит выравнивание здоровья
        // Сверху — 64: урон удара только уменьшается (ниже 1 не бывает), разгона в убийство нет
        constexpr float MinRatio = 1.0f, MaxRatio = 64.0f;
        if (exact && value > 0 && actual > 0.01f && after > 0) Ratios[ratioKey] = (std::clamp)(actual / value, MinRatio, MaxRatio);
        std::string chosen = payload->ChosenReactionTag.TagName.ToString();
        if (chosen == "None") chosen.clear();
        PoiseOf(target, poiseAfter, breakAfter);
        Log("удар из сети: %s ← %s | урон %.1f (нужно нанести %.1f, подобрано %.1f) | здоровье %.1f → %.1f | реакция: "
            "прислана %s, выбрана игрой %s | стойка %.0f → %.0f (прислано %.1f), пробой %.0f → %.0f (прислано %.1f)",
            target->GetName().c_str(), attacker ? attacker->GetName().c_str() : "?", data.damage,
            exact ? data.dealt : value, value, before, after, data.reaction.empty() ? "нет" : data.reaction.c_str(),
            chosen.empty() ? "нет" : chosen.c_str(), poiseBefore, poiseAfter, data.poise, breakBefore, breakAfter, data.breakDamage);

        // Удар по игроку без реакции (у атакующего она была): реакции в игре — способности, запускаемые событием
        // Event.Reaction.Hit.* (как смерть — Event.Death). Без эффектов от атак врагов гость «не чувствовал» удары
        // 18.11: и по настоящему врагу у хоста от удара гостя — игра не выбирает реакцию на удар призыва-фантома (135 из 149 ударов
        // гостя: прислана Hit.Medium, выбрана «нет»), враг не ошеломлялся и бил гостя в ответ. У гостя тот же удар реакцию давал
        if (owner && chosen.empty() && !data.reaction.empty() && after > 0)
        {
            SendGameplayEvent(target, data.reaction);
            Log("      реакция отправлена событием: %s", data.reaction.c_str());
        }

        // Итог всё же разошёлся (первый удар по цели, смерть от удара) — здоровье ровно как у атакующего
        if (exact && data.dealt > 0 && before >= 0 && victim->HealthComponent && DeathState(victim->HealthComponent) == 0)
        {
            float floor = owner ? 0.0f : 1.0f;  // у гостя не добиваем — см. выше
            // Сценарный босс сам обрабатывает смертельный удар. Коррекция чисел в обход
            // компонента босса могла вызвать обычную смерть без OnBossDeath.
            if (owner && ratioKey == "BP_TarGolem_C" && (after <= 1.0f || before - data.dealt <= 1.0f))
                return true;
            float desired = before - data.dealt > floor ? before - data.dealt : floor;
            if (fabsf(after - desired) > 0.5f)
            {
                SetHealth(victim->HealthComponent, desired);
                if (desired <= 0 && owner) SendDeathEvent(victim);  // добивание: смерть, как от удара
                Log("      здоровье выровнено: %.1f", desired);
            }
        }
        return true;
    }
}
