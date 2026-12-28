#include "Net.h"

#include <algorithm>
#include <chrono>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
using SockLen = int;
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using SOCKET = int;
using SockLen = socklen_t;
#endif

namespace gardi {
namespace {

#ifdef _WIN32
struct Winsock {
    Winsock()
    {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
    }
};
void ready() { static const Winsock w; } // program boyunca açık kalır
void closeHandle(SOCKET s) { closesocket(s); }
bool wouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
int pollOne(SOCKET s, short events, int ms)
{
    WSAPOLLFD f{s, events, 0};
    return WSAPoll(&f, 1, ms);
}
#else
void ready() {}
void closeHandle(SOCKET s) { ::close(s); }
bool wouldBlock() { return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS || errno == EINTR; }
int pollOne(SOCKET s, short events, int ms)
{
    pollfd f{s, events, 0};
    return ::poll(&f, 1, ms);
}
#endif

template <typename T>
bool option(SOCKET s, int level, int name, T value)
{
    return setsockopt(s, level, name, reinterpret_cast<const char*>(&value), sizeof value) == 0;
}

void nonBlocking(SOCKET s)
{
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
    fcntl(s, F_SETFD, FD_CLOEXEC);
#endif
}

// Dinleyen TCP soketi çift yığınlıdır: IPv4 adresleri IPv6 soketinde eşlenmiş biçimde gelir. IPv6 kapalıysa yalnızca IPv4.
SOCKET open(int type, bool four = false)
{
    ready();
    const SOCKET s = ::socket(four ? AF_INET : AF_INET6, type, 0);
    if (s == SOCKET(-1))
        return s;
#ifdef _WIN32
    SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
#endif
    if (!four)
        option(s, IPPROTO_IPV6, IPV6_V6ONLY, int(type == SOCK_DGRAM));
    nonBlocking(s);
    return s;
}

sockaddr_in6 native(const Address& a)
{
    sockaddr_in6 n{};
    n.sin6_family = AF_INET6;
    n.sin6_port = htons(a.port);
    n.sin6_scope_id = a.scope;
    std::memcpy(&n.sin6_addr, a.ip.data(), 16);
    return n;
}
Address from(const sockaddr_in6& n)
{
    Address a;
    std::memcpy(a.ip.data(), &n.sin6_addr, 16);
    a.port = ntohs(n.sin6_port);
    a.scope = a.v4() ? 0 : n.sin6_scope_id;
    return a;
}

sockaddr_in native4(const Address& a)
{
    sockaddr_in n{};
    n.sin_family = AF_INET;
    n.sin_port = htons(a.port);
    std::memcpy(&n.sin_addr, a.ip.data() + 12, 4);
    return n;
}

Address from(const sockaddr_storage& n)
{
    if (n.ss_family != AF_INET)
        return from(reinterpret_cast<const sockaddr_in6&>(n));
    const auto& four = reinterpret_cast<const sockaddr_in&>(n);
    return Address::v4(ntohl(four.sin_addr.s_addr), ntohs(four.sin_port));
}

bool bindTo(SOCKET s, bool four, uint16_t port)
{
    Address any;
    any.port = port;
    const sockaddr_in6 n = native(any);
    const sockaddr_in n4 = native4(any);
    return ::bind(s, four ? reinterpret_cast<const sockaddr*>(&n4) : reinterpret_cast<const sockaddr*>(&n), four ? sizeof n4 : sizeof n) == 0;
}

uint16_t boundPort(SOCKET s)
{
    sockaddr_storage n{};
    SockLen len = sizeof n;
    if (getsockname(s, reinterpret_cast<sockaddr*>(&n), &len) != 0)
        return 0;
    return ntohs(n.ss_family == AF_INET ? reinterpret_cast<sockaddr_in*>(&n)->sin_port : reinterpret_cast<sockaddr_in6*>(&n)->sin6_port);
}

// ff12::6761:7264:6c6b: yalnızca aynı kablodaki/ağdaki Gardi'lerin duyduğu grup
constexpr std::array<uint8_t, 16> kGroup = {0xff, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0x67, 0x61, 0x72, 0x64, 0x6c, 0x6b};

} // namespace

// ---------------------------------------------------------------- adres

bool Address::v4() const
{
    static constexpr uint8_t mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    return std::memcmp(ip.data(), mapped, 12) == 0;
}

Address Address::v4(uint32_t h, uint16_t port)
{
    Address a;
    a.ip[10] = a.ip[11] = 0xff;
    for (int i = 0; i < 4; ++i)
        a.ip[size_t(12 + i)] = uint8_t(h >> (24 - 8 * i));
    a.port = port;
    return a;
}

std::string Address::text() const
{
    if (v4())
        return std::to_string(ip[12]) + '.' + std::to_string(ip[13]) + '.' + std::to_string(ip[14]) + '.' + std::to_string(ip[15]);
    ready();
    char buf[64] = "";
    inet_ntop(AF_INET6, const_cast<uint8_t*>(ip.data()), buf, sizeof buf);
    return scope ? std::string(buf) + '%' + std::to_string(scope) : std::string(buf);
}

std::optional<Address> Address::parse(const std::string& ip, uint16_t port)
{
    ready();
    in_addr four;
    if (inet_pton(AF_INET, ip.c_str(), &four) == 1)
        return v4(ntohl(four.s_addr), port);
    Address a;
    a.port = port;
    std::string host = ip;
    if (const size_t at = ip.find('%'); at != std::string::npos) {
        host = ip.substr(0, at);
        const std::string scope = ip.substr(at + 1);
        if (scope.empty() || scope.size() > 9 || scope.find_first_not_of("0123456789") != std::string::npos)
            return std::nullopt;
        a.scope = uint32_t(std::stoul(scope));
    }
    in6_addr six;
    if (inet_pton(AF_INET6, host.c_str(), &six) != 1)
        return std::nullopt;
    std::memcpy(a.ip.data(), &six, 16);
    return a;
}

// ---------------------------------------------------------------- ağ kartları

bool Adapter::cable() const
{
    if (!wired || !real || gateway)
        return false;
    const bool alone = std::all_of(v4.begin(), v4.end(), [](const auto& a) { return a.first >> 16 == 0xa9fe; });
    return alone || !managed;
}

std::vector<Adapter> adapters()
{
    std::vector<Adapter> out;
#ifdef _WIN32
    ready();
    ULONG size = 32 * 1024;
    std::vector<uint8_t> buf;
    ULONG code = ERROR_BUFFER_OVERFLOW;
    constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_INCLUDE_GATEWAYS;
    for (int i = 0; i < 4 && code == ERROR_BUFFER_OVERFLOW; ++i) {
        buf.resize(size);
        code = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr, reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()), &size);
    }
    if (code != NO_ERROR)
        return out;
    for (auto* a = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data()); a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;
        Adapter n;
        n.index = a->IfIndex ? a->IfIndex : a->Ipv6IfIndex;
        n.wired = a->IfType == IF_TYPE_ETHERNET_CSMACD;
        n.gateway = a->FirstGatewayAddress != nullptr;
        n.managed = a->Dhcpv4Server.iSockaddrLength > 0;
        for (auto* d = a->FirstDnsServerAddress; d; d = d->Next) // Windows her karta hayalî IPv6 DNS adresleri yazar, onlar sayılmaz
            n.managed |= d->Address.lpSockaddr->sa_family == AF_INET;
        MIB_IF_ROW2 row{};
        row.InterfaceLuid = a->Luid;
        n.real = GetIfEntry2(&row) == NO_ERROR && row.InterfaceAndOperStatusFlags.HardwareInterface;
        const int len = WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            n.name.resize(size_t(len));
            WideCharToMultiByte(CP_UTF8, 0, a->FriendlyName, -1, n.name.data(), len, nullptr, nullptr);
            n.name.pop_back();
        }
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family == AF_INET)
                n.v4.emplace_back(ntohl(reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr.s_addr), int(u->OnLinkPrefixLength));
            else if (u->Address.lpSockaddr->sa_family == AF_INET6)
                n.v6 = true;
        }
        out.push_back(n);
    }
#else
    ifaddrs* all = nullptr;
    if (getifaddrs(&all) != 0)
        return out;
    for (const ifaddrs* a = all; a; a = a->ifa_next) {
        if (!a->ifa_addr || !(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK))
            continue;
        const uint32_t index = if_nametoindex(a->ifa_name);
        auto it = std::find_if(out.begin(), out.end(), [&](const Adapter& n) { return n.index == index; });
        if (it == out.end()) {
            Adapter n;
            n.index = index;
            n.name = a->ifa_name;
            n.wired = n.real = true;
            out.push_back(n);
            it = out.end() - 1;
        }
        if (a->ifa_addr->sa_family == AF_INET) {
            int prefix = 0;
            for (uint32_t m = a->ifa_netmask ? ntohl(reinterpret_cast<sockaddr_in*>(a->ifa_netmask)->sin_addr.s_addr) : 0; m & 0x80000000u; m <<= 1)
                ++prefix;
            it->v4.emplace_back(ntohl(reinterpret_cast<sockaddr_in*>(a->ifa_addr)->sin_addr.s_addr), prefix);
        } else if (a->ifa_addr->sa_family == AF_INET6) {
            it->v6 = true;
        }
    }
    freeifaddrs(all);
#endif
    return out;
}

// ---------------------------------------------------------------- Socket

Socket& Socket::operator=(Socket&& o) noexcept
{
    if (this != &o) {
        close();
        m_h = o.m_h.exchange(-1);
        m_four = o.m_four;
    }
    return *this;
}

void Socket::close()
{
    if (const intptr_t h = m_h.exchange(-1); h != -1)
        closeHandle(SOCKET(h));
}

void Socket::stop()
{
    if (const intptr_t h = m_h; h != -1)
#ifdef _WIN32
        ::shutdown(SOCKET(h), SD_BOTH);
#else
        ::shutdown(SOCKET(h), SHUT_RDWR);
#endif
}

Socket Socket::connect(const Address& to, int timeoutMs, const std::atomic<bool>& cancel)
{
    const bool four = to.v4();
    Socket s(intptr_t(open(SOCK_STREAM, four)), four);
    if (!s.valid())
        return s;
    const sockaddr_in6 n = native(to);
    const sockaddr_in n4 = native4(to);
    if (::connect(SOCKET(s.handle()), four ? reinterpret_cast<const sockaddr*>(&n4) : reinterpret_cast<const sockaddr*>(&n), four ? sizeof n4 : sizeof n) != 0 && !wouldBlock())
        return {};
    for (int waited = 0; waited < timeoutMs; waited += 100) {
        if (cancel)
            return {};
        if (pollOne(SOCKET(s.handle()), POLLOUT, 100) == 0)
            continue;
        int error = 0;
        SockLen len = sizeof error;
        if (getsockopt(SOCKET(s.handle()), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len) != 0 || error != 0)
            return {};
        s.tune();
        return s;
    }
    return {};
}

Socket Socket::listen(uint16_t port, uint16_t* actual)
{
    Socket s(intptr_t(open(SOCK_STREAM)));
    if (!s.valid())
        s = Socket(intptr_t(open(SOCK_STREAM, true)), true);
    if (!s.valid())
        return s;
#ifdef _WIN32
    option(SOCKET(s.handle()), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, int(1)); // başka bir program aynı kapıyı üstümüze açamasın
#else
    option(SOCKET(s.handle()), SOL_SOCKET, SO_REUSEADDR, int(1));
#endif
    if (!bindTo(SOCKET(s.handle()), s.m_four, port) || ::listen(SOCKET(s.handle()), 16) != 0)
        return {};
    if (actual)
        *actual = boundPort(SOCKET(s.handle()));
    return s;
}

Socket Socket::accept(Address* who)
{
    sockaddr_storage n{};
    SockLen len = sizeof n;
    const SOCKET h = ::accept(SOCKET(handle()), reinterpret_cast<sockaddr*>(&n), &len);
    if (h == SOCKET(-1))
        return {};
    nonBlocking(h);
#ifdef _WIN32
    SetHandleInformation(reinterpret_cast<HANDLE>(h), HANDLE_FLAG_INHERIT, 0);
#endif
    if (who)
        *who = from(n);
    Socket s{intptr_t(h)};
    s.tune();
    return s;
}

void Socket::tune() const { option(SOCKET(handle()), IPPROTO_TCP, TCP_NODELAY, int(1)); }

bool Socket::waitReadable(int timeoutMs) const { return valid() && pollOne(SOCKET(handle()), POLLIN, timeoutMs) != 0; }

int Socket::read(uint8_t* p, size_t n) const
{
    const auto got = ::recv(SOCKET(handle()), reinterpret_cast<char*>(p), int(std::min<size_t>(n, 1 << 30)), 0);
    if (got >= 0)
        return int(got);
    return wouldBlock() ? -2 : -1;
}

bool Socket::writeAll(const uint8_t* p, size_t n, int timeoutMs) const
{
#ifdef _WIN32
    constexpr int flags = 0;
#else
    constexpr int flags = MSG_NOSIGNAL;
#endif
    auto last = std::chrono::steady_clock::now();
    while (n > 0) {
        const auto sent = ::send(SOCKET(handle()), reinterpret_cast<const char*>(p), int(std::min<size_t>(n, 1 << 20)), flags);
        if (sent > 0) {
            p += sent;
            n -= size_t(sent);
            last = std::chrono::steady_clock::now();
            continue;
        }
        if (sent == 0 || !wouldBlock())
            return false;
        if (std::chrono::steady_clock::now() - last > std::chrono::milliseconds(timeoutMs))
            return false;
        const int state = pollOne(SOCKET(handle()), POLLOUT, 200);
        if (state < 0 && !wouldBlock())
            return false;
    }
    return true;
}

// ---------------------------------------------------------------- UDP

Socket Socket::udpListen(uint16_t port, bool four, uint16_t* actual)
{
    Socket s(intptr_t(open(SOCK_DGRAM, four)), four);
    if (!s.valid())
        return s;
#ifdef _WIN32
    option(SOCKET(s.handle()), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, int(1));
#endif
    if (!bindTo(SOCKET(s.handle()), four, port))
        return {};
    if (actual)
        *actual = boundPort(SOCKET(s.handle()));
    return s;
}

Socket Socket::udpAsk(bool four)
{
    Socket s(intptr_t(open(SOCK_DGRAM, four)), four);
    if (s.valid()) {
        if (four)
            option(SOCKET(s.handle()), SOL_SOCKET, SO_BROADCAST, int(1));
        else
            option(SOCKET(s.handle()), IPPROTO_IPV6, IPV6_MULTICAST_HOPS, int(1));
    }
    return s;
}

void Socket::joinGroup(uint32_t adapter) const
{
    ipv6_mreq m{};
    std::memcpy(&m.ipv6mr_multiaddr, kGroup.data(), 16);
    m.ipv6mr_interface = adapter;
    option(SOCKET(handle()), IPPROTO_IPV6, IPV6_JOIN_GROUP, m); // zaten üyeyse hata verir, önemi yok
}

bool Socket::sendTo(const Bytes& data, const Address& to) const
{
    const sockaddr_in6 n = native(to);
    const sockaddr_in n4 = native4(to);
    return ::sendto(SOCKET(handle()), reinterpret_cast<const char*>(data.data()), int(data.size()), 0, m_four ? reinterpret_cast<const sockaddr*>(&n4) : reinterpret_cast<const sockaddr*>(&n),
                    m_four ? sizeof n4 : sizeof n) == int(data.size());
}

bool Socket::broadcast(const Bytes& data, const Adapter& on, uint16_t port) const
{
    bool any = false;
    for (const auto& [ip, prefix] : on.v4)
        if (m_four && prefix > 0 && prefix < 31)
            any |= sendTo(data, Address::v4(ip | (0xffffffffu >> prefix), port));
    if (!m_four && on.v6) {
        Address group;
        group.ip = kGroup;
        group.scope = on.index;
        group.port = port;
        any |= sendTo(data, group);
    }
    return any;
}

int Socket::receive(Bytes& data, Address* who) const
{
    data.resize(2048);
    sockaddr_storage n{};
    SockLen len = sizeof n;
    const auto got = ::recvfrom(SOCKET(handle()), reinterpret_cast<char*>(data.data()), int(data.size()), 0, reinterpret_cast<sockaddr*>(&n), &len);
    data.resize(got > 0 ? size_t(got) : 0);
    if (who)
        *who = from(n);
    return int(got);
}

} // namespace gardi
