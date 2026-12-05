#pragma once
// Мелкие помощники для объектов UE. Только игровой поток.
#include <cstdint>
#include <string>
#include <vector>
#include "GameProtocol.h"
#include "Interp.h"

namespace SDK
{
    class UObject;
    class AActor;
    class APlayerController;
    class UWorldPartitionStreamingSourceComponent;
    class APawn;
    class ACharacter;
    class ASpartaAICharacter;
    class UClass;
    class UWeaponsComponent;
    class ASpartaWeapon;
    class USpartaHealthComponent;
    struct FGameplayTag;
    struct FHitResult;
}

namespace game
{
    // Путь объекта: "/Game/.../SK_Eredrim.SK_Eredrim" (GetFullName из SDK даёт имя без пути пакета).
    // Строку отдаёт движок, а FString из SDK её не освобождает — звать редко (при смене объекта), не каждый кадр
    std::string PathName(const SDK::UObject* object);
    // Найти загруженный или загрузить с диска (блокирующе). Кэш по пути; nullptr — нет такого ассета
    SDK::UObject* LoadAsset(const std::string& path);
    // Объект ещё жив: по его индексу в GObjects лежит он же
    bool IsAlive(const SDK::UObject* object, int32_t index);
    // Класс блупринта по имени. Указатель помнится, но проверяется: игра может выгрузить класс и загрузить заново (сброс мира);
    // пока класса нет — nullptr (повторный поиск не чаще двух раз в секунду)
    SDK::UClass* BlueprintClass(const char* name);
    // Кат-сцены (BP_CinematicPlayer): акторы загруженной части мира; идёт ли сцена; уже просмотрена (и повторять не надо);
    // запуск — как от события игры (StartCinematicViaEvent: один раз, дальше PrepareCutscene)
    std::vector<SDK::AActor*> CinematicPlayers(SDK::APawn* context);
    bool CinematicPlaying(SDK::AActor* player);
    bool CinematicWatched(SDK::AActor* player);
    bool StartCinematic(SDK::AActor* player);
    // Костры (BP_LandingAreaBase): загруженные; состояние по сохранению — 1 зажжён (IsUnlocked), 2 очищен (IsCleansed);
    // зажечь (Unlock с уведомлением на экране, как при восстановлении) и очистить (Cleanse: награда, сохранение, восстановление сил)
    std::vector<SDK::AActor*> LandingAreas(SDK::APawn* context);
    uint8_t LandingAreaState(SDK::AActor* area);
    bool UnlockLandingArea(SDK::AActor* area);
    // Возрождаться у этого костра (его SetPlayerStart, как при отдыхе) и его точка возрождения (поле UniqueID; пусто — нет)
    bool SetLandingAreaRespawn(SDK::AActor* area);
    std::string LandingAreaUniqueId(SDK::AActor* area);
    bool CleanseLandingArea(SDK::AActor* area);
    // Разрушаемые предметы (BP_VFX_Breakable: тележки, бочки, столы): класс (nullptr — не загружен), разбит ли, загруженные,
    // разбить, как от удара (CustomBreak: точка удара, кто бил). Параметр функции по имени — указатель в её буфере параметров
    SDK::UClass* BreakableClass();
    bool BreakableBroken(SDK::AActor* breakable);
    std::vector<SDK::AActor*> Breakables(SDK::APawn* context);
    bool BreakBreakable(SDK::AActor* breakable, SDK::AActor* instigator, const float location[3]);
    void* FunctionParam(SDK::UObject* function, void* params, const char* name);
    // Звук шагов, бега и рывков — динамическое фоли (USpartaCharacterFoleyComponent: шаг по костям ног и скорости, звуки — из его
    // аудиоданных персонажа). У фантома (призыв-NPC) оно может быть без данных игрока или выключено: подтянуть к своему.
    // changed — что-то поправлено; возвращает состояние обоих для лога
    std::string SyncPhantomFoley(SDK::ACharacter* own, SDK::ACharacter* phantom, bool& changed);
    // То же до FinishSpawning фантома: только данные и режим (компонент ещё не зарегистрирован). false — нечего подставить
    bool PresetPhantomFoley(SDK::ACharacter* own, SDK::ACharacter* phantom);
    // Разведка 16.11 (белый материал и сломанная ходьба после кат-сцены TarGolem): видимость, замедление, движение, анимация,
    // материалы меша персонажа — одной строкой для лога. Строки имён от движка — звать редко
    std::string CharacterProbeText(SDK::ACharacter* character);

    // Персонаж под нашим управлением (фантом, враг у гостя): поставить по снимку и выставить скорость/ускорение
    // компонента движения — по ним анимация решает, идёт ли персонаж (тик компонента должен быть выключен, иначе он
    // обнулит ускорение). lastPos/havePos — где стоял в прошлый раз: большой скачок — телепорт
    void DriveCharacter(SDK::ACharacter* actor, const Snapshot& s, double lastPos[3], bool& havePos);
    // Выключить персонажу тик компонента движения (положение ставим сами) или вернуть
    void SetMovementDriven(SDK::ACharacter* actor, bool driven);
    // Проиграть / остановить монтаж анимации (действия: атаки, уклоны, предметы)
    void ApplyMontageEvent(SDK::ACharacter* actor, const MontageEvent& event);

    // Автотест: виджет главного меню (WBP_MainMenu_C; перебор всех объектов — не чаще раза в секунду), его «Продолжить»,
    // и нажатие действия ввода через EnhancedInput, как от игрока
    SDK::UObject* FindMainMenu();
    SDK::UObject* FindLiveObject(const char* className);  // живой объект класса; перебор всех объектов — звать разово
    // Главное меню: открыть выбор сохранения, как кнопка «Загрузить игру»; false — меню нет
    bool OpenLoadGameMenu();
    void ContinueFromMainMenu(SDK::UObject* menu);
    // Одежда и маски актора (BPC_AttachableItems): что надето; надеть (cls = nullptr — снять); показать или спрятать.
    // У игрока и у фантома (BP_Shell_Summon) один и тот же компонент, предмет сам прикрепляется к мешу владельца
    struct AttachableSlot
    {
        bool mask = false;
        uint8_t category = 0;
        SDK::UClass* cls = nullptr;
        bool visible = true;
    };
    std::vector<AttachableSlot> ReadAttachables(SDK::AActor* owner);
    void SetAttachable(SDK::AActor* owner, bool mask, uint8_t category, SDK::UClass* cls);
    void SetAttachableVisible(SDK::AActor* owner, bool mask, uint8_t category, bool visible);
    // Какие состояния камеры включает монтаж (notify SetCameraState); длительность монтажа, с
    std::vector<SDK::UClass*> MontageCameraStates(SDK::UObject* montage);
    // Метки камеры монтажа — только для персонажа игрока (фантом их больше не применит к нашей камере); сколько меток изменено
    int MarkCameraNotifiesPlayerOnly(SDK::UObject* montage);
    float MontageLength(SDK::UObject* montage);
    // Стек своей камеры, имена через запятую (для лога)
    // Убрать со своей камеры состояния, включённые монтажом фантома (Index — проверка, что класс жив). keepOwn — кроме тех,
    // что включает свой текущий монтаж. Возвращает имена убранных
    std::vector<std::string> RemoveRemoteCameraStates(SDK::APawn* own, const std::vector<std::pair<SDK::UClass*, int32_t>>& states, bool keepOwn);
    // Автотест: надеть настоящую одежду и маску из GetClothingObjects / GetMaskObjects (первые из списка), в лог — весь список
    void ApplyTestClothing(SDK::APawn* pawn);
    void LoadSlotFromMainMenu(SDK::UObject* menu, int slot);  // WBP_MainMenu.LoadGame
    // Автотест: надеть своему персонажу скин, как ResetCharacterMaterials (первый из SkinMaterialsMap); скинов нет — поменять
    // местами материалы слотов 0 и 1, чтобы проверить передачу
    void ApplyTestSkin(SDK::APawn* pawn);
    // Автотест: задать цели число билетов этого типа в UTicketSubsystem; false — цели или билета нет
    bool SetAvailableTickets(SDK::UObject* context, SDK::AActor* target, const std::string& tag, int count);
    bool InjectPress(SDK::APawn* pawn, const std::string& actionPath);
    // Значение ключа blackboard ИИ-контроллера врага (актор)
    SDK::UObject* BlackboardActor(SDK::APawn* enemy, const char* key);
    // AAIController::GetMoveStatus: 0 Idle, 1 Waiting, 2 Paused, 3 Moving; 255 — контроллера нет
    uint8_t EnemyMoveStatus(SDK::APawn* enemy);
    // Имя активной задачи дерева поведения врага (FBehaviorTreeInstance.ActiveNode верхнего экземпляра)
    std::string ActiveBTTask(SDK::APawn* enemy);

    // Функции игры (Sparta). Sparta_functions.cpp из SDK не собирается (ошибки генератора), поэтому нужные
    // вызовы — свои, через ProcessEvent
    std::vector<SDK::ASpartaWeapon*> AllWeapons(SDK::UWeaponsComponent* weapons);  // всё экипированное оружие
    SDK::ASpartaWeapon* WeaponInHand(SDK::UWeaponsComponent* weapons);
    void RemoveAllWeapons(SDK::UWeaponsComponent* weapons);
    SDK::ASpartaWeapon* SpawnAndEquipWeapon(SDK::UWeaponsComponent* weapons, SDK::UClass* weaponClass);
    bool WeaponIsInHand(SDK::ASpartaWeapon* weapon);
    bool WeaponIsHidden(SDK::ASpartaWeapon* weapon);
    void WeaponPutInHand(SDK::ASpartaWeapon* weapon, const std::string& socket);
    void WeaponStow(SDK::ASpartaWeapon* weapon, const std::string& socket);
    void WeaponHide(SDK::ASpartaWeapon* weapon, bool hide);
    // Сокет, к которому прикреплён актор (оружие — к руке или к поясу/спине)
    std::string AttachSocket(SDK::ASpartaWeapon* weapon);
    // Прикрепить оружие к сокету меша персонажа напрямую (вплотную к сокету)
    void AttachWeapon(SDK::ASpartaWeapon* weapon, SDK::ACharacter* character, const std::string& socket);    // ИИ персонажа (дерево поведения в BrainComponent его AI-контроллера): остановить / запустить заново
    bool StopAI(SDK::APawn* pawn);
    void RestartAI(SDK::APawn* pawn);
    float Health(SDK::USpartaHealthComponent* health);
    float MaxHealth(SDK::USpartaHealthComponent* health);
    uint8_t DeathState(SDK::USpartaHealthComponent* health);  // 0 жив, 1 умирает, 2 мёртв
    // Выставить здоровье напрямую в атрибут GAS (HealthSet.Health) — повторить чужое значение
    void SetHealth(SDK::USpartaHealthComponent* health, float value);
    // Максимальное здоровье напрямую из атрибута / в атрибут (HealthSet.MaxHealth)
    float MaxHealthValue(SDK::USpartaHealthComponent* health);
    void SetMaxHealthValue(SDK::USpartaHealthComponent* health, float value);
    // Максимум и текущее здоровье × factor (доля здоровья сохраняется) — враги крепче, пока в мире есть гость
    void ScaleMaxHealth(SDK::USpartaHealthComponent* health, float factor);
    // Билеты цели этого типа += delta (UTicketSubsystem; доступные, игра их сама берёт и возвращает); false — цели или билета нет
    bool AddAvailableTickets(SDK::UObject* context, SDK::AActor* target, const std::string& tag, int delta);
    // Смерть персонажа как при гибели от урона: игровое событие Event.Death запускает его способность смерти
    // (GA_Death_AI и наследники: анимация, отключение коллизии). StartDeath сам по себе только меняет состояние
    void SendDeathEvent(SDK::AActor* actor);
    // Игровое событие персонажу (GameplayEvent): реакции на удар (Event.Reaction.Hit.*) и смерть запускаются ими
    void SendGameplayEvent(SDK::AActor* actor, const std::string& tag);
    // Событие удара с инициатором и параметрами удара: их читает блок (GA_ActiveBlock)
    void SendHitEvent(SDK::AActor* actor, const std::string& tag, SDK::AActor* instigator, SDK::UObject* payload);
    // Строка на экране — виджет субтитров игры (WBP_Subtitle_Base), один на всё время; text пусто — убрать.
    // context — любой объект мира (свой персонаж)
    void ShowScreenMessage(SDK::APawn* context, const std::string& text);
    // Ввод игрока через игру (геймпад: GetAsyncKeyState его не видит). key — имя FKey: Gamepad_LeftShoulder, Gamepad_RightShoulder…
    void RightStick(SDK::APlayerController* controller, float& x, float& y);
    bool InputKeyDown(SDK::APlayerController* controller, const char* key);
    float WorldDeltaSeconds(SDK::UObject* context);
    // Спрятать / показать виджет (UWidget::SetVisibility: Collapsed / Visible)
    void SetWidgetVisible(SDK::UObject* widget, bool visible);
    // Камера наблюдения: снять захват цели, убрать состояние камеры смерти (оно не слушает поворот) и вернуть ввод игре
    void PrepareSpectateCamera(SDK::APawn* own);
    void RemoveAnimationCameraState(SDK::APawn* own);
    // Поза покоя врага (ABP_AI_Humanoid_C.ActiveIdleAnimation): меняют способности, например скелет ушёл под землю
    SDK::UObject* EnemyIdleAnimation(SDK::ACharacter* enemy);
    void SetEnemyIdleAnimation(SDK::ACharacter* enemy, const std::string& path);
    void CheckTickets(SDK::UObject* context, const std::vector<SDK::AActor*>& targets);
    // Цель врага на время (UTargetSelectionComponent::SetTargetOverride)
    void SetEnemyTargetOverride(SDK::ASpartaAICharacter* enemy, SDK::AActor* target, float seconds);
    // Бюджет анимации движка (выключает тик мешей вне экрана); false — нет функции в игре
    bool SetAnimationBudgetEnabled(SDK::UObject* context, bool enabled);
    void ApplyGameplayCue(SDK::AActor* target, const std::string& tag, CueKind kind);
    std::vector<std::string> ActiveCueTags(SDK::APawn* pawn);
    // Теги системы способностей актора: сколько раз выдан тег; выдать без эффекта (только этому актору, без репликации)
    int GameplayTagCount(SDK::AActor* actor, const std::string& tag);
    void AddLooseTag(SDK::AActor* actor, const std::string& tag);
    bool RemoveLooseTag(SDK::AActor* actor, const std::string& tag);
    // Теги, которые персонаж Sparta отдаёт через GameplayTagAssetInterface (не только ASC), через пробел
    std::string OwnedTagsText(SDK::AActor* actor);
    // BPI_GenericCharacter.GetCharacterID (по ней BTD_CheckEnemyType решает, можно ли хватать цель)
    std::string CharacterIdText(SDK::AActor* actor);
    // Свойства по имени по всей цепочке классов (классы блупринтов могут быть не в SDK)
    SDK::UObject* GetObjectProperty(SDK::UObject* object, const char* name);
    // Вид персонажа для копии у другого игрока (союзник): материалы меша с параметрами, наложение, системы Niagara на акторе.
    // spawnedEffects — какие системы копии уже созданы (не плодить при повторном применении)
    void ReadCharacterLook(SDK::ACharacter* actor, AllyLookMsg& out);
    void ApplyCharacterLook(SDK::ACharacter* actor, const AllyLookMsg& look, std::vector<std::string>& spawnedEffects);
    // Эффект состояния (GC_State_*) на фантоме: основной меш, свечение и наложение на тело (см. Unreal.cpp)
    std::string CompleteStateCueOnPhantom(SDK::UObject* cue, SDK::ACharacter* phantom, bool begin);
    extern const char* volatile StateCueStage;  // шаг CompleteStateCueOnPhantom — в лог, если доделка упала
    bool SetBoolProperty(SDK::UObject* object, const char* name, bool value);  // false — нет такого свойства
    // BPFL_Utility.TriggerPairedAnimation: парная анимация (захват) — события Event.Animation.Paired.* обоим, их ведёт GA_PairedAnimation
    // Игровой актор-источник загрузки мира (Sparta.StreamingSource), прикреплённый к actor, включённый, приоритет Highest
    SDK::AActor* SpawnStreamingSource(SDK::AActor* follow);
    int StreamingSourceCompleted(SDK::AActor* source);
    // Панель союзников справа на экране: строка на союзника (имя, расстояние) и под ней полоска здоровья (health 0..1, < 0 — без полоски).
    // Пустой список — убрать
    struct AllyPanelRow
    {
        std::string text;
        float health = -1.0f;
        bool hidden = false;  // союзник на виду — строка плавно гаснет, а ник и здоровье показываются над его головой
        std::string name;     // ник над головой
        SDK::ACharacter* actor = nullptr;  // фантом союзника (над ним — ник и здоровье); nullptr — не в этом мире
    };
    void ShowAllyPanel(SDK::APawn* context, const std::vector<AllyPanelRow>& rows);
    // Каждый кадр: затухание строк и плавная полоска здоровья
    void FadeAllyPanel(double dt);
    // Форма источника контроллера (вся дальность сетки) → пустой источник target; массив выделяет движок
    bool CopyControllerStreamingShapes(SDK::APlayerController* controller, SDK::UWorldPartitionStreamingSourceComponent* target);  // 1 — участки вокруг загружены, 0 — нет, -1 — не источник
    bool TriggerPairedAnimation(SDK::AActor* instigator, SDK::AActor* participant, SDK::UObject* instigatorMontage, SDK::UObject* participantMontage);
    // Перезагрузка мира, как после смерти: игрок появляется у своего последнего костра (без потерь смерти); false — нет подсистемы
    bool BeginWorldReset(SDK::UObject* context);
    // --- меню костра (WBP_MGT_LandingArea) и перенос: в кооперативе переносы ведёт хост, гость повторяет ---
    // ID пункта меню (BPI_UI_Navigable.GetNavigableOptionalID): Leave, Dungeon, FastTravel, HUB, LevelUp…; пусто — не пункт
    std::string NavigableId(SDK::UObject* widget);
    // Меню костра на экране; nullptr — не открыто
    SDK::UObject* OpenLandingMenu();
    // Виджет не спрятан (меню костра прячется, пока открыто подменю: прокачка, снаряжение)
    bool WidgetShown(SDK::UObject* widget);
    // Нажать пункт id меню костра тем же событием списка, что и игрок; false — нет такого пункта
    bool ConfirmLandingOption(SDK::UObject* menu, const std::string& id, uint8_t input);
    // Точка возрождения (BPFL_SaveLoad.Get/SetRespawnPlayerStart — имя точки у костра); пусто — нет
    std::string RespawnPlayerStart(SDK::UObject* context);
    bool SetRespawnPlayerStart(SDK::UObject* context, const std::string& playerStart);
    // Быстрое перемещение к точке, как из меню: точка возрождения, сохранение, GA_Traversal_FastTravel_HUB (сброс мира)
    bool FastTravelTo(SDK::APawn* pawn, const std::string& playerStart);
    // То же только для жертвы (событие Event.Animation.Paired.Participant): GA_PairedAnimation жертвы держит монтаж, ИИ его не перебивает
    bool TriggerPairedParticipantOnly(SDK::AActor* instigator, SDK::AActor* participant, SDK::UObject* participantMontage);
    // Снять захват цели своего персонажа. target не nullptr — только если захвачена именно она
    void ReleaseLockOn(SDK::APawn* own, SDK::AActor* target = nullptr);
    // USpartaHealthComponent::StartDeath — только состояние «умирает» (без него труп можно захватить целью)
    void MarkDying(SDK::USpartaHealthComponent* health);
    // Спавнер близости: запустить появление врага, как при входе игрока в сферу
    // Снять эффекты подземного состояния (GoUnderground: неуязвимость, невидимость для ИИ). Снимает их notify монтажа ComeUp: если копия его не проиграла,
    // она оставалась неуязвимой, хотя у хоста враг вышел и дерётся. Возвращает, сколько эффектов снято
    int RemoveUndergroundEffects(SDK::AActor* actor);
    bool SpawnerCanSpawn(SDK::UObject* spawner);  // BP_Spawner.CanSpawnEnemy
    void SpawnerActivateEnemies(SDK::UObject* spawner);  // BP_Spawner.ActivateEnemyMovement: враг ждёт, пока мир вокруг загрузится
    void TriggerSpawner(SDK::UObject* spawner, bool allowDefer = true);  // allowDefer — через очередь разрешений (RequestSpawnPermission)
    // Индекс имени FName (ComparisonIndex) — быстро сравнивать имена функций в хуке ProcessEvent
    int32_t NameIndex(const std::string& name);
    // Тег по имени (FGameplayTag — это FName; тег должен существовать в игре)
    void SetGameplayTag(SDK::FGameplayTag& tag, const std::string& name);
    // Свойства экземпляра удара (USpartaHitPayload) ↔ HitData: направление, теги, дополнительные эффекты (см. HitData).
    // withEffects — ставить и эффекты (только там, где цель — настоящая, а не копия под управлением другого игрока)
    void ReadPayloadExtras(SDK::UObject* payload, HitData& out);
    void ApplyPayloadExtras(SDK::UObject* payload, const HitData& data, bool withEffects);
    // USpartaHitPayload::Calculate{,Poise,Break}Damage — урон атаки от атакующего, до модификаторов цели
    void CalculatePayloadDamage(SDK::UObject* payload, SDK::UObject* sourceAsc, SDK::AActor* causer,
        float& damage, float& poise, float& breakDamage);
    // USpartaHitPayload::CreateGameplayEffectContextHandle → out (0x18 байт): контекст удара, как его делает игра
    // (источник, причина урона — оружие, точка попадания) — по нему играются эффекты попадания
    void PayloadEffectContext(SDK::UObject* payload, SDK::UObject* sourceAsc, SDK::AActor* causer,
        const SDK::FHitResult& hit, void* out);
    // UAbilitySystemComponent::MakeEffectContext → out (FGameplayEffectContextHandle, 0x18 байт)
    void MakeEffectContext(SDK::UObject* asc, void* out);

    // --- помощники и захватчики (0.1.7) ---
    // Запрет записи сохранений (USpartaSaveSubSystem::SetPreventFurtherSaves): держать, пока игрок в чужом мире. Загрузка уровня
    // флаг снимает — звать каждый тик. 1 — флаг был снят и поставлен заново, 0 — уже стоял, -1 — нет подсистемы
    int KeepSavesBlocked(SDK::UObject* context);
    // Призрачный вид фантома. Союзный — как у призыва оболочки (BP_Shell_Summon.InitGhostMode, голубой); враждебный — обычный
    // призрак игры (BPC_GhostFX.GhostModeInit с HostileVisuals, красный). SetPhantomHostile — повторить цвет, когда материалы
    // призрака уже созданы (появление постепенное)
    bool SetPhantomGhost(SDK::ACharacter* phantom, bool hostile);
    bool SetPhantomHostile(SDK::ACharacter* phantom, bool hostile);
    // На меше голубой материал призыва (MID_M_Ghost_Summon): его ставит логика призыва сама, через ~1 с после появления
    bool HasSummonGhostMaterial(SDK::ACharacter* phantom);
    // Красный призрак захватчика: свой экземпляр материала обычного призрака игры (MI_Ghost_Material_V5_Character) с Hostile = 1
    // и он же на все слоты меша фантома (только фантома)
    SDK::UObject* MakeHostileGhostMaterial(SDK::ACharacter* phantom);
    // Меню кооператива в мире: окно разработчиков WBP_CoopMenu (стиль игры) со своими кнопками до «BACK»; выбор приходит в
    // WBP_CoopMenu_C.HandleConfirmation (номер кнопки: свои — 0..N-1, BACK — N). nullptr — не открылось (error — почему)
    // Пункт меню: кнопка (WBP_NB_Coop), переключатель «‹ значение ›» (WBP_NB_Option) или ползунок (WBP_NB_Option_Slider) — виджеты
    // настроек игры без их объекта логики: подпись, значение и заполнение задаёт мод
    struct CoopMenuItem
    {
        enum Kind : uint8_t { Button, Toggle, Slider } kind = Button;
        std::string label;
        std::string value;    // переключатель и ползунок — текст значения
        float percent = 0;    // ползунок — заполнение 0..1
    };
    // buttonsOut — виджеты пунктов по порядку, последний — «BACK»: клик мышью ловится на их внутренней WBP_NavigationButton
    SDK::UObject* OpenCoopMenu(SDK::APawn* pawn, const std::string& title, const std::string& subtitle, const std::vector<CoopMenuItem>& items, std::string& error,
        std::vector<SDK::UObject*>& buttonsOut);
    // Показать новое значение пункта (переключатель, ползунок)
    void UpdateCoopMenuItem(SDK::UObject* widget, const CoopMenuItem& item);
    // Родная полоска здоровья призыва над головой (BPC_ShellSummonHealth) — спрятать (фигура знака)
    void HideSummonHealthBar(SDK::AActor* actor);
    // Выделить пункт (BP_VerticalBoxContainer.NavigateToCustomIndex) / какой выделен (-1 — неизвестно)
    bool CoopMenuNavigate(SDK::UObject* menu, int index);
    int CoopMenuActiveIndex(SDK::UObject* menu);
    // Закрыть (alive — окно ещё живо: убрать с экрана) и вернуть ввод игре
    void CloseCoopMenu(SDK::APawn* pawn, SDK::UObject* menu, bool alive);
    // Через ~0.4 с после открытия: снять блок ввода окна (BPFL_UI.UnblockUIInput_All) и включить кнопки (EnableNavigation)
    void ActivateCoopMenu(SDK::APawn* pawn, SDK::UObject* menu);
    void UnblockUIInput(SDK::APawn* pawn);
    // Обработчик интерфейса игры (BPC_UserInterfaceHandler на контроллере): открывает меню, включает раскладку ввода UI
    SDK::UObject* UiHandler(SDK::APawn* pawn);
    // Проявление призрака за duration секунд (материал призрака игры, параметры FadeDirection/StartTime/Duration); hostile — красный
    SDK::UObject* MakeFadeInGhostMaterial(SDK::ACharacter* phantom, bool hostile, float duration);
    // Ближайшая точка навигационной сетки (там, где ходят враги) в пределах extent от point; false — нет сетки рядом
    bool ProjectToNavigation(SDK::UObject* context, const double point[3], const double extent[3], double out[3]);
    // Скалярный параметр динамического материала (UMaterialInstanceDynamic)
    void SetMaterialScalar(SDK::UObject* material, const char* name, float value);
    // Полупрозрачный голубой призрак (фигура знака): opacity — непрозрачность, 0.4 ≈ «60 % прозрачности»
    SDK::UObject* MakeTranslucentGhostMaterial(SDK::ACharacter* phantom, float opacity);
    bool ApplyHostileGhostMaterial(SDK::ACharacter* phantom, SDK::UObject* material);
    // Уровень персонажа (UPlayerExpComponent.PlayerLevel); -1 — компонента нет. В MS2 всегда 1 (19.11) — для подбора не годится
    int PlayerLevel(SDK::APawn* pawn);
    // Сила для подбора знаков и вторжений: весь заработанный мрак (сохранение персонажа: CumulativeGloom; имя функции — историческое,
    // счётчик боссов игра не ведёт); -1 — сохранения нет
    int BossesDefeated(SDK::UObject* context);
    // Система Niagara в точке мира (знак призыва); nullptr — не создалась. Убрать — DestroyEffect
    // opacity < 0 — параметр User.Opacity не трогать
    SDK::UObject* SpawnEffectAt(SDK::UObject* context, const std::string& systemPath, const double location[3], double scale = 1.0, float opacity = -1.0f);
    void DestroyEffect(SDK::UObject* component);
    // Команда персонажа Sparta (ASpartaCharacter::SetTeam): Team.Player, Team.Hostile.Default… (отношения команд — DefaultGame.ini).
    // Фантом захватчика — враждебная команда: удары игрока по нему проходят, враги хоста (Team.Hostile.Default) его не трогают
    bool SetCharacterTeam(SDK::ACharacter* character, const std::string& team);
    // Шкала пробоя персонажа (HealthSet.BreakResistance; у врагов — «шкала парирования», её снимает идеальный блок); -1 — нет
    float BreakResistanceOf(SDK::AActor* actor);
    // Шкала пробоя — снова полная (у фантома её никто не восстанавливает: обработчик шкалы есть только у врагов)
    void RestoreBreakResistance(SDK::AActor* actor);
    // ISpartaTargetableInterface::CanBeTargeted (захват цели): 1/0, -1 — нет функции
    int CanBeTargetedNow(SDK::ACharacter* character);
    // Фантом врага: тип объекта коллизии капсулы и меша — как у живого врага рядом (поиск целей и автоприцел ищут по нему);
    // false — образца нет. info — что было и стало, для лога
    bool MatchEnemyCollision(SDK::ACharacter* phantom, std::string& info);
    // Фантом врага: компонент цели (SpartaTargetableComponent — по нему захват цели и автоприцел находят врагов; у призыва его нет)
    // с настройками компонента живого врага рядом. false — уже есть или образца нет
    bool AddEnemyTargetable(SDK::ACharacter* phantom, std::string& info);
    // Автотест: нажать «захват цели» (USpartaTargetLockComponent::ToggleTargetLock) и сказать, кто захвачен
    std::string ToggleLockOnProbe(SDK::APawn* own);
    // Материал призрака и на остальные меши фантома (одежда, маски) и прикреплённые акторы (оружие)
    void ApplyGhostMaterialToAttached(SDK::ACharacter* phantom, SDK::UObject* material);
}
