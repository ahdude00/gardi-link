#pragma once

#include "Bytes.h"

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

// Winsock ve POSIX soketlerinin ortak yanı. Hiçbir şey sınırsız beklemez.
namespace gardi {

struct Address {
    std::array<uint8_t, 16> ip{}; // IPv4 "::ffff:a.b.c.d" biçiminde
    uint32_t scope = 0;           // yerel IPv6 adresinin ağ kartı
    uint16_t port = 0;

    bool v4() const;
    std::string text() const; // "169.254.1.2" ya da "fe80::1%12", port olmadan
    static std::optional<Address> parse(const std::string& ip, uint16_t port);
    static Address v4(uint32_t hostOrder, uint16_t port);
    bool operator==(const Address& o) const { return ip == o.ip && scope == o.scope && port == o.port; }
};

struct Adapter { // açık bir ağ kartı
    uint32_t index = 0;
    std::string name;
    bool wired = false;   // Ethernet
    bool real = false;    // gerçek bir kart; VPN ve sanal makine kartları değil
    bool gateway = false; // başka ağlara çıkıyor
    bool managed = false; // adresini ya da DNS'ini bir ağdan almış
    bool v6 = false;
    std::vector<std::pair<uint32_t, int>> v4; // adres ve önek uzunluğu

    // Doğrudan kablo: ucunda bir ağ yok. Adresi kendi kendine verilmişse (169.254) kesin; elle verilmişse arkasında ağ izi
    // olmamalı. Emin olunmayan kart kablo sayılmaz: şirket ağına istenmeden soru gitmesin.
    bool cable() const;
};
std::vector<Adapter> adapters();

class Socket { // sahibi tek; başka iş parçacığından yalnızca stop() çağrılabilir
public:
    Socket() = default;
    explicit Socket(intptr_t h, bool four = false) : m_h(h), m_four(four) {}
    Socket(Socket&& o) noexcept : m_h(o.m_h.exchange(-1)), m_four(o.m_four) {}
    Socket& operator=(Socket&& o) noexcept;
    ~Socket() { close(); }

    bool valid() const { return m_h != -1; }
    intptr_t handle() const { return m_h; }
    void close();
    void stop(); // bekleyen okuma ve yazmayı bitirir, soketi kapatmaz

    // TCP
    static Socket connect(const Address& to, int timeoutMs, const std::atomic<bool>& cancel);
    static Socket listen(uint16_t port, uint16_t* actual); // hem IPv4 hem IPv6; port 0: boş bir port
    Socket accept(Address* from);
    bool waitReadable(int timeoutMs) const;      // kapanma ve hata da "okunabilir" sayılır
    int read(uint8_t* p, size_t n) const;         // 0: kapandı, -1: hata
    bool writeAll(const uint8_t* p, size_t n, int timeoutMs) const;
    void tune() const; // küçük mesajlar bekletilmesin

    // UDP. IPv4 ve IPv6 ayrı soketlerdedir: yayın (broadcast) çift yığınlı sokette her sistemde çalışmaz.
    static Socket udpListen(uint16_t port, bool four, uint16_t* actual);
    static Socket udpAsk(bool four); // bağlanmaz ve dinlemez: ilk gönderimde kendi portunu alır, yalnızca cevapları duyar
    void joinGroup(uint32_t adapter) const;
    bool sendTo(const Bytes& data, const Address& to) const;
    bool broadcast(const Bytes& data, const Adapter& on, uint16_t port) const; // karttaki herkese
    int receive(Bytes& data, Address* from) const;

private:
    std::atomic<intptr_t> m_h{-1};
    bool m_four = false;
};

} // namespace gardi
