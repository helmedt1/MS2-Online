#pragma once
// Удары по персонажам. Урон наносит объект параметров удара USpartaHitPayload: ApplyPayloadInstigator_Implementation
// (слот 90 основной vtable, +0x2D0 — его зовёт execApplyPayloadInstigator RVA 0x5AEB6B0; ApplyPayload_Implementation
// слот 89 тоже приходит сюда). Вызывается из C++ напрямую, мимо ProcessEvent, поэтому — нативный хук; адрес берётся во
// время игры из vtable образца (CDO) USpartaHitPayload. ISpartaHittable::SpartaApplyHit_Implementation у персонажей
// пустая (слот 1 vtable интерфейса = `return;`) — не она.
// Каждый удар в своём мире проходит через фильтр (можно запретить) и наблюдателя (после — с рассчитанным уроном);
// удары из сети применяются в обход хука, с уроном типа Float (точная величина атакующего).
#include <functional>
#include "GameProtocol.h"

namespace SDK
{
    class UObject;
    class AActor;
    class ASpartaCharacter;
    class UAbilitySystemComponent;
}

namespace game
{
    struct LocalHit
    {
        SDK::AActor* target = nullptr;
        SDK::AActor* attacker = nullptr;  // аватар ASC атакующего
        SDK::AActor* causer = nullptr;    // оружие, снаряд
        SDK::UAbilitySystemComponent* asc = nullptr;  // ASC атакующего
    };

    // До применения: что делать с ударом в своём мире
    enum class HitVerdict
    {
        Block,       // не применять (решает хост)
        Allow,
        AllowNoKill  // применить, но не добить: здоровье не ниже 1 (копия врага у гостя умирает только по команде хоста)
    };
    using HitFilter = std::function<HitVerdict(const LocalHit& hit)>;
    // После применения: hit.damage и др. — рассчитанные игрой величины
    using HitObserver = std::function<void(const LocalHit& hit, const HitData& data, float healthBefore, float healthAfter)>;

    // Найти адрес (HitHook=2 — только записать в лог) или поставить хук (HitHook=1). Повторно — ничего не делает
    void InstallHitHooks();
    void SetHitHandlers(HitFilter filter, HitObserver observer);
    // Применить удар, пришедший по сети. attacker — его представитель в нашем мире (фантом, копия врага; может быть
    // nullptr — тогда источник урона сама цель).
    // exact (удар по врагу): нанести ровно hit.dealt — итог у атакующего с его бонусами оружия (у представителя они
    // другие). Иначе (удар по игроку) — рассчитанный урон hit.damage, защита — своя у цели.
    // owner — здесь хозяин цели (хост для врагов): добивание запускает смерть; у гостя смерть копии — от хоста
    bool ApplyRemoteHit(SDK::AActor* target, SDK::ASpartaCharacter* attacker, const HitData& hit, bool exact, bool owner);
    // Данные удара снаряда по его USpartaHitPayload: урон атаки от attacker, реакция, эффект. false — посчитать не вышло
    bool ProjectileHitData(SDK::UObject* payload, SDK::ASpartaCharacter* attacker, SDK::AActor* causer, HitData& out);

    // config.txt HitHook: 0 — выключен, 1 — хук, 2 — только найти адрес и записать в лог (проверка перед включением)
    extern int HitHookMode;
}
