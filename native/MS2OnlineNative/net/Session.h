#pragma once
// Сетевая сессия «звездой», как в Souls: хост (id 0) и до трёх гостей (1..3). Гости знают только хоста,
// игровые сообщения между гостями пересылает хост (решает игровой уровень).
// Поверх ненадёжного транспорта: рукопожатие, надёжная доставка по порядку (повтор до подтверждения),
// пинг и отключение по тишине. Однопоточная: всё вызывается из игрового потока, Update — каждый кадр.
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "Protocol.h"
#include "Transport.h"

namespace net
{
    class Session
    {
    public:
        enum class State { Idle, Hosting, Connecting, Connected };

        class Listener
        {
        public:
            virtual ~Listener() = default;
            // Хост: сразу после Host(); гость: после Welcome
            virtual void OnSessionStarted(uint8_t localId) {}
            virtual void OnSessionEnded(const char* reason) {}
            virtual void OnPlayerJoined(uint8_t id, const std::string& name) {}
            virtual void OnPlayerLeft(uint8_t id) {}
            // Игровое сообщение (тип >= GameFirst) от собеседника fromId (гостю всё приходит от хоста)
            virtual void OnMessage(uint8_t fromId, uint8_t type, ByteReader& payload) {}
            // Хост: гость поздоровался со сведениями info (роль, сила). 0 — принять, иначе причина отказа (RejectReason).
            // Зовётся до Welcome и до OnPlayerJoined; id уже выделен (при отказе освобождается)
            virtual uint8_t OnJoinRequest(uint8_t id, const std::vector<uint8_t>& info) { return 0; }
        };

        struct PeerInfo
        {
            uint8_t id;
            std::string name;
            NetAddress address;
            float rttMs;
            size_t unacked;
        };

        Session(Transport& transport, Listener& listener);
        ~Session();

        // info — сведения о себе для остальных (роль, сила; не длиннее MaxPlayerInfo), см. PlayerInfo
        bool Host(const std::string& localName, double now, const std::vector<uint8_t>& info = {});
        bool Join(const NetAddress& host, const std::string& localName, double now, const std::vector<uint8_t>& info = {});
        void Leave(const char* reason = "выход из сессии");
        // Только разослать прощание, без обратных вызовов и очистки (выход из игры)
        void SendGoodbye();
        void Update(double now);
        // Отправить накопленное за тик (сообщения одному собеседнику уходят одной пачкой). Update делает это сам в конце;
        // игра зовёт ещё раз после своего тика, чтобы отправленное в нём не ждало следующего
        void Flush();

        // Отправить собеседнику (гость шлёт только хосту, id 0)
        bool Send(uint8_t toId, uint8_t type, const ByteWriter& payload, bool reliable);
        // Всем подключённым собеседникам, кроме exceptId
        void Broadcast(uint8_t type, const ByteWriter& payload, bool reliable, uint8_t exceptId = InvalidId);

        State GetState() const { return state; }
        bool IsActive() const { return state == State::Hosting || state == State::Connected; }
        bool IsHost() const { return state == State::Hosting; }
        uint8_t LocalId() const { return localId; }
        // Все игроки сессии, включая себя: id → имя
        const std::map<uint8_t, std::string>& Players() const { return players; }
        // Сведения игрока из рукопожатия (пусто — нет или старый собеседник)
        const std::vector<uint8_t>& PlayerInfo(uint8_t id) const;
        std::vector<PeerInfo> Peers() const;
        // Гость: причина последнего отказа хоста (0 — отказа не было)
        uint8_t LastReject() const { return lastReject; }

    private:
        struct Pending
        {
            uint16_t seq;
            std::vector<uint8_t> packet;
            double lastSent;
            double resendDelay;   // с; удваивается при каждом повторе
            bool resent = false;  // подтверждение повторённого не годится для замера RTT: неясно, на какую отправку оно
            int laterAcks = 0;    // сколько более новых сообщений подтверждено с прошлой отправки (быстрый повтор)
        };

        struct Peer
        {
            NetAddress address;
            uint8_t id = InvalidId;
            std::string name;
            bool joined = false;      // хост: получен Hello; гость: получен Welcome
            bool dead = false;        // удалить в конце Update
            uint32_t connectionId = 0;  // хост: номер соединения из Hello гостя (см. Session::connectionId)
            std::vector<uint8_t> info;  // сведения игрока из Hello (хост) / Welcome (гость — о хосте)
            uint16_t nextSendSeq = 0;
            uint16_t nextRecvSeq = 0;
            std::deque<Pending> unacked;
            std::vector<std::vector<uint8_t>> outbox;  // готовые пакеты, ждут отправки пачкой (FlushPeer)
            std::map<uint16_t, std::vector<uint8_t>> outOfOrder;  // seq → тип + данные
            double lastHeard = 0;
            double lastPing = 0;
            float rttMs = 0;          // сглаженный RTT (SRTT), 0 — замеров ещё не было
            float rttVarMs = 0;       // разброс RTT (RTTVAR)
        };

        static void AddRttSample(Peer& peer, float sampleMs);
        static double ResendDelay(const Peer& peer);

        Peer* FindPeer(const NetAddress& address);
        Peer* FindPeer(uint8_t id);
        Peer& AddPeer(const NetAddress& address, uint8_t id, double now);
        int FreeId() const;

        void HandlePacket(const NetAddress& from, const std::vector<uint8_t>& packet, double now);
        void HandleMessage(Peer* peer, const PacketHeader& h, ByteReader& r, double now);
        void FlushPeer(Peer& peer);
        void Deliver(Peer& peer, uint8_t type, ByteReader& payload, double now);
        void OnHello(Peer& peer, ByteReader& payload);
        void RemoveDeadPeers();

        bool SendPacket(Peer& peer, uint8_t type, const ByteWriter& payload, bool reliable, double now);
        void SendUnconnected(const NetAddress& to, uint8_t type, const ByteWriter& payload);
        void SendBye(Peer& peer);
        uint32_t TimeMs(double now) const { return static_cast<uint32_t>(now * 1000.0); }

        Transport& transport;
        Listener& listener;
        State state = State::Idle;
        uint8_t localId = InvalidId;
        std::string localName;
        double now = 0;
        double connectStarted = 0;
        // Гость: случайный номер этого подключения, уходит в Hello. По нему хост отличает повтор Hello от нового входа
        // с того же адреса (гость вылетел без прощания и зашёл снова: в Steam адрес — тот же SteamID)
        uint32_t connectionId = 0;
        std::vector<std::unique_ptr<Peer>> peers;
        std::map<uint8_t, std::string> players;
        std::map<uint8_t, std::vector<uint8_t>> infos;  // id → сведения игрока (и свои)
        std::vector<uint8_t> localInfo;
        uint8_t lastReject = 0;
        bool inUpdate = false;
        const char* pendingLeave = nullptr;  // Leave во время Update откладывается до его конца
    };
}
