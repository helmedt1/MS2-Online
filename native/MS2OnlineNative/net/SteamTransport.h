#pragma once
// Steam P2P через ISteamNetworkingMessages (NAT и ретрансляция — силами Steam). Steam уже запущен игрой
// (steam_api64.dll v1.65 в процессе), мы только пользуемся интерфейсами. Обратные вызовы Steam приходят из
// SteamAPI_RunCallbacks, который вызывает игра (OnlineSubsystemSteam).
#include <deque>
#include <memory>
#include <set>
#include "Transport.h"

namespace net
{
    class SteamTransport : public Transport
    {
    public:
        SteamTransport();
        ~SteamTransport() override;

        static bool IsAvailable();
        static uint64_t LocalSteamId();
        static std::string PersonaName();  // имя в Steam (и без открытого транспорта — знаки вне сессии)

        // Поиск хоста без адреса: хост пишет в rich presence Steam ключ PresenceKey (пусто — убрать), гость ищет его
        // у друзей, которые сейчас в этой же игре. Rich presence друзей в той же игре Steam присылает сам;
        // RequestPresence — запросить заново (ответ приходит за секунду-другую)
        static constexpr const char* PresenceKey = "ms2online";
        static void SetPresence(const std::string& value);
        struct FriendHost
        {
            uint64_t id = 0;
            std::string name;
            std::string presence;
        };
        static std::vector<FriendHost> FriendHosts(bool requestPresence);

        // Кнопка Steam «Присоединиться к игре» / приглашение из оверлея: хост пишет rich presence connect = "+ms2join <SteamID>",
        // нажатие у друга приходит событием GameRichPresenceJoinRequested_t (игра запущена) или строкой в командной строке (запуск из Steam)
        static void SetConnect(const std::string& value);
        static void StartJoinListener();  // слушатель событий нажатия; можно звать много раз
        static bool PollJoinRequest(uint64_t& host);  // было нажатие — SteamID хоста
        static uint64_t ParseJoin(const char* text);  // "+ms2join 7656…" → SteamID, 0 — нет

        bool Open(bool host) override;
        void Close() override;
        bool SendTo(const NetAddress& to, const uint8_t* data, size_t size) override;
        bool Receive(NetAddress& from, std::vector<uint8_t>& data) override;
        bool PollDisconnected(NetAddress& who) override;
        const char* Name() const override { return "Steam"; }
        std::string LocalName() const override;

    private:
        struct Callbacks;
        friend struct Callbacks;

        std::unique_ptr<Callbacks> callbacks;
        bool open = false;
        bool hosting = false;
        std::set<uint64_t> contacted;  // с кем открывали сессию — закрыть при выходе
        std::deque<std::pair<NetAddress, std::vector<uint8_t>>> inbox;
        std::deque<NetAddress> failed;  // сессии Steam, которые оборвались (OnSessionFailed), — забирает Session
    };
}
