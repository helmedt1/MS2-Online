#pragma once
// Лобби Steam (ISteamMatchmaking) для знаков призыва и вторжений (0.1.7, этап 3). Своего сервера нет: знак помощника и открытый
// для вторжений мир хоста — публичные лобби Steam с данными (ключ → строка), поиск — по фильтрам Steam по всему миру.
//   Знак: владелец создаёт лобби kind=sign (место, мир, сила, имя). Хост находит его рядом, входит в лобби и пишет в данные
//   участника summon=<свой SteamID>; владелец видит это и сам подключается к хосту помощником.
//   Мир: хост создаёт лобби kind=world (сила мира, открыта ли ячейка захватчика); захватчик находит и подключается к владельцу.
// Обратные вызовы Steam приходят из SteamAPI_RunCallbacks игры. Только игровой поток.
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace net
{
    class SteamLobby
    {
    public:
        struct Info
        {
            uint64_t id = 0;
            uint64_t owner = 0;
            std::map<std::string, std::string> data;
            std::string Get(const std::string& key) const
            {
                auto it = data.find(key);
                return it == data.end() ? std::string() : it->second;
            }
        };

        // Свои лобби — по одному каждого вида («sign», «world»; с 20.11 оба сразу: знак лежит, а мир открыт для вторжений, как в
        // Dark Souls): создать с данными; пока создаётся — Own() = 0
        static void Create(const std::string& kind, const std::map<std::string, std::string>& data, int maxMembers);
        static void SetData(const std::string& kind, const std::string& key, const std::string& value);
        static void Leave(const std::string& kind);
        static uint64_t Own(const std::string& kind);
        static bool Busy(const std::string& kind);  // создаётся
        // Данные участников своего лобби по ключу: SteamID → значение (непустое)
        static std::vector<std::pair<uint64_t, std::string>> MemberData(const std::string& kind, const std::string& key);

        // Поиск: строковые фильтры «равно», по всему миру; ответ — PollSearch (true — готово, list — найденное)
        static void Search(const std::vector<std::pair<std::string, std::string>>& filters, int maxResults);
        static bool BeginWorldEntry(uint64_t lobby);
        static bool PollWorldOwner(uint64_t& owner);
        static bool Searching();
        static bool PollSearch(std::vector<Info>& list);

        // Войти в чужое лобби и записать свои данные участника (хост призывает знак); выйти
        static void Join(uint64_t lobby, const std::string& key, const std::string& value);
        static uint64_t Joined();
        static void LeaveJoined();

        static uint64_t LocalId();
    };
}
