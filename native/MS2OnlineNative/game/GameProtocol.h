#pragma once
// Игровые сообщения (типы от net::MsgType::GameFirst). Сессия передаёт их как есть, пересылку между гостями
// делает хост.
#include <array>
#include <utility>
#include "../net/Protocol.h"

namespace game
{
    // Компактные пути ассетов (определены ниже)
    inline std::string PackPath(const std::string& path);
    inline std::string UnpackPath(const std::string& packed);

    enum class GameMsg : uint8_t
    {
        PlayerState = 64,  // ненадёжно, ~15 раз в секунду: где игрок и куда движется
        Appearance,        // надёжно, при входе и смене оболочки/оружия — AppearanceInfo
        Montage,           // надёжно: начало/конец монтажа анимации (атаки, перекаты, лечение...) — MontageEvent
        EnemyInfo,         // хост → гости, надёжно: id врага ↔ ключ (класс + точка появления) — EnemyInfoMsg
        EnemyState,        // хост → гости, ненадёжно, ~15 раз в секунду — EnemyStateMsg
        EnemyMontage,      // хост → гости, надёжно: u16 id + MontageEvent (playerId не используется)
        EnemyGone,         // хост → гости, надёжно: u16 id — враг пропал у хоста (выгружен, уничтожен)
        EnemyDead,         // хост → гости, надёжно: EnemyInfoMsg — враг убит у хоста (и до подключения гостя)
        EnemyReset,        // хост → гости, надёжно: хост сменил мир — все ключи врагов недействительны
        EnemyHit,          // надёжно: удар по врагу — гость → хост (хост применяет) и хост → гости (повторить) — EnemyHitMsg
        PlayerHit,         // хост → гость, надёжно: враг хоста ударил фантома гостя — гость получает удар — PlayerHitMsg
        EffectSpawn,       // хост → гости, надёжно: способность врага создала актор (облако, снаряд) — EffectSpawnMsg
        RestRequest,       // гость → хост, надёжно: str имя костра (BP_LandingAreaBase) — жду отдыха; пусто — отменил
        RestGo,            // хост → гости, надёжно: str имя костра — все готовы, отдыхаем одновременно
        DownState,         // надёжно: u8 id + u8 погиб (1) / снова в мире (0) — гость → хост, хост → все
        DeathRelease,      // хост → гости, надёжно: погибли все — обычная смерть у всех
        PullToHost,        // хост → гости, надёжно: хост вернулся после смерти — гостям перенестись к нему
        GameplayCue,       // надёжно: u8 id + u8 CueKind + str тег — эффект на своём персонаже (отравление, лечение)
        EnemyParried,      // гость → хост, надёжно: u16 id — гость парировал удар этого врага
        EnemyRiposte,      // гость → хост, надёжно: u16 id + MontageEvent — гость добивает, монтаж жертвы
        EnemyIdle,         // хост → гости, надёжно: u16 id + str путь — поза покоя врага (скелет под землёй / наверху)
        EnemyAudit,        // хост → гости, ненадёжно, раз в 3 с: u32 время + u16 врагов у хоста + u8 n + n × AuditEntry — сверка для лога
        PlayerProjectile,  // ненадёжно: игрок выстрелил — PlayerProjectileMsg; только вид, урон идёт как обычный удар (гость → хост, хост → остальным)
        EnemyGrab,         // хост → гость, надёжно: u16 id + str монтаж врага + str монтаж жертвы — враг схватил фантома гостя (парная анимация)
        // Союзники игрока (Гриша от предмета): живут в мире владельца, у остальных — копия без ИИ для вида (game\Allies).
        // Хост пересылает сообщения гостя остальным гостям как есть
        AllySpawn,         // надёжно: AllySpawnMsg — появился союзник владельца
        AllyState,         // ненадёжно, ~15 раз в секунду: AllyStateMsg
        AllyMontage,       // надёжно: u8 владелец + u8 id + MontageEvent
        AllyGone,          // надёжно: u8 владелец + u8 id — пропал или погиб
        AllyLook,          // надёжно: AllyLookMsg — вид союзника (призванный Гриша — призрачный: материалы, наложение, аура)
        LiftMove,          // надёжно: str имя лифта + u8 стоял наверху — лифт тронулся у отправителя (game\Lifts); хост пересылает остальным
        BeaconEnter,       // хост → гости, надёжно: str имя костра (BP_LandingAreaBase) — хост вошёл в светоч; у гостей InitializeEnter того же светоча
        Interact,          // надёжно: str имя актора — игрок открыл дверь/ворота/рычаг (OnInteractStart); хост пересылает остальным
        // Меню костра ведёт хост (v37): str действие + str имя костра + str параметр + u8 ввод (EInterfaceInput).
        // Open — меню хоста открылось; Close — хост вышел (гость выходит пунктом Leave); Dungeon/HUB — тот же пункт у гостя;
        // FastTravel — параметр: точка возрождения (имя точки у костра), гость переносится туда же
        CampAction,
        // хост → гости, надёжно: str имя актора BP_CinematicPlayer — у хоста началась кат-сцена; гость запускает ту же у себя
        // (сюжет общий, решение 15.11). Старые версии (0.1.4) сообщение не знают и пропускают — протокол тот же
        Cinematic,
        // надёжно, в обе стороны (хост пересылает остальным): str имя костра BP_LandingAreaBase + u8 состояние (1 зажжён, 2 очищен) —
        // у игрока костёр зажёгся или очистился; остальные повторяют у себя (Unlock / Cleanse). Протокол тот же (16.11)
        Campfire,
        // надёжно, в обе стороны (хост пересылает): str имя разрушаемого предмета BP_VFX_Breakable + 3×f32 точка удара —
        // игрок разбил его своим ударом; остальные разбивают у себя (CustomBreak). Протокол тот же (16.11)
        Breakable,
        // надёжно: str имя BP_CinematicPlayer + u8 вид (0 — голос гостя за пропуск, хосту; 1 — пропустить всем; 2 — счёт голосов)
        // + u8 голосов + u8 нужно. Пропуск кат-сцены голосованием: сцена пропускается у всех сразу, когда «пропустить» нажали все (16.11)
        CinematicSkip,
        // надёжно, в обе стороны (хост пересылает): str имя костра + str его точка возрождения (UniqueID) — игрок ждёт отдыха у
        // этого костра; погибший возродится там же, даже если костёр у него не загружен (18.11)
        RespawnPoint,
        // хост → гости, надёжно: u16 id врага + u32 маска скрытого оружия (бит i — оружие i по GetAllWeapons) — камень в руке громилы
        // прячет и показывает способность, у копии её нет (18.11)
        EnemyWeapons,
        // хост → помощник/захватчик, надёжно: u8 DismissReason — вернуться в свой мир (v38)
        Dismiss,
        // надёжно, через хоста: PvpHitMsg — удар игрока по игроку (v38)
        PvpHit,
        // надёжно, через хоста: u8 кого парировали + u8 кто парировал + f32 урон по шкале пробоя + u8 шкала сломана (оглушение) (v38)
        PvpParried,
        // надёжно, через хоста: u8 жертва + u8 добивающий + str монтаж жертвы — добивание оглушённого игрока (v38)
        PvpRiposte,
        // гость → хост, надёжно: u16 сила (побеждённые боссы) — когда загрузился мир (для силы мира в подборе вторжений) (v38)
        PowerInfo,
    };

    enum class DismissReason : uint8_t
    {
        HostDied = 1,      // хост погиб
        BossDefeated = 2,  // босс побеждён — помощник выполнил работу
        HostRested = 3,    // хост отдохнул у костра (враги мира возрождаются — призраки уходят, как в Souls)
    };

    inline const char* DismissText(DismissReason reason)
    {
        switch (reason)
        {
        case DismissReason::HostDied: return "хост погиб";
        case DismissReason::BossDefeated: return "босс побеждён";
        case DismissReason::HostRested: return "хост отдохнул у костра";
        }
        return "хост отпустил";
    }

    // Вид союзника: материалы основного меша с параметрами динамических экземпляров, материал наложения и системы Niagara,
    // прикреплённые к актору. Призрачность призванного Гриши даёт его «астральный» компонент — у копии без ИИ он не работает
    struct AllyLookMsg
    {
        struct Slot
        {
            std::string material;  // основа (у динамического материала — его родитель); пусто — не менять
            std::vector<std::pair<std::string, float>> scalars;
            std::vector<std::pair<std::string, std::array<float, 4>>> vectors;
        };

        uint8_t owner = net::InvalidId;
        uint8_t id = 0;
        std::vector<Slot> slots;
        Slot overlay;
        std::vector<std::string> effects;  // пути систем Niagara

        static void WriteSlot(net::ByteWriter& w, const Slot& slot, bool params)
        {
            w.Str(PackPath(slot.material));
            size_t scalars = params ? (std::min)(slot.scalars.size(), size_t(8)) : 0, vectors = params ? (std::min)(slot.vectors.size(), size_t(4)) : 0;
            w.U8(static_cast<uint8_t>(scalars));
            for (size_t i = 0; i < scalars; i++)
            {
                w.Str(slot.scalars[i].first);
                w.F32(slot.scalars[i].second);
            }
            w.U8(static_cast<uint8_t>(vectors));
            for (size_t i = 0; i < vectors; i++)
            {
                w.Str(slot.vectors[i].first);
                for (float v : slot.vectors[i].second) w.F32(v);
            }
        }

        static void ReadSlot(net::ByteReader& r, Slot& slot)
        {
            slot.material = UnpackPath(r.Str());
            slot.scalars.resize((std::min)(r.U8(), uint8_t(8)));
            for (auto& [name, value] : slot.scalars)
            {
                name = r.Str();
                value = r.F32();
            }
            slot.vectors.resize((std::min)(r.U8(), uint8_t(4)));
            for (auto& [name, value] : slot.vectors)
            {
                name = r.Str();
                for (float& v : value) v = r.F32();
            }
        }

        // params = false — без параметров материалов слотов (сообщение не влезло в пакет): наложение — всегда с параметрами
        void Write(net::ByteWriter& w, bool params = true) const
        {
            w.U8(owner);
            w.U8(id);
            size_t count = (std::min)(slots.size(), size_t(6)), effectCount = (std::min)(effects.size(), size_t(4));
            w.U8(static_cast<uint8_t>(count));
            for (size_t i = 0; i < count; i++) WriteSlot(w, slots[i], params);
            WriteSlot(w, overlay, true);
            w.U8(static_cast<uint8_t>(effectCount));
            for (size_t i = 0; i < effectCount; i++) w.Str(PackPath(effects[i]));
        }

        bool Read(net::ByteReader& r)
        {
            owner = r.U8();
            id = r.U8();
            slots.resize((std::min)(r.U8(), uint8_t(6)));
            for (Slot& slot : slots) ReadSlot(r, slot);
            ReadSlot(r, overlay);
            effects.resize((std::min)(r.U8(), uint8_t(4)));
            for (std::string& effect : effects) effect = UnpackPath(r.Str());
            return r.Ok();
        }
    };

    struct AllySpawnMsg
    {
        uint8_t owner = net::InvalidId;
        uint8_t id = 0;
        std::string cls;
        float pos[3] = {};
        float yaw = 0;

        void Write(net::ByteWriter& w) const
        {
            w.U8(owner);
            w.U8(id);
            w.Str(PackPath(cls));
            for (float v : pos) w.F32(v);
            w.F32(yaw);
        }

        bool Read(net::ByteReader& r)
        {
            owner = r.U8();
            id = r.U8();
            cls = UnpackPath(r.Str());
            for (float& v : pos) v = r.F32();
            yaw = r.F32();
            return r.Ok();
        }
    };

    struct AllyStateMsg
    {
        uint8_t owner = net::InvalidId;
        uint8_t id = 0;
        uint32_t time = 0;  // мс владельца
        float pos[3] = {};
        float yaw = 0;
        float vel[3] = {};

        void Write(net::ByteWriter& w) const
        {
            w.U8(owner);
            w.U8(id);
            w.U32(time);
            for (float v : pos) w.F32(v);
            w.F32(yaw);
            for (float v : vel) w.F32(v);
        }

        bool Read(net::ByteReader& r)
        {
            owner = r.U8();
            id = r.U8();
            time = r.U32();
            for (float& v : pos) v = r.F32();
            yaw = r.F32();
            for (float& v : vel) v = r.F32();
            return r.Ok();
        }
    };

    // Снаряд игрока: у других создаётся такой же для вида, без данных удара
    struct PlayerProjectileMsg
    {
        uint8_t playerId = net::InvalidId;
        std::string cls;
        float pos[3] = {};
        float rot[3] = {};  // pitch, yaw, roll
        float vel[3] = {};

        void Write(net::ByteWriter& w) const
        {
            w.U8(playerId);
            w.Str(PackPath(cls));
            for (float v : pos) w.F32(v);
            for (float v : rot) w.F32(v);
            for (float v : vel) w.F32(v);
        }

        bool Read(net::ByteReader& r)
        {
            playerId = r.U8();
            cls = UnpackPath(r.Str());
            for (float& v : pos) v = r.F32();
            for (float& v : rot) v = r.F32();
            for (float& v : vel) v = r.F32();
            return r.Ok();
        }
    };

    enum class CueKind : uint8_t { Execute, Add, Remove };

    // Удар для повторения у получателя: тип урона Float — точная расчётная величина атакующего (до защиты цели),
    // защита, реакция, полоска здоровья и смерть — по механике игры у получателя
    struct HitData
    {
        std::string payloadClass;  // класс параметров удара (BP_SpartaHitPayload_C и др.)
        std::string effect;        // класс эффекта урона (GE_MeleeDamageBase_C и др.)
        std::string reaction;      // тег реакции на удар
        float damage = 0, poise = 0, breakDamage = 0;  // рассчитанные атакующим (до защиты и бонусов)
        float dealt = 0;           // итог у атакующего (с бонусами оружия и защитой цели) — для ударов по врагам
        float from[3] = {};        // где атакующий — направление удара и реакции
        // Не передаются: урон атаки до модификаторов цели (USpartaHitPayload::Calculate*Damage от атакующего).
        // У фантома (призываемой оболочки) свой модификатор входящего урона — каждый удар = 1.0, поэтому удар по
        // фантому пересылается гостю с этими величинами
        float rawDamage = -1, rawPoise = -1, rawBreak = -1;
        // Свойства экземпляра удара (v31): у каждой атаки свои — заданы в её монтаже или способности, а не в классе.
        // Без них у получателя терялись направление удара, теги и дополнительные эффекты (GE_BlockPoiseRegen, накопление яда)
        struct Extra
        {
            std::string effect;  // класс GameplayEffect
            uint8_t order = 0;   // ESpartaApplyOrder: до урона / после / после события
        };
        uint8_t strike = 0;      // ESpartaStrikeDirection
        int32_t stacks = 0;      // CustomElementalStacks
        std::string damageTag, poiseTag, breakTag;  // DamageDataTag, PoiseDamageDataTag, BreakDamageDataTag
        std::vector<std::string> tags;              // PayloadTags
        std::vector<Extra> extras;                  // AdditionalEffects
        std::string poiseEffect, breakEffect, brokenEffect;  // классы эффектов стойкости, пробоя и сломанной стойки

        void Write(net::ByteWriter& w) const
        {
            w.Str(PackPath(payloadClass));
            w.Str(PackPath(effect));
            w.Str(reaction);
            w.F32(damage);
            w.F32(poise);
            w.F32(breakDamage);
            w.F32(dealt);
            for (float v : from) w.F32(v);
            w.U8(strike);
            w.U32(static_cast<uint32_t>(stacks));
            w.Str(damageTag);
            w.Str(poiseTag);
            w.Str(breakTag);
            size_t tagCount = (std::min)(tags.size(), size_t(16)), extraCount = (std::min)(extras.size(), size_t(8));
            w.U8(static_cast<uint8_t>(tagCount));
            for (size_t i = 0; i < tagCount; i++) w.Str(tags[i]);
            w.U8(static_cast<uint8_t>(extraCount));
            for (size_t i = 0; i < extraCount; i++)
            {
                w.Str(PackPath(extras[i].effect));
                w.U8(extras[i].order);
            }
            w.Str(PackPath(poiseEffect));
            w.Str(PackPath(breakEffect));
            w.Str(PackPath(brokenEffect));
        }

        bool Read(net::ByteReader& r)
        {
            payloadClass = UnpackPath(r.Str());
            effect = UnpackPath(r.Str());
            reaction = r.Str();
            damage = r.F32();
            poise = r.F32();
            breakDamage = r.F32();
            dealt = r.F32();
            for (float& v : from) v = r.F32();
            strike = r.U8();
            stacks = static_cast<int32_t>(r.U32());
            damageTag = r.Str();
            poiseTag = r.Str();
            breakTag = r.Str();
            tags.resize((std::min)(r.U8(), uint8_t(16)));
            for (std::string& tag : tags) tag = r.Str();
            extras.resize((std::min)(r.U8(), uint8_t(8)));
            for (Extra& extra : extras)
            {
                extra.effect = UnpackPath(r.Str());
                extra.order = r.U8();
            }
            poiseEffect = UnpackPath(r.Str());
            breakEffect = UnpackPath(r.Str());
            brokenEffect = UnpackPath(r.Str());
            return r.Ok();
        }
    };

    struct EnemyHitMsg
    {
        uint16_t enemyId = 0;
        uint8_t attacker = net::InvalidId;  // id игрока, нанёсшего удар (InvalidId — не игрок: NPC, другой враг)
        HitData hit;

        void Write(net::ByteWriter& w) const
        {
            w.U16(enemyId);
            w.U8(attacker);
            hit.Write(w);
        }

        bool Read(net::ByteReader& r)
        {
            enemyId = r.U16();
            attacker = r.U8();
            return hit.Read(r);
        }
    };

    struct PlayerHitMsg
    {
        uint16_t enemyId = 0;  // какой враг ударил (0 — неизвестно)
        HitData hit;

        void Write(net::ByteWriter& w) const
        {
            w.U16(enemyId);
            hit.Write(w);
        }

        bool Read(net::ByteReader& r)
        {
            enemyId = r.U16();
            return hit.Read(r);
        }
    };

    // PvP (v38): удар игрока по игроку. Попадание засчитывает экран атакующего (его удар по фантому жертвы), урон считает жертва —
    // сырые величины атаки, защита её; неуязвимость рывка и кат-сцену проверяет она же
    struct PvpHitMsg
    {
        uint8_t victim = net::InvalidId;
        uint8_t attacker = net::InvalidId;  // хост ставит сам по отправителю (гость не выдаст себя за другого)
        HitData hit;

        void Write(net::ByteWriter& w) const
        {
            w.U8(victim);
            w.U8(attacker);
            hit.Write(w);
        }

        bool Read(net::ByteReader& r)
        {
            victim = r.U8();
            attacker = r.U8();
            return hit.Read(r);
        }
    };

    // Актор, созданный способностью врага (ядовитое облако, снаряд-корни): у гостя способности врагов не работают
    // (ИИ выключен, монтажи — от хоста), поэтому он создаёт такой же сам. Урон по-прежнему решает хост
    struct EffectSpawnMsg
    {
        // Параметр появления (свойство ExposeOnSpawn: цель самонаведения, смещение...) — задаётся до FinishSpawning
        struct Param
        {
            enum Kind : uint8_t { Raw, Player, Enemy };
            std::string name;
            Kind kind = Raw;
            std::string data;  // Raw — байты значения; Player — u8 id игрока; Enemy — u16 id врага
        };

        uint16_t enemyId = 0;  // чей (владелец / зачинщик актора)
        std::string cls;       // путь класса
        bool hasHit = false;   // снаряд: гость сам наносит этот удар, когда снаряд подлетит к нему
        HitData hit;
        float pos[3] = {};
        float rot[3] = {};     // pitch, yaw, roll
        std::vector<Param> params;

        void Write(net::ByteWriter& w) const
        {
            w.U16(enemyId);
            w.Str(PackPath(cls));
            w.U8(hasHit ? 1 : 0);
            if (hasHit) hit.Write(w);
            for (float v : pos) w.F32(v);
            for (float v : rot) w.F32(v);
            w.U8(static_cast<uint8_t>(params.size()));
            for (auto& p : params)
            {
                w.Str(p.name);
                w.U8(p.kind);
                w.Str(p.data);
            }
        }

        bool Read(net::ByteReader& r)
        {
            enemyId = r.U16();
            cls = UnpackPath(r.Str());
            hasHit = r.U8() != 0;
            if (hasHit) hit.Read(r);
            for (float& v : pos) v = r.F32();
            for (float& v : rot) v = r.F32();
            params.resize(r.U8());
            for (auto& p : params)
            {
                p.name = r.Str();
                p.kind = static_cast<Param::Kind>(r.U8());
                p.data = r.Str();
            }
            return r.Ok();
        }
    };

    // Враг на двух ПК — один и тот же, если совпадают класс и точка появления (там остаётся его ИИ-контроллер;
    // имена акторов разные — номера объектов)
    struct EnemyInfoMsg
    {
        uint16_t id = 0;
        std::string cls;  // путь класса
        float spawn[3] = {};
        std::string spawner;  // имя спавнера, создавшего врага (одно на всех ПК: BP_Spawner_Proximity_C_UAID_…); пусто — неизвестен

        void Write(net::ByteWriter& w) const
        {
            w.U16(id);
            w.Str(PackPath(cls));
            for (float v : spawn) w.F32(v);
            w.Str(spawner);
        }

        bool Read(net::ByteReader& r)
        {
            id = r.U16();
            cls = UnpackPath(r.Str());
            for (float& v : spawn) v = r.F32();
            spawner = r.Str();
            return r.Ok();
        }
    };

    struct EnemyStateMsg
    {
        uint16_t id = 0;
        uint32_t time = 0;  // мс хоста
        float pos[3] = {};
        float yaw = 0;
        float vel[3] = {};
        float health = 0;
        float maxHealth = 0;  // у хоста с гостями враги крепче (CoopEnemyHealth) — копия берёт тот же максимум
        uint8_t death = 0;  // ESpartaDeathState: 0 жив, 1 умирает, 2 мёртв
        uint8_t montage = 0;  // у хоста играет монтаж (нет — у копии снять свой: поза «до агрессии» и т. п.)
        // Сколько ударов каждого гостя (индекс id - 1; счёт по кругу) хост применил до этого снимка: снимок, в котором
        // ещё нет своего удара, не должен поднимать здоровье копии
        uint8_t guestHits[net::MaxPlayers - 1] = {};

        void Write(net::ByteWriter& w) const
        {
            w.U16(id);
            w.U32(time);
            for (float v : pos) w.F32(v);
            w.F32(yaw);
            for (float v : vel) w.F32(v);
            w.F32(health);
            w.F32(maxHealth);
            w.U8(death);
            w.U8(montage);
            for (uint8_t v : guestHits) w.U8(v);
        }

        bool Read(net::ByteReader& r)
        {
            id = r.U16();
            time = r.U32();
            for (float& v : pos) v = r.F32();
            yaw = r.F32();
            for (float& v : vel) v = r.F32();
            health = r.F32();
            maxHealth = r.F32();
            death = r.U8();
            montage = r.U8();
            for (uint8_t& v : guestHits) v = r.U8();
            return r.Ok();
        }
    };

    // Профиль персонажа: облик и снаряжение. Фантом появляется только после него. Слои анимации (локомоция и пр.)
    // игра подключает под оболочку и оружие; базу движений motion matching выбирает по оружию в руках —
    // без оружия у фантома нет ходьбы и бега
    // Пути ассетов в сообщениях — компактно, иначе профиль с десятком оружия не влезает в пакет:
    // "/Game/Sparta/A/B.B_C" → "~A/B|C", "/Game/Sparta/A/B.B" → "~A/B|"
    inline std::string PackPath(const std::string& path)
    {
        static const std::string prefix = "/Game/Sparta/";
        std::string s = path;
        size_t dot = s.rfind('.'), slash = s.rfind('/');
        if (dot != std::string::npos && slash != std::string::npos && dot > slash)
        {
            std::string package = s.substr(slash + 1, dot - slash - 1), object = s.substr(dot + 1);
            if (object == package)
                s = s.substr(0, dot) + "|";
            else if (object == package + "_C")
                s = s.substr(0, dot) + "|C";
        }
        return s.rfind(prefix, 0) == 0 ? "~" + s.substr(prefix.size()) : s;
    }

    inline std::string UnpackPath(const std::string& packed)
    {
        std::string s = packed.rfind('~', 0) == 0 ? "/Game/Sparta/" + packed.substr(1) : packed;
        size_t bar = s.rfind('|');
        if (bar == std::string::npos) return s;
        std::string suffix = s.substr(bar + 1), base = s.substr(0, bar);
        std::string name = base.substr(base.rfind('/') + 1);
        return base + "." + name + (suffix == "C" ? "_C" : "");
    }

    struct WeaponInfo
    {
        std::string path;        // класс оружия
        std::string socket;      // к какому сокету прикреплено (рука, пояс, спина...)
        bool inHand = false;
        bool hidden = false;
        bool additional = false; // создаётся само вместе с другим оружием (AdditionalWeaponToSpawn) — не выдавать
        bool meshHidden = false; // скрыт сам меш оружия (огнестрел виден только при прицеливании — показывает
                                 // способность прицела у владельца, у фантома её нет)

        bool operator==(const WeaponInfo& o) const
        {
            return path == o.path && socket == o.socket && inHand == o.inHand && hidden == o.hidden &&
                additional == o.additional && meshHidden == o.meshHidden;
        }
        bool operator<(const WeaponInfo& o) const { return path < o.path; }
    };

    // Одежда и маски (одеяния истинного обличия и оболочек): BPC_AttachableItems, ActiveClothing / ActiveMasks
    struct AttachableInfo
    {
        std::string path;      // класс предмета
        uint8_t category = 0;  // EAttachableCategory
        bool mask = false;
        bool visible = true;

        bool operator==(const AttachableInfo& o) const
        {
            return path == o.path && category == o.category && mask == o.mask && visible == o.visible;
        }
    };

    struct AppearanceInfo
    {
        uint8_t playerId = net::InvalidId;
        std::string mesh;                 // "/Game/.../SK_....SK_..."
        std::vector<std::string> layers;  // классы слоёв анимации "/Game/.../ABPL_....ABPL_..._C"
        std::vector<WeaponInfo> weapons;  // всё экипированное оружие и где оно
        std::vector<std::string> materials;  // материал каждого слота меша — так скин отличается от обычного вида ("" — не менять)
        std::vector<AttachableInfo> attachables;

        void Write(net::ByteWriter& w) const
        {
            w.U8(playerId);
            w.Str(PackPath(mesh));
            WriteList(w, layers);
            WriteList(w, materials);
            w.U8(static_cast<uint8_t>(attachables.size()));
            for (auto& item : attachables)
            {
                w.Str(PackPath(item.path));
                w.U8(item.category);
                w.U8((item.mask ? 1 : 0) | (item.visible ? 2 : 0));
            }
            w.U8(static_cast<uint8_t>(weapons.size()));
            for (auto& weapon : weapons)
            {
                w.Str(PackPath(weapon.path));
                w.Str(weapon.socket);
                w.U8((weapon.inHand ? 1 : 0) | (weapon.hidden ? 2 : 0) | (weapon.additional ? 4 : 0) |
                    (weapon.meshHidden ? 8 : 0));
            }
        }

        bool Read(net::ByteReader& r)
        {
            playerId = r.U8();
            mesh = UnpackPath(r.Str());
            ReadList(r, layers);
            ReadList(r, materials);
            attachables.resize(r.U8());
            for (auto& item : attachables)
            {
                item.path = UnpackPath(r.Str());
                item.category = r.U8();
                uint8_t flags = r.U8();
                item.mask = flags & 1;
                item.visible = flags & 2;
            }
            weapons.resize(r.U8());
            for (auto& weapon : weapons)
            {
                weapon.path = UnpackPath(r.Str());
                weapon.socket = r.Str();
                uint8_t flags = r.U8();
                weapon.inHand = flags & 1;
                weapon.hidden = flags & 2;
                weapon.additional = flags & 4;
                weapon.meshHidden = flags & 8;
            }
            return r.Ok();
        }

        bool operator==(const AppearanceInfo& o) const
        {
            return mesh == o.mesh && layers == o.layers && weapons == o.weapons && materials == o.materials && attachables == o.attachables;
        }

        // Тот же набор оружия (раскладка может отличаться)
        bool SameWeaponSet(const AppearanceInfo& o) const
        {
            if (weapons.size() != o.weapons.size()) return false;
            for (size_t i = 0; i < weapons.size(); i++)
                if (weapons[i].path != o.weapons[i].path || weapons[i].additional != o.weapons[i].additional) return false;
            return true;
        }

    private:
        static void WriteList(net::ByteWriter& w, const std::vector<std::string>& list)
        {
            w.U8(static_cast<uint8_t>(list.size()));
            for (auto& item : list) w.Str(PackPath(item));
        }

        static void ReadList(net::ByteReader& r, std::vector<std::string>& list)
        {
            list.resize(r.U8());
            for (auto& item : list) item = UnpackPath(r.Str());
        }
    };

    struct MontageEvent
    {
        uint8_t playerId = net::InvalidId;
        uint32_t time = 0;   // мс отправителя — проиграть в тот же момент, что и интерполируемое положение
        bool play = false;   // false — монтаж закончился / прерван
        std::string path;    // "/Game/.../AM_....AM_..."
        float position = 0;  // с какого места (монтаж мог начаться между проверками)
        float rate = 1;

        void Write(net::ByteWriter& w) const
        {
            w.U8(playerId);
            w.U32(time);
            w.U8(play ? 1 : 0);
            w.Str(PackPath(path));
            w.F32(position);
            w.F32(rate);
        }

        bool Read(net::ByteReader& r)
        {
            playerId = r.U8();
            time = r.U32();
            play = r.U8() != 0;
            path = UnpackPath(r.Str());
            position = r.F32();
            rate = r.F32();
            return r.Ok();
        }
    };

    struct PlayerState
    {
        uint8_t playerId = net::InvalidId;
        uint32_t time = 0;       // мс отправителя — отбросить устаревшие (пакеты приходят не по порядку)
        uint32_t worldHash = 0;  // в каком мире игрок (хэш имени UWorld): главное меню ≠ открытый мир
        float pos[3] = {};
        float yaw = 0;
        float vel[3] = {};
        float accel[3] = {};  // ускорение от ввода (CharacterMovement) — по нему анимация видит остановку
        float maxSpeed = 0;   // предел скорости сейчас (бег, ходьба в блоке): из него слой анимации строит траекторию
        uint8_t gaitFlags = 0;  // LocomotionFlags: походка своего слоя анимации (ходьба, спринт, блок, стрейф)
        float health = -1, maxHealth = -1;  // для панели союзника у других (-1 — неизвестно)
        uint32_t liftId = 0;    // стоит на лифте: id компонента лифта (LiftSync::BaseOf), 0 — нет
        float liftRel[3] = {};  // смещение от этого компонента — фантом у других держится на своей платформе

        void Write(net::ByteWriter& w) const
        {
            w.U8(playerId);
            w.U32(time);
            w.U32(worldHash);
            for (float v : pos) w.F32(v);
            w.F32(yaw);
            for (float v : vel) w.F32(v);
            for (float v : accel) w.F32(v);
            w.F32(maxSpeed);
            w.U8(gaitFlags);
            w.F32(health);
            w.F32(maxHealth);
            w.U32(liftId);
            if (liftId) for (float v : liftRel) w.F32(v);
        }

        bool Read(net::ByteReader& r)
        {
            playerId = r.U8();
            time = r.U32();
            worldHash = r.U32();
            for (float& v : pos) v = r.F32();
            yaw = r.F32();
            for (float& v : vel) v = r.F32();
            for (float& v : accel) v = r.F32();
            maxSpeed = r.F32();
            gaitFlags = r.U8();
            health = r.F32();
            maxHealth = r.F32();
            liftId = r.U32();
            if (liftId) for (float& v : liftRel) v = r.F32();
            return r.Ok();
        }
    };
}
