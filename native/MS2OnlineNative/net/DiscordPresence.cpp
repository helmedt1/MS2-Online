#include "DiscordPresence.h"
#include <windows.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include "../Log.h"

namespace net::discord
{
    namespace
    {
        constexpr const char* ModPage = "https://www.nexusmods.com/mortalshell2/mods/617";
        constexpr const char* DiscordInvite = "https://discord.gg/7s3sEGCMpE";

        std::mutex Mutex;
        Activity Wanted;
        bool WantedValid = false;
        std::string AppId;
        std::atomic<bool> Running{ false }, Stopping{ false };
        std::thread Worker;

        std::string Escape(const std::string& text)
        {
            std::string out;
            for (char c : text)
            {
                if (c == '"' || c == '\\') out += '\\';
                if (static_cast<unsigned char>(c) < 0x20) continue;
                out += c;
            }
            return out;
        }

        bool WriteFrame(HANDLE pipe, uint32_t opcode, const std::string& json)
        {
            std::vector<char> buf(8 + json.size());
            uint32_t len = static_cast<uint32_t>(json.size());
            memcpy(buf.data(), &opcode, 4);
            memcpy(buf.data() + 4, &len, 4);
            memcpy(buf.data() + 8, json.data(), json.size());
            DWORD written = 0;
            return WriteFile(pipe, buf.data(), static_cast<DWORD>(buf.size()), &written, nullptr) && written == buf.size();
        }

        // Прочитать всё, что Discord успел прислать (ответы на команды): иначе канал переполнится. false — канал закрыт
        bool Drain(HANDLE pipe)
        {
            for (;;)
            {
                DWORD available = 0;
                if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) return false;
                if (available == 0) return true;
                std::vector<char> buf(available);
                DWORD read = 0;
                if (!ReadFile(pipe, buf.data(), available, &read, nullptr)) return false;
            }
        }

        HANDLE Connect()
        {
            for (int i = 0; i < 10; i++)
            {
                std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
                HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (pipe == INVALID_HANDLE_VALUE) continue;
                if (WriteFrame(pipe, 0, "{\"v\":1,\"client_id\":\"" + AppId + "\"}"))
                {
                    Sleep(300);
                    if (Drain(pipe)) return pipe;
                }
                CloseHandle(pipe);
            }
            return INVALID_HANDLE_VALUE;
        }

        std::string ActivityJson(const Activity& a, bool clear)
        {
            static int nonce = 0;
            std::string json = "{\"cmd\":\"SET_ACTIVITY\",\"nonce\":\"" + std::to_string(++nonce) + "\",\"args\":{\"pid\":" +
                std::to_string(GetCurrentProcessId());
            if (clear) return json + "}}";
            json += ",\"activity\":{\"details\":\"" + Escape(a.details) + "\"";
            if (!a.state.empty()) json += ",\"state\":\"" + Escape(a.state) + "\"";
            if (a.startUnix > 0) json += ",\"timestamps\":{\"start\":" + std::to_string(a.startUnix) + "}";
            if (a.partySize > 0 && a.partyMax > 0)
                json += ",\"party\":{\"id\":\"ms2online\",\"size\":[" + std::to_string(a.partySize) + "," + std::to_string(a.partyMax) + "]}";
            json += ",\"assets\":{\"large_image\":\"logo\",\"large_text\":\"" + Escape(a.largeText) + "\"}";
            json += ",\"buttons\":[{\"label\":\"" + Escape(a.modButton) + "\",\"url\":\"" + std::string(ModPage) +
                "\"},{\"label\":\"" + Escape(a.discordButton) + "\",\"url\":\"" + std::string(DiscordInvite) + "\"}]";
            return json + "}}}";
        }

        bool Same(const Activity& a, const Activity& b)
        {
            return a.details == b.details && a.state == b.state && a.startUnix == b.startUnix && a.partySize == b.partySize &&
                a.partyMax == b.partyMax && a.largeText == b.largeText && a.modButton == b.modButton && a.discordButton == b.discordButton;
        }

        void Run()
        {
            HANDLE pipe = INVALID_HANDLE_VALUE;
            Activity sent;
            bool haveSent = false;
            ULONGLONG lastTry = 0;
            bool loggedConnect = false;
            while (!Stopping)
            {
                if (pipe == INVALID_HANDLE_VALUE)
                {
                    ULONGLONG nowMs = GetTickCount64();
                    if (lastTry == 0 || nowMs - lastTry >= 30000)
                    {
                        lastTry = nowMs;
                        pipe = Connect();
                        haveSent = false;
                        if (pipe != INVALID_HANDLE_VALUE && !loggedConnect)
                        {
                            loggedConnect = true;
                            Log("Discord: статус в профиле подключён");
                        }
                    }
                }
                if (pipe != INVALID_HANDLE_VALUE)
                {
                    Activity wanted;
                    bool valid;
                    {
                        std::lock_guard lock(Mutex);
                        wanted = Wanted;
                        valid = WantedValid;
                    }
                    bool ok = Drain(pipe);
                    if (ok && valid && (!haveSent || !Same(wanted, sent)))
                    {
                        ok = WriteFrame(pipe, 1, ActivityJson(wanted, false));
                        sent = wanted;
                        haveSent = ok;
                    }
                    if (!ok)
                    {
                        CloseHandle(pipe);  // Discord закрыли — переподключимся позже
                        pipe = INVALID_HANDLE_VALUE;
                    }
                }
                for (int i = 0; i < 20 && !Stopping; i++) Sleep(100);
            }
            if (pipe != INVALID_HANDLE_VALUE)
            {
                WriteFrame(pipe, 1, ActivityJson({}, true));
                Sleep(100);
                CloseHandle(pipe);
            }
        }
    }

    void Start(const std::string& applicationId)
    {
        if (Running.exchange(true) || applicationId.empty()) return;
        AppId = applicationId;
        Worker = std::thread(Run);
        Worker.detach();
    }

    void Set(const Activity& activity)
    {
        std::lock_guard lock(Mutex);
        Wanted = activity;
        WantedValid = true;
    }

    void Stop()
    {
        Stopping = true;
    }
}
