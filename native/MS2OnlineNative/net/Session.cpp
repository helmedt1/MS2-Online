#include "Session.h"
#include <algorithm>
#include <cmath>
#include <random>
#include "../Log.h"

namespace net
{
    namespace
    {
        // Пауза до повтора надёжного сообщения: по замерам RTT, как RTO в TCP (и в FSDP у Elden Ring). Пока замеров нет — начальная
        constexpr double InitialResendDelay = 0.25;
        constexpr double MinResendDelay = 0.1;  // подтверждение идёт в тике игры: быстрее — лишние повторы из-за кадра
        constexpr double MaxResendDelay = 2.0;
        constexpr int FastResendAcks = 3;
        constexpr double PingInterval = 1.0;
        // Тишина дольше — собеседник пропал (вылет, обрыв связи). Пинги идут из игрового потока; загрузка мира его
        // не останавливает надолго (UE5 грузит асинхронно)
        // С запасом: игровой поток хоста может стоять десятки секунд (тест 05.11: 17 с, гость отключился на 10-й)
        constexpr double PeerTimeout = 30.0;
        constexpr double LostConfirmSilence = 5.0;  // обрыв от транспорта считается, если столько же молчит и сам собеседник
        constexpr double ConnectTimeout = 15.0;
        constexpr size_t MaxOutOfOrder = 256;
        constexpr size_t MaxUnacked = 1024;
        constexpr int MaxPacketsPerUpdate = 512;

        constexpr uint8_t T(MsgType type) { return static_cast<uint8_t>(type); }

        void WriteInfo(ByteWriter& w, const std::vector<uint8_t>& info)
        {
            size_t n = (std::min)(info.size(), MaxPlayerInfo);
            w.U16(static_cast<uint16_t>(n));
            w.Raw(info.data(), n);
        }

        // Сведений может не быть (старый формат) — тогда пусто
        std::vector<uint8_t> ReadInfo(ByteReader& r)
        {
            if (r.Remaining() < 2) return {};
            uint16_t n = r.U16();
            if (n > MaxPlayerInfo || n > r.Remaining()) return {};
            std::vector<uint8_t> info(n);
            r.Raw(info.data(), n);
            return info;
        }

        const std::vector<uint8_t> NoInfo;
    }

    Session::Session(Transport& transport, Listener& listener) : transport(transport), listener(listener) {}

    Session::~Session()
    {
        // Без обратных вызовов: слушатель к этому моменту может быть уже разрушен
        if (state == State::Idle) return;
        for (auto& peer : peers) SendBye(*peer);
        transport.Close();
    }

    bool Session::Host(const std::string& name, double time, const std::vector<uint8_t>& info)
    {
        Leave();
        now = time;
        if (!transport.Open(true)) return false;
        localName = name;
        localInfo = info;
        localId = HostId;
        state = State::Hosting;
        players = { { HostId, name } };
        infos = { { HostId, info } };
        lastReject = 0;
        Log("сессия: хост, транспорт %s, имя «%s»", transport.Name(), name.c_str());
        listener.OnSessionStarted(localId);
        return true;
    }

    bool Session::Join(const NetAddress& address, const std::string& name, double time, const std::vector<uint8_t>& info)
    {
        Leave();
        now = time;
        if (!transport.Open(false)) return false;
        localName = name;
        localInfo = info;
        localId = InvalidId;
        state = State::Connecting;
        connectStarted = time;
        players.clear();
        infos.clear();
        lastReject = 0;
        Peer& host = AddPeer(address, HostId, time);
        do connectionId = std::random_device{}(); while (connectionId == 0);
        ByteWriter hello;
        hello.Str(name);
        hello.U32(connectionId);
        WriteInfo(hello, info);
        SendPacket(host, T(MsgType::Hello), hello, true, time);
        Log("сессия: подключение к %s (транспорт %s)", address.ToString().c_str(), transport.Name());
        return true;
    }

    void Session::Leave(const char* reason)
    {
        if (state == State::Idle) return;
        if (inUpdate)
        {
            if (!pendingLeave) pendingLeave = reason;
            return;
        }
        for (auto& peer : peers) SendBye(*peer);
        peers.clear();
        players.clear();
        infos.clear();
        transport.Close();
        state = State::Idle;
        localId = InvalidId;
        pendingLeave = nullptr;
        Log("сессия: завершена — %s", reason);
        listener.OnSessionEnded(reason);
    }

    void Session::SendGoodbye()
    {
        if (state == State::Idle) return;
        for (auto& peer : peers) SendBye(*peer);
        transport.Flush();
        Log("сессия: игра закрывается — прощание отправлено");
    }

    void Session::Update(double time)
    {
        if (state == State::Idle) return;
        now = time;
        inUpdate = true;

        NetAddress from;
        std::vector<uint8_t> packet;
        for (int i = 0; i < MaxPacketsPerUpdate && transport.Receive(from, packet); i++)
            HandlePacket(from, packet, time);

        // Транспорт сообщил об обрыве (Steam ждёт около 10 с тишины). Верим, только если и сами давно ничего не слышали:
        // иначе это короткий сбой, и связь Steam восстановит сам (AutoRestartBrokenSession)
        NetAddress lost;
        while (transport.PollDisconnected(lost))
        {
            Peer* peer = FindPeer(lost);
            if (!peer || peer->dead || time - peer->lastHeard < LostConfirmSilence) continue;
            Log("сессия: связь с «%s» (id %d) оборвалась — отключаю", peer->name.c_str(), peer->id);
            peer->dead = true;
        }

        for (auto& p : peers)
        {
            Peer& peer = *p;
            if (peer.dead) continue;
            if (time - peer.lastHeard > PeerTimeout)
            {
                Log("сессия: «%s» (id %d) не отвечает — отключаю", peer.name.c_str(), peer.id);
                peer.dead = true;
                continue;
            }
            for (auto& pending : peer.unacked)
            {
                if (time - pending.lastSent < pending.resendDelay) continue;
                peer.outbox.push_back(pending.packet);
                pending.lastSent = time;
                pending.resent = true;
                // Собеседник завис или связь плохая — не заваливать его повторами
                pending.resendDelay = (std::min)(pending.resendDelay * 2, MaxResendDelay);
            }
            if (peer.joined && time - peer.lastPing >= PingInterval)
            {
                ByteWriter ping;
                ping.U32(TimeMs(time));
                SendPacket(peer, T(MsgType::Ping), ping, false, time);
                peer.lastPing = time;
            }
        }
        if (state == State::Connecting && time - connectStarted > ConnectTimeout && !pendingLeave)
            pendingLeave = "хост не отвечает";

        RemoveDeadPeers();
        for (auto& peer : peers) FlushPeer(*peer);
        inUpdate = false;
        if (pendingLeave) Leave(pendingLeave);
    }

    void Session::Flush()
    {
        if (state == State::Idle) return;
        for (auto& peer : peers)
            if (!peer->dead) FlushPeer(*peer);
    }

    // Всё накопленное для собеседника — как можно меньшим числом пакетов: подряд идущие сообщения складываются в пачку,
    // пока она меньше MaxPacketSize. Одно сообщение уходит как есть, без обёртки
    void Session::FlushPeer(Peer& peer)
    {
        auto& box = peer.outbox;
        for (size_t i = 0; i < box.size();)
        {
            size_t end = i, total = HeaderSize;
            while (end < box.size() && total + 2 + box[end].size() - PrefixSize <= MaxPacketSize)
                total += 2 + box[end++].size() - PrefixSize;
            if (end - i <= 1)
            {
                transport.SendTo(peer.address, box[i].data(), box[i].size());
                i++;
                continue;
            }
            ByteWriter w;
            WriteHeader(w, T(MsgType::Bundle), 0, 0);
            for (; i < end; i++)
            {
                w.U16(static_cast<uint16_t>(box[i].size() - PrefixSize));
                w.Raw(box[i].data() + PrefixSize, box[i].size() - PrefixSize);
            }
            transport.SendTo(peer.address, w.Data(), w.Size());
        }
        box.clear();
    }

    bool Session::Send(uint8_t toId, uint8_t type, const ByteWriter& payload, bool reliable)
    {
        Peer* peer = FindPeer(toId);
        return peer && peer->joined && SendPacket(*peer, type, payload, reliable, now);
    }

    void Session::Broadcast(uint8_t type, const ByteWriter& payload, bool reliable, uint8_t exceptId)
    {
        for (auto& peer : peers)
            if (peer->joined && !peer->dead && peer->id != exceptId)
                SendPacket(*peer, type, payload, reliable, now);
    }

    const std::vector<uint8_t>& Session::PlayerInfo(uint8_t id) const
    {
        auto it = infos.find(id);
        return it == infos.end() ? NoInfo : it->second;
    }

    std::vector<Session::PeerInfo> Session::Peers() const
    {
        std::vector<PeerInfo> result;
        for (auto& peer : peers)
            result.push_back({ peer->id, peer->name, peer->address, peer->rttMs, peer->unacked.size() });
        return result;
    }

    Session::Peer* Session::FindPeer(const NetAddress& address)
    {
        for (auto& peer : peers)
            if (peer->address == address) return peer.get();
        return nullptr;
    }

    Session::Peer* Session::FindPeer(uint8_t id)
    {
        for (auto& peer : peers)
            if (peer->id == id && !peer->dead) return peer.get();
        return nullptr;
    }

    Session::Peer& Session::AddPeer(const NetAddress& address, uint8_t id, double time)
    {
        auto peer = std::make_unique<Peer>();
        peer->address = address;
        peer->id = id;
        peer->lastHeard = time;
        peer->lastPing = time;
        peers.push_back(std::move(peer));
        return *peers.back();
    }

    int Session::FreeId() const
    {
        for (int id = 1; id < MaxPlayers; id++)
        {
            bool taken = false;
            for (auto& peer : peers) taken |= peer->id == id;  // и отключаемые: их id ещё не освобождён
            if (!taken) return id;
        }
        return -1;
    }

    void Session::HandlePacket(const NetAddress& from, const std::vector<uint8_t>& packet, double time)
    {
        ByteReader r(packet.data(), packet.size());
        PacketHeader h;
        if (!ReadHeader(r, h)) return;
        Peer* peer = FindPeer(from);

        // Отказ разбираем при любой версии: его формат (u8 причина, u8 версия хоста) не меняется
        if (h.type == T(MsgType::Reject))
        {
            if (!peer || state != State::Connecting || pendingLeave) return;
            auto reason = static_cast<RejectReason>(r.U8());
            uint8_t hostVersion = r.U8();
            lastReject = static_cast<uint8_t>(reason);
            if (reason == RejectReason::VersionMismatch)
                Log("сессия: версия протокола хоста %d, моя %d", hostVersion, ProtocolVersion);
            pendingLeave = RejectText(reason);
            return;
        }
        if (h.version != ProtocolVersion)
        {
            if (!peer && state == State::Hosting && h.type == T(MsgType::Hello))
            {
                Log("сессия: %s — другая версия протокола (%d), отказ", from.ToString().c_str(), h.version);
                ByteWriter reject;
                reject.U8(static_cast<uint8_t>(RejectReason::VersionMismatch));
                reject.U8(ProtocolVersion);
                SendUnconnected(from, T(MsgType::Reject), reject);
            }
            return;
        }

        // Гость вылетел без прощания и входит заново с того же адреса: его Hello с номером 0 выглядит повтором старого
        // и до OnHello не дошёл бы (гость ждал бы Welcome до тайм-аута). Другой номер соединения — прежнего собеседника
        // убираем, пакет не подтверждаем: повтор Hello придёт уже от незнакомца и создаст нового
        if (peer && peer->joined && !peer->dead && state == State::Hosting && h.type == T(MsgType::Hello) &&
            (h.flags & FlagReliable))
        {
            ByteReader peek = r;
            peek.Str();
            uint32_t id = peek.U32();
            if (peek.Ok() && id != peer->connectionId)
            {
                Log("сессия: «%s» (id %d) входит заново — прежнее соединение закрыто", peer->name.c_str(), peer->id);
                peer->dead = true;
                return;
            }
        }

        if (!peer)
        {
            // Незнакомцы могут только поздороваться с хостом
            if (state != State::Hosting || h.type != T(MsgType::Hello) || !(h.flags & FlagReliable)) return;
            int id = FreeId();
            if (id < 0)
            {
                ByteWriter reject;
                reject.U8(static_cast<uint8_t>(RejectReason::Full));
                reject.U8(ProtocolVersion);
                SendUnconnected(from, T(MsgType::Reject), reject);
                return;
            }
            peer = &AddPeer(from, static_cast<uint8_t>(id), time);
        }
        if (peer->dead) return;
        peer->lastHeard = time;

        if (h.type != T(MsgType::Bundle))
        {
            HandleMessage(peer, h, r, time);
            return;
        }
        while (r.Remaining() > 0 && !peer->dead)
        {
            uint16_t length = r.U16();
            if (!r.Ok() || length < HeaderSize - PrefixSize || length > r.Remaining()) return;  // битая пачка
            ByteReader entry(r.Rest(), length);
            r.Skip(length);
            PacketHeader eh;
            eh.version = h.version;
            eh.type = entry.U8();
            eh.flags = entry.U8();
            eh.seq = entry.U16();
            // Пачка в пачке и рукопожатие в пачке не бывают
            if (eh.type == T(MsgType::Bundle) || eh.type == T(MsgType::Hello) || eh.type == T(MsgType::Reject)) continue;
            HandleMessage(peer, eh, entry, time);
        }
    }

    void Session::HandleMessage(Peer* peer, const PacketHeader& h, ByteReader& r, double time)
    {
        if (!(h.flags & FlagReliable))
        {
            Deliver(*peer, h.type, r, time);
            return;
        }

        // Подтверждаем всегда, даже повтор: прошлое подтверждение могло потеряться
        ByteWriter ack;
        ack.U16(h.seq);
        SendPacket(*peer, T(MsgType::Ack), ack, false, time);

        if (h.seq == peer->nextRecvSeq)
        {
            peer->nextRecvSeq++;
            Deliver(*peer, h.type, r, time);
            // Пришедшие раньше времени, чья очередь настала
            for (auto it = peer->outOfOrder.find(peer->nextRecvSeq); it != peer->outOfOrder.end() && !peer->dead;
                 it = peer->outOfOrder.find(peer->nextRecvSeq))
            {
                std::vector<uint8_t> stored = std::move(it->second);
                peer->outOfOrder.erase(it);
                peer->nextRecvSeq++;
                ByteReader sr(stored.data() + 1, stored.size() - 1);
                Deliver(*peer, stored[0], sr, time);
            }
        }
        else if (SeqNewer(h.seq, peer->nextRecvSeq) && peer->outOfOrder.size() < MaxOutOfOrder)
        {
            std::vector<uint8_t> stored{ h.type };
            stored.insert(stored.end(), r.Rest(), r.Rest() + r.Remaining());
            peer->outOfOrder.emplace(h.seq, std::move(stored));
        }
        // Старый номер — повтор уже доставленного, только подтвердить
    }

    void Session::Deliver(Peer& peer, uint8_t type, ByteReader& payload, double time)
    {
        switch (static_cast<MsgType>(type))
        {
        case MsgType::Ack:
        {
            uint16_t seq = payload.U16();
            auto acked = std::find_if(peer.unacked.begin(), peer.unacked.end(), [&](const Pending& p) { return p.seq == seq; });
            if (acked == peer.unacked.end()) return;
            if (!acked->resent) AddRttSample(peer, static_cast<float>((time - acked->lastSent) * 1000.0));
            // Быстрый повтор: новые сообщения дошли, а более старое нет — скорее всего, оно потеряно. Сообщения доставляются
            // по порядку, и потерянное держит все следующие: ждать таймер дорого. Не чаще раза за RTT: подтверждения,
            // которые уже в пути, не говорят о судьбе последней отправки
            for (auto older = peer.unacked.begin(); older != acked; ++older)
            {
                if (++older->laterAcks < FastResendAcks || (time - older->lastSent) * 1000.0 < peer.rttMs) continue;
                peer.outbox.push_back(older->packet);
                older->lastSent = time;
                older->resent = true;
                older->laterAcks = 0;
            }
            peer.unacked.erase(acked);
            return;
        }
        case MsgType::Hello:
            if (state == State::Hosting) OnHello(peer, payload);
            return;
        case MsgType::Welcome:
        {
            if (state != State::Connecting || peer.id != HostId) return;
            localId = payload.U8();
            peer.name = payload.Str();
            peer.info = ReadInfo(payload);
            peer.joined = true;
            peer.lastPing = time - PingInterval;  // первый замер RTT — сразу: рукопожатие могло повторяться и замера не дало
            state = State::Connected;
            players[HostId] = peer.name;
            players[localId] = localName;
            infos[HostId] = peer.info;
            infos[localId] = localInfo;
            Log("сессия: подключён к «%s», мой id %d", peer.name.c_str(), localId);
            listener.OnSessionStarted(localId);
            listener.OnPlayerJoined(HostId, peer.name);
            return;
        }
        case MsgType::PlayerJoined:
        {
            if (state != State::Connected) return;
            uint8_t id = payload.U8();
            std::string name = payload.Str();
            players[id] = name;
            infos[id] = ReadInfo(payload);
            Log("сессия: в сессии «%s» (id %d)", name.c_str(), id);
            listener.OnPlayerJoined(id, name);
            return;
        }
        case MsgType::PlayerLeft:
        {
            if (state != State::Connected) return;
            uint8_t id = payload.U8();
            Log("сессия: вышел «%s» (id %d)", players[id].c_str(), id);
            players.erase(id);
            infos.erase(id);
            listener.OnPlayerLeft(id);
            return;
        }
        case MsgType::Ping:
        {
            ByteWriter pong;
            pong.U32(payload.U32());
            SendPacket(peer, T(MsgType::Pong), pong, false, time);
            return;
        }
        case MsgType::Pong:
        {
            AddRttSample(peer, static_cast<float>(TimeMs(time) - payload.U32()));
            return;
        }
        case MsgType::Bye:
            Log("сессия: «%s» (id %d) завершил сессию", peer.name.c_str(), peer.id);
            peer.dead = true;  // хост разошлёт PlayerLeft в RemoveDeadPeers
            if (state != State::Hosting && !pendingLeave) pendingLeave = "хост завершил сессию";
            return;
        default:
            if (type >= T(MsgType::GameFirst) && peer.joined && IsActive()) listener.OnMessage(peer.id, type, payload);
            return;
        }
    }

    void Session::OnHello(Peer& peer, ByteReader& payload)
    {
        std::string name = payload.Str();
        uint32_t id = payload.U32();
        std::vector<uint8_t> info = ReadInfo(payload);
        if (peer.joined || peer.dead) return;
        peer.connectionId = id;
        peer.name = name.empty() ? "Игрок " + std::to_string(peer.id) : name;
        peer.info = info;

        // Игровой уровень решает, есть ли место для роли гостя. Отказ — как «сессия заполнена»: собеседник не входил,
        // PlayerLeft не рассылается, id освободится в RemoveDeadPeers
        if (uint8_t reason = listener.OnJoinRequest(peer.id, info))
        {
            Log("сессия: «%s» (%s) — отказ: %s", peer.name.c_str(), peer.address.ToString().c_str(), RejectText(static_cast<RejectReason>(reason)));
            ByteWriter reject;
            reject.U8(reason);
            reject.U8(ProtocolVersion);
            SendUnconnected(peer.address, T(MsgType::Reject), reject);
            peer.dead = true;
            return;
        }

        peer.joined = true;
        peer.lastPing = now - PingInterval;  // первый замер RTT — сразу
        players[peer.id] = peer.name;
        infos[peer.id] = info;

        ByteWriter welcome;
        welcome.U8(peer.id);
        welcome.Str(localName);
        WriteInfo(welcome, localInfo);
        SendPacket(peer, T(MsgType::Welcome), welcome, true, now);
        // Новому — о тех, кто уже в сессии; остальным — о новом
        for (auto& other : peers)
        {
            if (other.get() == &peer || !other->joined || other->dead) continue;
            ByteWriter w;
            w.U8(other->id);
            w.Str(other->name);
            WriteInfo(w, other->info);
            SendPacket(peer, T(MsgType::PlayerJoined), w, true, now);
        }
        ByteWriter joined;
        joined.U8(peer.id);
        joined.Str(peer.name);
        WriteInfo(joined, info);
        Broadcast(T(MsgType::PlayerJoined), joined, true, peer.id);

        Log("сессия: подключился «%s» (%s), id %d", peer.name.c_str(), peer.address.ToString().c_str(), peer.id);
        listener.OnPlayerJoined(peer.id, peer.name);
    }

    void Session::RemoveDeadPeers()
    {
        for (auto it = peers.begin(); it != peers.end();)
        {
            if (!(*it)->dead)
            {
                ++it;
                continue;
            }
            uint8_t id = (*it)->id;
            bool wasJoined = (*it)->joined;
            it = peers.erase(it);
            if (state == State::Hosting)
            {
                if (!wasJoined) continue;
                players.erase(id);
                infos.erase(id);
                ByteWriter left;
                left.U8(id);
                Broadcast(T(MsgType::PlayerLeft), left, true);
                listener.OnPlayerLeft(id);
            }
            else if (!pendingLeave)
            {
                pendingLeave = "связь с хостом потеряна";
            }
        }
    }

    void Session::AddRttSample(Peer& peer, float sampleMs)
    {
        // Зависание игрового потока даёт замер в десятки секунд: он не про сеть и надолго испортил бы оценку
        sampleMs = (std::min)(sampleMs, static_cast<float>(MaxResendDelay * 1000.0));
        if (peer.rttMs == 0)
        {
            peer.rttMs = sampleMs;
            peer.rttVarMs = sampleMs / 2;
            return;
        }
        peer.rttVarMs = peer.rttVarMs * 0.75f + fabsf(peer.rttMs - sampleMs) * 0.25f;
        peer.rttMs = peer.rttMs * 0.875f + sampleMs * 0.125f;
    }

    double Session::ResendDelay(const Peer& peer)
    {
        if (peer.rttMs == 0) return InitialResendDelay;
        double delay = (peer.rttMs + 4 * peer.rttVarMs) / 1000.0;
        return (std::max)(MinResendDelay, (std::min)(delay, MaxResendDelay));
    }

    bool Session::SendPacket(Peer& peer, uint8_t type, const ByteWriter& payload, bool reliable, double time)
    {
        if (HeaderSize + payload.Size() > MaxMessageSize)
        {
            Log("сессия: сообщение типа %d слишком большое (%zu байт)", type, payload.Size());
            return false;
        }
        uint16_t seq = reliable ? peer.nextSendSeq++ : 0;
        ByteWriter w;
        WriteHeader(w, type, reliable ? FlagReliable : 0, seq);
        w.Raw(payload.Data(), payload.Size());
        if (reliable)
        {
            if (peer.unacked.size() >= MaxUnacked)
            {
                Log("сессия: «%s» не подтверждает сообщения — отключаю", peer.name.c_str());
                peer.dead = true;
                return false;
            }
            peer.unacked.push_back({ seq, std::vector<uint8_t>(w.Data(), w.Data() + w.Size()), time, ResendDelay(peer) });
        }
        // Рукопожатие и прощание — сразу и отдельным пакетом: Hello должен читаться хостом любой версии и незнакомцем,
        // Bye шлётся дважды на случай потери (в одной пачке потерялись бы оба)
        if (type == T(MsgType::Hello) || type == T(MsgType::Bye))
        {
            FlushPeer(peer);
            return transport.SendTo(peer.address, w.Data(), w.Size());
        }
        peer.outbox.emplace_back(w.Data(), w.Data() + w.Size());
        return true;
    }

    void Session::SendUnconnected(const NetAddress& to, uint8_t type, const ByteWriter& payload)
    {
        ByteWriter w;
        WriteHeader(w, type, 0, 0);
        w.Raw(payload.Data(), payload.Size());
        transport.SendTo(to, w.Data(), w.Size());
    }

    void Session::SendBye(Peer& peer)
    {
        // Без подтверждения: дважды на случай потери; не дошло — собеседник отключит по тишине
        ByteWriter empty;
        SendPacket(peer, T(MsgType::Bye), empty, false, now);
        SendPacket(peer, T(MsgType::Bye), empty, false, now);
    }
}
