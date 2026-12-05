#include "SteamLobby.h"
#include <windows.h>
#include <charconv>
#pragma warning(push)
#pragma warning(disable : 4828)  // в заголовках Steamworks SDK встречаются байты не из UTF-8
#include <steam/steam_api.h>
#pragma warning(pop)
#include "../Log.h"

namespace net
{
    namespace
    {
        bool Available()
        {
            return GetModuleHandleW(L"steam_api64.dll") != nullptr && SteamUser() != nullptr && SteamMatchmaking() != nullptr;
        }

        // Своё лобби одного вида («sign», «world»): с 20.11 их может быть два сразу — мир открыт для вторжений, и знак лежит
        struct OwnSlot
        {
            std::string kind;
            uint64_t own = 0;
            bool creating = false;
            std::map<std::string, std::string> pendingData;  // данные для создаваемого лобби
            bool leaveWhenCreated = false;
            CCallResult<OwnSlot, LobbyCreated_t> createResult;

            void OnCreated(LobbyCreated_t* result, bool ioFailure)
            {
                creating = false;
                if (ioFailure || result->m_eResult != k_EResultOK)
                {
                    Log("Steam-лобби: %s не создалось (%d)", kind.c_str(), ioFailure ? -1 : static_cast<int>(result->m_eResult));
                    return;
                }
                own = result->m_ulSteamIDLobby;
                if (leaveWhenCreated)
                {
                    leaveWhenCreated = false;
                    SteamMatchmaking()->LeaveLobby(CSteamID(own));
                    own = 0;
                    return;
                }
                // GetLobbyOwner is available only to lobby members. Advertise the endpoint for searchers.
                pendingData["ownerSteamId"] = std::to_string(SteamLobby::LocalId());
                for (auto& [key, value] : pendingData) SteamMatchmaking()->SetLobbyData(CSteamID(own), key.c_str(), value.c_str());
                Log("Steam-лобби: создано %llu (%s)", static_cast<unsigned long long>(own), kind.c_str());
            }
        };

        // Состояние и обратные вызовы — один объект на процесс
        struct State
        {
            std::map<std::string, OwnSlot*> owns;  // не удаляются: обратные вызовы Steam держат указатель

            OwnSlot& Slot(const std::string& kind)
            {
                OwnSlot*& slot = owns[kind];
                if (!slot)
                {
                    slot = new OwnSlot();
                    slot->kind = kind;
                }
                return *slot;
            }

            bool searching = false;
            bool searchDone = false;
            std::vector<SteamLobby::Info> results;

            CCallResult<State, LobbyEnter_t> worldEntry;
            uint64_t worldOwner = 0;
            bool worldEntryDone = false;

            void OnWorldEntry(LobbyEnter_t* result, bool ioFailure)
            {
                worldEntryDone = true;
                worldOwner = 0;
                if (ioFailure || result->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess)
                {
                    Log("вторжение: Steam не впустил в лобби мира (код %d)", ioFailure ? -1 : int(result->m_EChatRoomEnterResponse));
                    return;
                }
                CSteamID lobby(result->m_ulSteamIDLobby);
                auto* mm = SteamMatchmaking();
                CSteamID host = mm->GetLobbyOwner(lobby);
                if (host.IsValid() && host.BIndividualAccount() && host != SteamUser()->GetSteamID() &&
                    std::string(mm->GetLobbyData(lobby, "kind")) == "world" && std::string(mm->GetLobbyData(lobby, "open")) == "1")
                    worldOwner = host.ConvertToUint64();
                Log("вторжение: вход в лобби мира, владелец %llu, адрес для входа %llu",
                    (unsigned long long)host.ConvertToUint64(), (unsigned long long)worldOwner);
                mm->LeaveLobby(lobby);
            }

            uint64_t joined = 0;
            uint64_t joining = 0;
            std::string joinKey, joinValue;

            CCallResult<State, LobbyMatchList_t> searchResult;
            CCallResult<State, LobbyEnter_t> enterResult;

            void OnSearch(LobbyMatchList_t* result, bool ioFailure)
            {
                searching = false;
                searchDone = true;
                results.clear();
                if (ioFailure) return;
                ISteamMatchmaking* mm = SteamMatchmaking();
                for (uint32 i = 0; i < result->m_nLobbiesMatching; i++)
                {
                    CSteamID id = mm->GetLobbyByIndex(static_cast<int>(i));
                    SteamLobby::Info info;
                    info.id = id.ConvertToUint64();
                    info.owner = mm->GetLobbyOwner(id).ConvertToUint64();
                    int count = mm->GetLobbyDataCount(id);
                    for (int k = 0; k < count; k++)
                    {
                        // Значение до 8 КБ (k_cubChatMetadataMax): во внешности знака — пути меша, слоёв, оружия
                        static char value[8192];
                        char key[64] = {};
                        value[0] = 0;
                        if (mm->GetLobbyDataByIndex(id, k, key, sizeof(key), value, sizeof(value))) info.data[key] = value;
                    }
                    if (!info.owner)
                    {
                        uint64_t owner = 0;
                        const std::string address = info.Get("ownerSteamId");
                        const char* end = address.data() + address.size();
                        auto parsed = std::from_chars(address.data(), end, owner);
                        CSteamID peer(owner);
                        if (parsed.ec == std::errc{} && parsed.ptr == end && peer.IsValid() && peer.BIndividualAccount())
                            info.owner = owner;
                    }
                    results.push_back(std::move(info));
                }
            }

            void OnEnter(LobbyEnter_t* result, bool ioFailure)
            {
                uint64_t lobby = joining;
                joining = 0;
                if (ioFailure || result->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess)
                {
                    Log("Steam-лобби: не удалось войти в %llu (%d)", static_cast<unsigned long long>(lobby),
                        ioFailure ? -1 : static_cast<int>(result->m_EChatRoomEnterResponse));
                    return;
                }
                joined = result->m_ulSteamIDLobby;
                SteamMatchmaking()->SetLobbyMemberData(CSteamID(joined), joinKey.c_str(), joinValue.c_str());
                Log("Steam-лобби: вошёл в %llu, записал %s", static_cast<unsigned long long>(joined), joinKey.c_str());
            }
        };

        State& S()
        {
            static State* state = new State();  // живёт до конца процесса: обратные вызовы Steam держат указатель
            return *state;
        }
    }

    void SteamLobby::Create(const std::string& kind, const std::map<std::string, std::string>& data, int maxMembers)
    {
        if (!Available()) return;
        OwnSlot& s = S().Slot(kind);
        if (s.own || s.creating)
        {
            for (auto& [key, value] : data) SetData(kind, key, value);
            s.pendingData = data;
            s.leaveWhenCreated = false;
            return;
        }
        s.pendingData = data;
        s.creating = true;
        s.leaveWhenCreated = false;
        SteamAPICall_t call = SteamMatchmaking()->CreateLobby(k_ELobbyTypePublic, maxMembers);
        s.createResult.Set(call, &s, &OwnSlot::OnCreated);
    }

    void SteamLobby::SetData(const std::string& kind, const std::string& key, const std::string& value)
    {
        OwnSlot& s = S().Slot(kind);
        s.pendingData[key] = value;
        if (Available() && s.own) SteamMatchmaking()->SetLobbyData(CSteamID(s.own), key.c_str(), value.c_str());
    }

    void SteamLobby::Leave(const std::string& kind)
    {
        OwnSlot& s = S().Slot(kind);
        if (s.creating) s.leaveWhenCreated = true;
        if (Available() && s.own)
        {
            SteamMatchmaking()->LeaveLobby(CSteamID(s.own));
            Log("Steam-лобби: своё %llu (%s) закрыто", static_cast<unsigned long long>(s.own), kind.c_str());
        }
        s.own = 0;
        s.pendingData.clear();
    }

    uint64_t SteamLobby::Own(const std::string& kind) { return S().Slot(kind).own; }
    bool SteamLobby::Busy(const std::string& kind) { return S().Slot(kind).creating; }

    std::vector<std::pair<uint64_t, std::string>> SteamLobby::MemberData(const std::string& kind, const std::string& key)
    {
        std::vector<std::pair<uint64_t, std::string>> out;
        OwnSlot& s = S().Slot(kind);
        if (!Available() || !s.own) return out;
        ISteamMatchmaking* mm = SteamMatchmaking();
        CSteamID lobby(s.own);
        int count = mm->GetNumLobbyMembers(lobby);
        for (int i = 0; i < count; i++)
        {
            CSteamID member = mm->GetLobbyMemberByIndex(lobby, i);
            const char* value = mm->GetLobbyMemberData(lobby, member, key.c_str());
            if (value && *value) out.emplace_back(member.ConvertToUint64(), value);
        }
        return out;
    }

    void SteamLobby::Search(const std::vector<std::pair<std::string, std::string>>& filters, int maxResults)
    {
        State& s = S();
        if (!Available() || s.searching) return;
        ISteamMatchmaking* mm = SteamMatchmaking();
        for (auto& [key, value] : filters) mm->AddRequestLobbyListStringFilter(key.c_str(), value.c_str(), k_ELobbyComparisonEqual);
        mm->AddRequestLobbyListDistanceFilter(k_ELobbyDistanceFilterWorldwide);
        mm->AddRequestLobbyListResultCountFilter(maxResults);
        s.searching = true;
        s.searchDone = false;
        s.searchResult.Set(mm->RequestLobbyList(), &s, &State::OnSearch);
    }

    bool SteamLobby::BeginWorldEntry(uint64_t lobby)
    {
        auto& s = S();
        if (!Available() || !lobby || s.worldEntry.IsActive()) return false;
        auto handle = SteamMatchmaking()->JoinLobby(CSteamID(lobby));
        if (handle == k_uAPICallInvalid) return false;
        s.worldEntryDone = false;
        s.worldEntry.Set(handle, &s, &State::OnWorldEntry);
        return true;
    }

    bool SteamLobby::PollWorldOwner(uint64_t& owner)
    {
        auto& s = S();
        if (!s.worldEntryDone) return false;
        s.worldEntryDone = false;
        owner = s.worldOwner;
        return true;
    }

    bool SteamLobby::Searching() { return S().searching; }

    bool SteamLobby::PollSearch(std::vector<Info>& list)
    {
        State& s = S();
        if (!s.searchDone) return false;
        s.searchDone = false;
        list = std::move(s.results);
        s.results.clear();
        return true;
    }

    void SteamLobby::Join(uint64_t lobby, const std::string& key, const std::string& value)
    {
        State& s = S();
        if (!Available() || s.joining) return;
        if (s.joined && s.joined != lobby) LeaveJoined();
        s.joinKey = key;
        s.joinValue = value;
        if (s.joined == lobby)
        {
            SteamMatchmaking()->SetLobbyMemberData(CSteamID(lobby), key.c_str(), value.c_str());
            return;
        }
        s.joining = lobby;
        s.enterResult.Set(SteamMatchmaking()->JoinLobby(CSteamID(lobby)), &s, &State::OnEnter);
    }

    uint64_t SteamLobby::Joined() { return S().joined; }

    void SteamLobby::LeaveJoined()
    {
        State& s = S();
        if (Available() && s.joined) SteamMatchmaking()->LeaveLobby(CSteamID(s.joined));
        s.joined = 0;
    }

    uint64_t SteamLobby::LocalId()
    {
        return Available() ? SteamUser()->GetSteamID().ConvertToUint64() : 0;
    }
}
