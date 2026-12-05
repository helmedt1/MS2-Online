// Проверка сетевого ядра без игры: хост и два гостя в одном процессе через UDP на 127.0.0.1,
// с потерей 30% пакетов. Сборка и запуск: build.cmd test
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <random>
#include <thread>
#include "../Log.h"
#include "../net/Session.h"
#include "../net/SimTransport.h"
#include "../net/UdpTransport.h"
#include "../game/Audit.h"
#include "../game/GameProtocol.h"
#include "../game/Roles.h"

using namespace net;

namespace
{
    constexpr uint16_t Port = 27790;
    constexpr uint8_t MsgCounter = 64;
    constexpr uint8_t MsgAnnounce = 65;

    // Теряет часть исходящих пакетов
    class LossyTransport : public Transport
    {
    public:
        LossyTransport(Transport& inner, unsigned seed) : inner(inner), rng(seed) {}
        float loss = 0.3f;

        bool Open(bool host) override { return inner.Open(host); }
        void Close() override { inner.Close(); }
        bool SendTo(const NetAddress& to, const uint8_t* data, size_t size) override
        {
            if (std::uniform_real_distribution<float>(0, 1)(rng) < loss) return true;
            return inner.SendTo(to, data, size);
        }
        bool Receive(NetAddress& from, std::vector<uint8_t>& data) override { return inner.Receive(from, data); }
        const char* Name() const override { return "UDP с потерями"; }

    private:
        Transport& inner;
        std::mt19937 rng;
    };

    // Один сокет на несколько сессий подряд: тот же адрес после «вылета». Немой — ничего не отправляет (прощание теряется)
    class SharedTransport : public Transport
    {
    public:
        explicit SharedTransport(Transport& inner) : inner(inner) {}
        bool mute = false;

        bool Open(bool host) override { return opened || (opened = inner.Open(host)); }
        void Close() override {}
        bool SendTo(const NetAddress& to, const uint8_t* data, size_t size) override
        {
            return mute || inner.SendTo(to, data, size);
        }
        bool Receive(NetAddress& from, std::vector<uint8_t>& data) override { return inner.Receive(from, data); }
        const char* Name() const override { return "UDP, общий сокет"; }

    private:
        Transport& inner;
        bool opened = false;
    };

    // Транспорт, который сам сообщает об обрыве связи (как Steam): адреса кладёт тест
    class ReportingTransport : public Transport
    {
    public:
        explicit ReportingTransport(Transport& inner) : inner(inner) {}
        std::deque<NetAddress> lost;

        bool Open(bool host) override { return inner.Open(host); }
        void Close() override { inner.Close(); }
        bool SendTo(const NetAddress& to, const uint8_t* data, size_t size) override { return inner.SendTo(to, data, size); }
        bool Receive(NetAddress& from, std::vector<uint8_t>& data) override { return inner.Receive(from, data); }
        bool PollDisconnected(NetAddress& who) override
        {
            if (lost.empty()) return false;
            who = lost.front();
            lost.pop_front();
            return true;
        }
        const char* Name() const override { return "UDP с сообщением об обрыве"; }

    private:
        Transport& inner;
    };

    struct LeftCounter : Session::Listener
    {
        int left = 0;
        void OnPlayerLeft(uint8_t) override { left++; }
    };

    // Хост с правилами ячеек: решает по роли из рукопожатия
    struct SlotHost : Session::Listener
    {
        game::SlotRules rules;
        double clock = 0;  // время правил (своё, его двигает тест)
        bool cutscene = false;
        int joined = 0;
        uint8_t OnJoinRequest(uint8_t id, const std::vector<uint8_t>& info) override
        {
            game::PlayerInfo p = game::PlayerInfo::Read(info);
            uint8_t reason = rules.Decide(p.role, clock, cutscene, true);
            if (!reason) rules.OnJoined(id, p.role, clock);
            return reason;
        }
        void OnPlayerJoined(uint8_t, const std::string&) override { joined++; }
        void OnPlayerLeft(uint8_t id) override { rules.OnLeft(id, clock); }
    };

    struct Node : Session::Listener
    {
        Node(const char* name, uint16_t port, unsigned seed) : name(name), udp(port), lossy(udp, seed), session(lossy, *this) {}

        const char* name;
        UdpTransport udp;
        LossyTransport lossy;
        Session session;
        int joined = 0, left = 0, counterNext = 0, counterErrors = 0, announces = 0;
        bool ended = false;

        void OnPlayerJoined(uint8_t, const std::string&) override { joined++; }
        void OnPlayerLeft(uint8_t) override { left++; }
        void OnSessionEnded(const char*) override { ended = true; }
        void OnMessage(uint8_t, uint8_t type, ByteReader& r) override
        {
            if (type == MsgCounter)
            {
                if (static_cast<int>(r.U32()) != counterNext) counterErrors++;
                counterNext++;
            }
            else if (type == MsgAnnounce)
            {
                announces++;
            }
        }
    };

    double Now();

    // Узел с имитацией плохой сети
    struct SimNode : Session::Listener
    {
        SimNode(uint16_t port, const SimSettings& sim, unsigned seed)
            : transport(std::make_unique<UdpTransport>(port), sim, seed), session(transport, *this) {}

        SimTransport transport;
        Session session;
        int counterNext = 0, counterErrors = 0;
        double sentAt[200] = {};              // заполняет отправитель
        double latencySum = 0, latencyMax = 0;

        void OnMessage(uint8_t, uint8_t type, ByteReader& r) override
        {
            if (type != MsgCounter) return;
            uint32_t index = r.U32();
            if (static_cast<int>(index) != counterNext) counterErrors++;
            counterNext++;
            if (index >= 200) return;
            double latency = Now() - sentAt[index];
            latencySum += latency;
            latencyMax = (std::max)(latencyMax, latency);
        }
    };

    int Failures = 0;

    void Check(bool ok, const char* what)
    {
        printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", what);
        if (!ok) Failures++;
    }

    double Now()
    {
        static auto start = std::chrono::steady_clock::now();
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    }

    // Крутить Update всех узлов, пока не выполнится условие или не выйдет время
    template <typename Cond>
    bool RunUntil(std::initializer_list<Node*> nodes, double seconds, Cond cond)
    {
        double end = Now() + seconds;
        while (Now() < end)
        {
            for (Node* n : nodes) n->session.Update(Now());
            if (cond()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
}

int main()
{
    LogOpen(nullptr);

    // Компактные пути ассетов в игровых сообщениях
    for (const char* path : { "/Game/Sparta/Core/Weapons/Player/DaggerAxe/WP_DaggerAxe_Axe.WP_DaggerAxe_Axe_C",
             "/Game/Sparta/Characters/Shells/Eredrim/Art/Mesh/SK_Eredrim.SK_Eredrim", "/Game/Other/A.B", "/Script/Engine.Character" })
    {
        std::string packed = game::PackPath(path);
        Check(game::UnpackPath(packed) == path, (std::string("путь туда-обратно: ") + path + " → " + packed).c_str());
    }

    // Сверка врагов: каждое поле ловится, допуски работают, о разовом расхождении не сообщаем
    {
        using namespace game;
        AuditEntry hostEnemy;
        hostEnemy.id = 7;
        hostEnemy.pos[0] = 1000;
        hostEnemy.health = 100;
        hostEnemy.montage = AuditHash("Attack_01");
        AuditLocal copy;
        copy.found = true;
        copy.pos[0] = 1000 + AuditPositionTolerance - 1;
        copy.health = 100 + AuditHealthTolerance - 1;
        copy.montage = hostEnemy.montage;
        Check(AuditCompare(hostEnemy, copy) == 0, "сверка: совпадение в пределах допусков");
        auto differs = [&](auto change) {
            AuditLocal other = copy;
            change(other);
            return AuditCompare(hostEnemy, other);
        };
        Check(differs([](AuditLocal& l) { l.found = false; }) == AuditMissing, "сверка: нет копии");
        Check(differs([](AuditLocal& l) { l.pos[2] = 500; }) == AuditPosition, "сверка: положение");
        Check(differs([](AuditLocal& l) { l.health = 50; }) == AuditHealth, "сверка: здоровье");
        Check(differs([](AuditLocal& l) { l.dead = true; }) == AuditDeath, "сверка: смерть (труп по остальным полям не сравниваем)");
        Check(differs([](AuditLocal& l) { l.montage = 0; }) == AuditMontage, "сверка: монтаж");
        Check(differs([](AuditLocal& l) { l.hidden = true; }) == AuditHidden, "сверка: видимость");
        Check(differs([](AuditLocal& l) { l.health = -1; }) == 0, "сверка: нет здоровья — не сравниваем");
        Check(AuditHash("Attack_01") != AuditHash("Attack_02"), "сверка: хеш различает имена");

        net::ByteWriter w;
        hostEnemy.hidden = true;
        hostEnemy.dead = true;
        hostEnemy.Write(w);
        Check(w.Size() * AuditPerPacket + 16 <= net::MaxPacketSize, "сверка: пачка помещается в пакет");
        net::ByteReader r(w.Data(), w.Size());
        AuditEntry read;
        Check(read.Read(r) && read.id == 7 && read.pos[0] == 1000 && read.health == 100 && read.dead && read.hidden &&
            read.montage == hostEnemy.montage && r.Remaining() == 0, "сверка: запись туда-обратно");
        net::ByteReader cut(w.Data(), w.Size() - 1);
        Check(!read.Read(cut), "сверка: обрезанная запись не читается");

        AuditTracker tracker;
        Check(tracker.Update(1, AuditHealth).fresh == 0, "сверка: разовое расхождение молчит");
        Check(tracker.Update(1, 0).resolved == 0, "сверка: о разовом и конце не сообщаем");
        tracker.Update(1, AuditHealth);
        Check(tracker.Update(1, AuditHealth).fresh == AuditHealth, "сверка: два раза подряд — сообщаем");
        Check(tracker.Update(1, AuditHealth).fresh == 0, "сверка: сообщаем один раз");
        tracker.Update(2, AuditMontage);
        Check(tracker.Update(2, AuditPosition).fresh == 0, "сверка: разные поля подряд — не «два раза»");
        AuditTracker::Result healed = tracker.Update(1, 0);
        Check(healed.resolved == AuditHealth && healed.fresh == 0, "сверка: сошлось — сообщаем");
    }

    // Снаряд игрока: туда-обратно, обрезанный не читается
    {
        using namespace game;
        PlayerProjectileMsg shot;
        shot.playerId = 2;
        shot.cls = "/Game/Sparta/Core/Projectiles/Crossbow/BP_Projectile_Crossbow_Primary.BP_Projectile_Crossbow_Primary_C";
        shot.pos[1] = 10;
        shot.rot[1] = 90;
        shot.vel[0] = 5000;
        net::ByteWriter w;
        shot.Write(w);
        net::ByteReader r(w.Data(), w.Size());
        PlayerProjectileMsg read;
        Check(read.Read(r) && read.playerId == 2 && read.cls == shot.cls && read.pos[1] == 10 && read.rot[1] == 90 && read.vel[0] == 5000 && r.Remaining() == 0, "снаряд игрока: туда-обратно");
        Check(w.Size() + net::HeaderSize <= net::MaxPacketSize, "снаряд игрока: помещается в пакет");
        net::ByteReader cut(w.Data(), w.Size() - 1);
        Check(!read.Read(cut), "снаряд игрока: обрезанный не читается");
    }

    // Роли и ячейки (решения 19.11)
    {
        using game::Role;
        using game::SlotRules;
        auto reject = [](RejectReason r) { return static_cast<uint8_t>(r); };

        game::PlayerInfo info;
        info.role = Role::Invader;
        info.power = { 57, 6, 3 };
        game::PlayerInfo back = game::PlayerInfo::Read(info.Write());
        Check(back.role == Role::Invader && back.power.level == 57 && back.power.weapon == 6 && back.power.sidearm == 3, "роли: сведения туда-обратно");
        Check(game::PlayerInfo::Read({}).role == Role::Partner, "роли: без сведений — напарник (старые версии)");
        game::Power strongest = game::Power::Max({ 10, 8, 1 }, { 40, 2, 5 });
        Check(strongest.level == 40 && strongest.weapon == 8 && strongest.sidearm == 5, "роли: сила мира — максимум по каждому числу");

        SlotRules partners;
        Check(partners.Decide(Role::Partner, 0, false, true) == 0, "ячейки: первый напарник");
        partners.OnJoined(1, Role::Partner, 0);
        Check(partners.Decide(Role::Helper, 0, false, true) == reject(RejectReason::NoSlot), "ячейки: помощник при напарнике — нельзя");
        partners.OnJoined(2, Role::Partner, 0);
        Check(partners.Decide(Role::Partner, 0, false, true) == reject(RejectReason::NoSlot), "ячейки: третий напарник — нельзя");
        Check(partners.Decide(Role::Invader, 0, false, true) == 0 && partners.InvaderSlotFor(0) == 0, "ячейки: захватчик 1 при двух напарниках");
        partners.OnJoined(3, Role::Invader, 0);
        Check(partners.InvaderSlotFor(1) == 1, "ячейки: 2 союзника — ячейка 2 открыта сразу");
        partners.OnJoined(4, Role::Invader, 1);
        Check(partners.Decide(Role::Invader, 2, false, true) == reject(RejectReason::NoSlot), "ячейки: обе ячейки захватчиков заняты");
        Check(partners.Decide(Role::Invader, 2, false, false) == reject(RejectReason::NoSlot), "ячейки: вторжения выключены");

        SlotRules alone;
        Check(alone.Decide(Role::Invader, 0, true, true) == reject(RejectReason::Busy), "ячейки: кат-сцена — захватчику подождать");
        alone.OnJoined(1, Role::Invader, 0);
        Check(alone.Decide(Role::Invader, 179, false, true) == reject(RejectReason::NoSlot), "ячейки: хост один, захватчик 1 в мире меньше 3 мин — ячейка 2 закрыта");
        Check(alone.Decide(Role::Invader, 180, false, true) == 0 && alone.InvaderSlotFor(180) == 1, "ячейки: захватчик 1 прожил 3 мин — ячейка 2 открыта");
        alone.OnJoined(2, Role::Invader, 180);
        alone.OnLeft(1, 200);  // захватчик 1 погиб, пока второй уже в мире — второй ячейку не теряет
        Check(alone.Count(Role::Invader) == 1 && alone.RoleOf(2) == Role::Invader, "ячейки: гибель первого не выкидывает второго");
        Check(alone.Decide(Role::Invader, 300, false, true) == reject(RejectReason::NoSlot), "ячейки: перезарядка ячейки 1 (5 мин)");
        Check(alone.Decide(Role::Invader, 500, false, true) == 0 && alone.InvaderSlotFor(500) == 0, "ячейки: после перезарядки ячейка 1 снова открыта");
        alone.OnLeft(2, 510);
        alone.OnJoined(3, Role::Invader, 700);  // ячейка 1; перезарядка ячейки 2 — до 810
        Check(alone.InvaderSlotFor(815) < 0, "ячейки: после перезарядки ячейка 2 открывается только по своему условию");
        Check(alone.InvaderSlotFor(880) == 1, "ячейки: …и открывается, когда захватчик 1 прожил 3 мин");

        SlotRules helpers;
        helpers.OnJoined(1, Role::Helper, 0);
        Check(helpers.Decide(Role::Partner, 0, false, true) == reject(RejectReason::NoSlot), "ячейки: напарник при помощнике — нельзя");
        helpers.OnJoined(2, Role::Helper, 0);
        Check(helpers.Decide(Role::Helper, 0, false, true) == reject(RejectReason::NoSlot), "ячейки: третий помощник — нельзя");
        Check(helpers.InvaderSlotFor(0) == 0, "ячейки: при двух помощниках — захватчик 1");

        // Через сессию: третий помощник получает отказ, остальные видят роли друг друга
        SlotHost slotHost;
        UdpTransport hostSide(Port + 30);
        Session roleHost(hostSide, slotHost);
        NetAddress address;
        NetAddress::Parse("127.0.0.1", Port + 30, address);
        game::PlayerInfo hostInfo;
        hostInfo.role = Role::Host;
        Check(roleHost.Host("Хост", Now(), hostInfo.Write()), "роли в сессии: хост открыт");
        UdpTransport t1(0), t2(0), t3(0);
        Session::Listener q1, q2, q3;
        Session g1(t1, q1), g2(t2, q2), g3(t3, q3);
        game::PlayerInfo helper;
        helper.role = Role::Helper;
        helper.power = { 20, 3, 0 };
        auto run = [&](double seconds, auto cond) {
            double end = Now() + seconds;
            while (Now() < end)
            {
                roleHost.Update(Now());
                g1.Update(Now());
                g2.Update(Now());
                g3.Update(Now());
                if (cond()) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        g1.Join(address, "Помощник 1", Now(), helper.Write());
        g2.Join(address, "Помощник 2", Now(), helper.Write());
        Check(run(5, [&] { return g1.Players().size() == 3 && g2.Players().size() == 3; }), "роли в сессии: два помощника вошли");
        Check(game::PlayerInfo::Read(g1.PlayerInfo(HostId)).role == Role::Host, "роли в сессии: гость знает роль хоста");
        Check(game::PlayerInfo::Read(g1.PlayerInfo(g2.LocalId())).power.level == 20, "роли в сессии: гость знает силу другого гостя");
        g3.Join(address, "Помощник 3", Now(), helper.Write());
        Check(run(5, [&] { return g3.GetState() == Session::State::Idle; }) && g3.LastReject() == static_cast<uint8_t>(RejectReason::NoSlot),
            "роли в сессии: третий помощник — отказ «нет места»");
        Check(slotHost.joined == 2 && roleHost.Players().size() == 3, "роли в сессии: отказанный не стал игроком");
        game::PlayerInfo invader;
        invader.role = Role::Invader;
        g3.Join(address, "Захватчик", Now(), invader.Write());
        Check(run(5, [&] { return g3.Players().size() == 4; }), "роли в сессии: захватчик вошёл (ячейка 1)");
        g1.Leave();
        g2.Leave();
        g3.Leave();
        roleHost.Leave();
    }

    Node host("Хост", Port, 1), a("Гость A", Port, 2), b("Гость B", Port, 3);
    NetAddress hostAddress;
    NetAddress::Parse("127.0.0.1", Port, hostAddress);

    Check(host.session.Host("Хост", Now()), "хост открыт");
    Check(a.session.Join(hostAddress, "Гость A", Now()), "A подключается");
    Check(b.session.Join(hostAddress, "Гость B", Now()), "B подключается");
    Check(RunUntil({ &host, &a, &b }, 10, [&] {
        return a.session.Players().size() == 3 && b.session.Players().size() == 3 && host.session.Players().size() == 3;
    }), "все трое видят друг друга");
    Check(a.session.LocalId() != b.session.LocalId() && a.session.LocalId() != HostId, "у гостей разные id");

    // Надёжные сообщения доходят все и по порядку, несмотря на потери
    for (uint32_t i = 0; i < 200; i++)
    {
        ByteWriter w;
        w.U32(i);
        a.session.Send(HostId, MsgCounter, w, true);
    }
    ByteWriter announce;
    announce.Str("всем");
    host.session.Broadcast(MsgAnnounce, announce, true);
    Check(RunUntil({ &host, &a, &b }, 10, [&] { return host.counterNext == 200 && a.announces == 1 && b.announces == 1; }),
        "200 надёжных сообщений A → хост и рассылка хоста дошли");
    Check(host.counterErrors == 0, "порядок надёжных сообщений сохранён");

    // Выход: без потерь, чтобы Bye не терялся (иначе ждать таймаута)
    host.lossy.loss = a.lossy.loss = b.lossy.loss = 0;
    b.session.Leave();
    Check(RunUntil({ &host, &a }, 5, [&] { return host.left == 1 && a.left == 1; }), "выход B заметили хост и A");
    host.session.Leave();
    Check(RunUntil({ &a }, 5, [&] { return a.ended; }), "A узнал о завершении сессии хостом");

    // Гость вылетел без прощания и входит заново с того же адреса (в Steam адрес — SteamID): хост должен принять
    {
        Node again("Хост", Port + 20, 31);
        again.lossy.loss = 0;
        NetAddress address;
        NetAddress::Parse("127.0.0.1", Port + 20, address);
        UdpTransport socket(0);
        SharedTransport shared(socket);
        Session::Listener quiet;
        Check(again.session.Host("Хост", Now()), "повторный вход: хост открыт");
        auto run = [&](Session& guest, double seconds, auto cond) {
            double end = Now() + seconds;
            while (Now() < end)
            {
                again.session.Update(Now());
                guest.Update(Now());
                if (cond()) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        {
            Session first(shared, quiet);
            first.Join(address, "Гость", Now());
            Check(run(first, 5, [&] { return first.Players().size() == 2 && again.joined == 1; }), "повторный вход: первое подключение");
            for (uint32_t i = 0; i < 5; i++)
            {
                ByteWriter w;
                w.U32(i);
                first.Send(HostId, MsgCounter, w, true);
            }
            Check(run(first, 5, [&] { return again.counterNext == 5; }), "повторный вход: сообщения первого соединения дошли");
            shared.mute = true;  // «вылет»: прощание не уходит
        }
        shared.mute = false;
        Session second(shared, quiet);
        second.Join(address, "Гость", Now());
        Check(run(second, 5, [&] { return second.Players().size() == 2 && again.joined == 2; }), "повторный вход: второе подключение принято");
        Check(again.left == 1 && again.session.Players().size() == 2, "повторный вход: прежний гость убран, игроков двое");
        ByteWriter w;
        w.U32(5);
        second.Send(HostId, MsgCounter, w, true);
        Check(run(second, 5, [&] { return again.counterNext == 6; }) && again.counterErrors == 0, "повторный вход: сообщения нового соединения доходят");
        shared.mute = false;
        second.Leave();
        again.session.Leave();
    }

    // Пачки: сообщения одного тика уходят одним пакетом, порядок цел; сообщение предельного размера идёт отдельно
    {
        SimNode bundleHost(Port + 21, SimSettings{}, 41), bundleGuest(Port + 21, SimSettings{}, 42);
        NetAddress address;
        NetAddress::Parse("127.0.0.1", Port + 21, address);
        bundleHost.session.Host("Хост", Now());
        bundleGuest.session.Join(address, "Гость", Now());
        auto run = [&](double seconds, auto cond) {
            double end = Now() + seconds;
            while (Now() < end)
            {
                bundleHost.session.Update(Now());
                bundleGuest.session.Update(Now());
                if (cond()) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        Check(run(5, [&] { return bundleGuest.session.Players().size() == 2; }), "пачки: подключение");
        run(0.3, [] { return false; });  // рукопожатие и первый пинг позади
        int guestBefore = bundleGuest.transport.PacketsSent(), hostBefore = bundleHost.transport.PacketsSent();
        for (uint32_t i = 0; i < 100; i++)
        {
            ByteWriter w;
            w.U32(i);
            bundleGuest.session.Send(HostId, MsgCounter, w, i % 2 == 0);  // надёжные и ненадёжные вперемешку
        }
        bundleGuest.session.Flush();
        int burst = bundleGuest.transport.PacketsSent() - guestBefore;
        Check(run(3, [&] { return bundleHost.counterNext == 100; }) && bundleHost.counterErrors == 0, "пачки: 100 сообщений дошли по порядку");
        Check(burst == 1, "пачки: 100 коротких сообщений — один пакет");
        run(0.2, [] { return false; });
        int acks = bundleHost.transport.PacketsSent() - hostBefore;
        printf("       пачки: 100 сообщений — пакетов гостя %d, ответных пакетов хоста (50 подтверждений) %d\n", burst, acks);
        Check(acks <= 5, "пачки: подтверждения тоже идут пачкой");

        ByteWriter big;
        big.U32(100);
        std::vector<uint8_t> filler(MaxPacketSize - HeaderSize - 4, 0x5A);
        big.Raw(filler.data(), filler.size());
        ByteWriter small;
        small.U32(101);
        Check(bundleGuest.session.Send(HostId, MsgCounter, big, true), "пачки: сообщение предельного размера принято к отправке");
        bundleGuest.session.Send(HostId, MsgCounter, small, true);
        Check(run(3, [&] { return bundleHost.counterNext == 102; }) && bundleHost.counterErrors == 0, "пачки: предельное и следующее за ним дошли по порядку");
        bundleHost.session.Leave();
        bundleGuest.session.Leave();
    }

    // Обрыв, о котором сообщил транспорт (Steam): собеседник отключается, не дожидаясь 30 с, но только если сам молчит
    {
        UdpTransport hostSocket(Port + 22), guestSocket(0);
        ReportingTransport reporting(hostSocket);
        SharedTransport guestSide(guestSocket);
        LeftCounter counter;
        Session::Listener quiet;
        Session lostHost(reporting, counter), lostGuest(guestSide, quiet);
        NetAddress address;
        NetAddress::Parse("127.0.0.1", Port + 22, address);
        lostHost.Host("Хост", Now());
        lostGuest.Join(address, "Гость", Now());
        auto run = [&](double seconds, bool guestAlive, auto cond) {
            double end = Now() + seconds;
            while (Now() < end)
            {
                lostHost.Update(Now());
                if (guestAlive) lostGuest.Update(Now());
                if (cond()) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        Check(run(5, true, [&] { return lostHost.Players().size() == 2; }), "обрыв: подключение");
        NetAddress guestAddress = lostHost.Peers()[0].address;
        reporting.lost.push_back(guestAddress);
        run(0.5, true, [] { return false; });
        Check(counter.left == 0 && lostHost.Players().size() == 2, "обрыв: гость на связи — сообщению транспорта не верим");
        guestSide.mute = true;  // «вылет»
        run(5.5, false, [] { return false; });
        Check(counter.left == 0, "обрыв: 5 с тишины без сообщения транспорта — ещё ждём");
        reporting.lost.push_back(guestAddress);
        Check(run(1, false, [&] { return counter.left == 1; }) && lostHost.Players().size() == 1, "обрыв: тишина и сообщение транспорта — гость отключён");
        lostHost.Leave();
    }

    // Имитация сети сама по себе: два транспорта без сессии
    {
        NetAddress to;
        NetAddress::Parse("127.0.0.1", Port + 1, to);
        UdpTransport receiver(Port + 1);
        Check(receiver.Open(true), "имитация: приёмник открыт");
        auto arrived = [&](double seconds) {
            int count = 0;
            NetAddress from;
            std::vector<uint8_t> data;
            double end = Now() + seconds;
            while (Now() < end)
            {
                while (receiver.Receive(from, data)) count++;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return count;
        };
        const uint8_t byte = 1;

        SimSettings delayed;
        delayed.pingMs = 600;  // в одну сторону 300 мс
        SimTransport lag(std::make_unique<UdpTransport>(static_cast<uint16_t>(0)), delayed, 1);
        Check(lag.Open(false), "имитация: отправитель открыт");
        lag.SendTo(to, &byte, 1);
        Check(arrived(0.15) == 0, "имитация: раньше задержки пакет не приходит");
        NetAddress unused;
        std::vector<uint8_t> unusedData;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        lag.Receive(unused, unusedData);  // отложенное уходит при обращении к транспорту
        Check(arrived(0.05) == 1, "имитация: после задержки пакет приходит");
        lag.SendTo(to, &byte, 1);
        lag.Flush();
        Check(arrived(0.05) == 1, "имитация: Flush отправляет сразу");
        lag.SendTo(to, &byte, 1);
        lag.Close();
        Check(arrived(0.05) == 1, "имитация: закрытие не теряет отложенное");

        SimSettings dropAll;
        dropAll.lossPercent = 100;
        SimTransport allLost(std::make_unique<UdpTransport>(static_cast<uint16_t>(0)), dropAll, 2);
        allLost.Open(false);
        for (int i = 0; i < 50; i++) allLost.SendTo(to, &byte, 1);
        Check(arrived(0.05) == 0 && allLost.PacketsLost() == 50, "имитация: потеря 100% — ничего не приходит");
        allLost.Close();

        SimSettings dropSome;
        dropSome.lossPercent = 30;
        SimTransport someLost(std::make_unique<UdpTransport>(static_cast<uint16_t>(0)), dropSome, 3);
        someLost.Open(false);
        for (int i = 0; i < 200; i++) someLost.SendTo(to, &byte, 1);
        int got = arrived(0.05);
        Check(got >= 120 && got <= 160 && got + someLost.PacketsLost() == 200, "имитация: потеря 30% — приходит около 70%");
        someLost.Close();
        receiver.Close();
    }

    // Сессия при плохой сети; пакеты на 200 надёжных сообщений показывают цену повторов (значения для сравнения, не проверка)
    struct SimCase { const char* name; SimSettings sim; };
    const SimCase simCases[] = {
        { "пинг 30, потери 5%", { 30, 0, 5 } },
        { "пинг 100", { 100, 0, 0 } },
        { "пинг 400", { 400, 0, 0 } },
        { "пинг 100, потери 10%", { 100, 0, 10 } },
        { "пинг 200, разброс 100, потери 5%", { 200, 100, 5 } },
    };
    uint16_t simPort = Port + 2;
    for (const SimCase& simCase : simCases)
    {
        SimNode simHost(simPort, simCase.sim, 11), simGuest(simPort++, simCase.sim, 12);
        NetAddress simAddress;
        NetAddress::Parse("127.0.0.1", simPort - 1, simAddress);
        simHost.session.Host("Хост", Now());
        simGuest.session.Join(simAddress, "Гость", Now());
        auto run = [&](double seconds, auto cond) {
            double end = Now() + seconds;
            while (Now() < end)
            {
                simHost.session.Update(Now());
                simGuest.session.Update(Now());
                if (cond()) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        std::string title = simCase.name;
        Check(run(15, [&] { return simGuest.session.Players().size() == 2; }), (title + ": подключение").c_str());
        int sentBefore = simGuest.transport.PacketsSent();
        double started = Now();
        // Как в игре: сообщения идут потоком, 60 в секунду, а не разом
        int queued = 0;
        bool delivered = run(30, [&] {
            while (queued < 200 && queued < (Now() - started) * 60)
            {
                simHost.sentAt[queued] = Now();
                ByteWriter w;
                w.U32(queued++);
                simGuest.session.Send(HostId, MsgCounter, w, true);
            }
            auto peers = simGuest.session.Peers();
            return simHost.counterNext == 200 && !peers.empty() && peers[0].unacked == 0;
        });
        Check(delivered && simHost.counterErrors == 0, (title + ": 200 надёжных сообщений дошли по порядку").c_str());
        int packets = simGuest.transport.PacketsSent() - sentBefore;  // до паузы: в ней только пинги
        run(2.5, [] { return false; });  // RTT копится по пингу раз в секунду
        auto peers = simGuest.session.Peers();
        printf("       %s: пакетов гостя %d, RTT %.0f мс, задержка средняя %.0f мс, наибольшая %.0f мс\n", simCase.name, packets,
            peers.empty() ? 0.f : peers[0].rttMs, simHost.latencySum / 200 * 1000, simHost.latencyMax * 1000);
        // Пинг 400 больше прежней постоянной паузы 250 мс: все сообщения уходили дважды (408 пакетов)
        if (simCase.sim.pingMs == 400) Check(packets < 300, "пауза по RTT: при большом пинге сообщения не уходят дважды");
        simHost.session.Leave();
        simGuest.session.Leave();
    }

    // Собеседник завис: повторы редеют, после зависания всё доходит
    {
        SimNode stalledHost(simPort, SimSettings{}, 21), stalledGuest(simPort, SimSettings{}, 22);
        NetAddress address;
        NetAddress::Parse("127.0.0.1", simPort, address);
        stalledHost.session.Host("Хост", Now());
        stalledGuest.session.Join(address, "Гость", Now());
        auto run = [&](double seconds, bool hostAlive, auto cond) {
            double end = Now() + seconds;
            while (Now() < end)
            {
                if (hostAlive) stalledHost.session.Update(Now());
                stalledGuest.session.Update(Now());
                if (cond()) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        };
        Check(run(5, true, [&] { return stalledGuest.session.Players().size() == 2; }), "зависание: подключение");
        run(1, true, [] { return false; });  // чтобы был замер RTT
        for (uint32_t i = 0; i < 10; i++)
        {
            ByteWriter w;
            w.U32(i);
            stalledGuest.session.Send(HostId, MsgCounter, w, true);
        }
        int before = stalledGuest.transport.PacketsSent();
        run(3, false, [] { return false; });
        int resent = stalledGuest.transport.PacketsSent() - before;
        printf("       зависание 3 с: пакетов гостя %d (при постоянной паузе 250 мс было бы около 120)\n", resent);
        Check(resent <= 70, "зависание: повторы редеют");
        Check(run(5, true, [&] { return stalledHost.counterNext == 10; }) && stalledHost.counterErrors == 0, "зависание: после него всё дошло");
        stalledHost.session.Leave();
        stalledGuest.session.Leave();
    }

    printf(Failures ? "\nПРОВАЛЕНО: %d\n" : "\nВСЁ ПРОШЛО\n", Failures);
    return Failures ? 1 : 0;
}
