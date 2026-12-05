#include "SteamTransport.h"
#include <windows.h>
#pragma warning(push)
#pragma warning(disable : 4828)  // в заголовках Steamworks SDK встречаются байты не из UTF-8
#include <steam/steam_api.h>
#include <steam/isteamnetworkingmessages.h>
#include <steam/isteamnetworkingutils.h>
#pragma warning(pop)
#include "../Log.h"

// steam_api64.dll грузится отложенно (/DELAYLOAD): DLL мода не должна падать при загрузке, если Steam нет.
// Перед любым вызовом Steam проверяем, что игра уже загрузила steam_api64.dll.

namespace net
{
    namespace
    {
        constexpr int Channel = 0;
    }

    struct SteamTransport::Callbacks
    {
        explicit Callbacks(SteamTransport& owner) : owner(owner) {}

        SteamTransport& owner;

        // Первое сообщение от нового собеседника — запрос сессии; без Accept сообщения не доставляются
        STEAM_CALLBACK(Callbacks, OnSessionRequest, SteamNetworkingMessagesSessionRequest_t);
        STEAM_CALLBACK(Callbacks, OnSessionFailed, SteamNetworkingMessagesSessionFailed_t);
    };

    void SteamTransport::Callbacks::OnSessionRequest(SteamNetworkingMessagesSessionRequest_t* request)
    {
        uint64_t id = request->m_identityRemote.GetSteamID64();
        // Гость принимает только тех, кому писал сам (хоста); хост — всех, отбор делает Session
        if (owner.hosting || owner.contacted.count(id))
        {
            SteamNetworkingMessages()->AcceptSessionWithUser(request->m_identityRemote);
            owner.contacted.insert(id);
            Log("Steam: принят запрос сессии от %llu", static_cast<unsigned long long>(id));
        }
        else
        {
            Log("Steam: отклонён запрос сессии от %llu", static_cast<unsigned long long>(id));
        }
    }

    void SteamTransport::Callbacks::OnSessionFailed(SteamNetworkingMessagesSessionFailed_t* failed)
    {
        Log("Steam: сессия с %llu оборвалась: %s",
            static_cast<unsigned long long>(failed->m_info.m_identityRemote.GetSteamID64()), failed->m_info.m_szEndDebug);
        if (owner.failed.size() < 64) owner.failed.push_back(NetAddress::FromSteam(failed->m_info.m_identityRemote.GetSteamID64()));
    }

    bool SteamTransport::PollDisconnected(NetAddress& who)
    {
        if (failed.empty()) return false;
        who = failed.front();
        failed.pop_front();
        return true;
    }

    SteamTransport::SteamTransport() = default;

    SteamTransport::~SteamTransport()
    {
        Close();
    }

    bool SteamTransport::IsAvailable()
    {
        return GetModuleHandleW(L"steam_api64.dll") != nullptr && SteamUser() != nullptr &&
            SteamNetworkingMessages() != nullptr;
    }

    uint64_t SteamTransport::LocalSteamId()
    {
        return IsAvailable() ? SteamUser()->GetSteamID().ConvertToUint64() : 0;
    }

    void SteamTransport::SetPresence(const std::string& value)
    {
        if (!IsAvailable() || !SteamFriends()) return;
        SteamFriends()->SetRichPresence(PresenceKey, value.empty() ? nullptr : value.c_str());
    }

    std::vector<SteamTransport::FriendHost> SteamTransport::FriendHosts(bool requestPresence)
    {
        std::vector<FriendHost> hosts;
        if (!IsAvailable() || !SteamFriends() || !SteamUtils()) return hosts;
        ISteamFriends* friends = SteamFriends();
        const uint32 appId = SteamUtils()->GetAppID();
        const int count = friends->GetFriendCount(k_EFriendFlagImmediate);
        for (int i = 0; i < count; i++)
        {
            CSteamID id = friends->GetFriendByIndex(i, k_EFriendFlagImmediate);
            FriendGameInfo_t game{};
            if (!friends->GetFriendGamePlayed(id, &game) || game.m_gameID.AppID() != appId) continue;
            const char* presence = friends->GetFriendRichPresence(id, PresenceKey);
            if (presence && *presence)
                hosts.push_back({ id.ConvertToUint64(), friends->GetFriendPersonaName(id), presence });
            else if (requestPresence)
                friends->RequestFriendRichPresence(id);
        }
        return hosts;
    }

    namespace
    {
        constexpr const char* JoinPrefix = "+ms2join";

        struct JoinListener
        {
            STEAM_CALLBACK(JoinListener, OnJoinRequested, GameRichPresenceJoinRequested_t);
            uint64_t pending = 0;
        };
        JoinListener* joinListener = nullptr;  // живёт до конца процесса

        void JoinListener::OnJoinRequested(GameRichPresenceJoinRequested_t* request)
        {
            uint64_t host = SteamTransport::ParseJoin(request->m_rgchConnect);
            Log("Steam: нажато «Присоединиться» у %llu (%s)", static_cast<unsigned long long>(request->m_steamIDFriend.ConvertToUint64()),
                host ? "мой мод" : request->m_rgchConnect);
            if (host) pending = host;
        }
    }

    uint64_t SteamTransport::ParseJoin(const char* text)
    {
        const char* found = text ? strstr(text, JoinPrefix) : nullptr;
        if (!found) return 0;
        found += strlen(JoinPrefix);
        while (*found == ' ' || *found == '"' || *found == '=') found++;
        uint64_t id = _strtoui64(found, nullptr, 10);
        return id > 0x0110000100000000ull ? id : 0;  // SteamID64 обычного аккаунта
    }

    void SteamTransport::SetConnect(const std::string& value)
    {
        if (!IsAvailable() || !SteamFriends()) return;
        SteamFriends()->SetRichPresence("connect", value.empty() ? nullptr : value.c_str());
    }

    void SteamTransport::StartJoinListener()
    {
        if (joinListener || !IsAvailable()) return;
        joinListener = new JoinListener();
        Log("Steam: жду нажатия «Присоединиться» у друзей");
    }

    bool SteamTransport::PollJoinRequest(uint64_t& host)
    {
        if (!joinListener || !joinListener->pending) return false;
        host = joinListener->pending;
        joinListener->pending = 0;
        return true;
    }

    std::string SteamTransport::LocalName() const
    {
        return PersonaName();
    }

    std::string SteamTransport::PersonaName()
    {
        return IsAvailable() && SteamFriends() ? SteamFriends()->GetPersonaName() : "";
    }

    bool SteamTransport::Open(bool host)
    {
        Close();
        if (!IsAvailable())
        {
            Log("Steam: недоступен (steam_api64.dll не загружена или Steam не инициализирован игрой)");
            return false;
        }
        // Заранее поднять доступ к ретрансляторам Steam — первое соединение будет быстрее
        SteamNetworkingUtils()->InitRelayNetworkAccess();
        callbacks = std::make_unique<Callbacks>(*this);
        hosting = host;
        open = true;
        Log("Steam: открыт, мой адрес steam:%llu", static_cast<unsigned long long>(LocalSteamId()));
        return true;
    }

    void SteamTransport::Close()
    {
        if (!open) return;
        for (uint64_t id : contacted)
        {
            SteamNetworkingIdentity identity;
            identity.SetSteamID64(id);
            SteamNetworkingMessages()->CloseSessionWithUser(identity);
        }
        contacted.clear();
        inbox.clear();
        failed.clear();
        callbacks.reset();
        open = false;
    }

    bool SteamTransport::SendTo(const NetAddress& to, const uint8_t* data, size_t size)
    {
        if (!open || to.kind != NetAddress::Kind::Steam || !SteamNetworkingMessages()) return false;  // Steam выключен
        SteamNetworkingIdentity identity;
        identity.SetSteamID64(to.steamId);
        contacted.insert(to.steamId);
        // Ненадёжно: повторы делает Session. Пока сессия устанавливается, Steam держит сообщения в очереди
        EResult result = SteamNetworkingMessages()->SendMessageToUser(identity, data, static_cast<uint32>(size),
            k_nSteamNetworkingSend_Unreliable | k_nSteamNetworkingSend_AutoRestartBrokenSession, Channel);
        return result == k_EResultOK;
    }

    bool SteamTransport::Receive(NetAddress& from, std::vector<uint8_t>& data)
    {
        if (!open) return false;
        if (inbox.empty())
        {
            SteamNetworkingMessage_t* messages[32];
            int count = SteamNetworkingMessages()->ReceiveMessagesOnChannel(Channel, messages, 32);
            for (int i = 0; i < count; i++)
            {
                auto* bytes = static_cast<const uint8_t*>(messages[i]->m_pData);
                inbox.emplace_back(NetAddress::FromSteam(messages[i]->m_identityPeer.GetSteamID64()),
                    std::vector<uint8_t>(bytes, bytes + messages[i]->m_cbSize));
                messages[i]->Release();
            }
        }
        if (inbox.empty()) return false;
        from = inbox.front().first;
        data = std::move(inbox.front().second);
        inbox.pop_front();
        return true;
    }
}
