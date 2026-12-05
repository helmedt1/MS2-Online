#include "UdpTransport.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include "../Log.h"

#pragma comment(lib, "ws2_32.lib")

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

namespace net
{
    namespace
    {
        bool WsaStarted = false;
    }

    bool UdpTransport::Open(bool host)
    {
        Close();
        if (!WsaStarted)
        {
            WSADATA wsa;
            if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            {
                Log("UDP: WSAStartup не удался");
                return false;
            }
            WsaStarted = true;
        }

        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET)
        {
            Log("UDP: не удалось создать сокет (%d)", WSAGetLastError());
            return false;
        }
        u_long nonBlocking = 1;
        ioctlsocket(s, FIONBIO, &nonBlocking);
        // Иначе ICMP «порт недоступен» от ушедшего собеседника приходит в recvfrom ошибкой WSAECONNRESET
        BOOL reportReset = FALSE;
        DWORD bytes = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &reportReset, sizeof(reportReset), nullptr, 0, &bytes, nullptr, nullptr);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(host ? hostPort : 0);  // гостю — любой свободный порт
        if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
        {
            Log("UDP: не удалось занять порт %u (%d)", host ? hostPort : 0, WSAGetLastError());
            closesocket(s);
            return false;
        }
        int len = sizeof(addr);
        getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
        Log("UDP: открыт порт %u", ntohs(addr.sin_port));
        sock = s;
        return true;
    }

    void UdpTransport::Close()
    {
        if (sock == INVALID_SOCKET) return;
        closesocket(sock);
        sock = INVALID_SOCKET;
    }

    bool UdpTransport::SendTo(const NetAddress& to, const uint8_t* data, size_t size)
    {
        if (sock == INVALID_SOCKET || to.kind != NetAddress::Kind::Ip) return false;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = to.ip;
        addr.sin_port = htons(to.port);
        return sendto(sock, reinterpret_cast<const char*>(data), static_cast<int>(size), 0,
            reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != SOCKET_ERROR;
    }

    bool UdpTransport::Receive(NetAddress& from, std::vector<uint8_t>& data)
    {
        if (sock == INVALID_SOCKET) return false;
        static char buffer[65536];  // одиночное сообщение бывает больше пакета (MaxMessageSize); вызов только из игрового потока
        for (;;)
        {
            sockaddr_in addr{};
            int len = sizeof(addr);
            int n = recvfrom(sock, buffer, sizeof(buffer), 0, reinterpret_cast<sockaddr*>(&addr), &len);
            if (n == SOCKET_ERROR)
            {
                int error = WSAGetLastError();
                if (error == WSAEMSGSIZE || error == WSAECONNRESET) continue;  // пропустить битый пакет
                return false;  // WSAEWOULDBLOCK — очередь пуста
            }
            from = NetAddress::FromIp(addr.sin_addr.s_addr, ntohs(addr.sin_port));
            data.assign(buffer, buffer + n);
            return true;
        }
    }
}
