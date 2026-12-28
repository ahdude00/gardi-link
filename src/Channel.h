#pragma once

#include "Net.h"
#include "Noise.h"
#include "Protocol.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace gardi {

enum class Failure {
    None,
    Unreachable,   // cevap yok ya da bağlantı kesildi
    OtherVersion,  // iki tarafın sürümü anlaşamıyor
    PairingClosed, // karşıda eşleşme ekranı açık değil
    WrongCode,
    WrongPeer,     // orada başka bir bilgisayar var
    NotPaired,     // karşı taraf bizi tanımıyor
    Busy,
    Left,          // karşı taraf kapandı
    Elsewhere,     // aynı kimlikle başka bir program bağlandı
    NotSaved,      // eşleşme diske yazılamadı
};
const char* text(Failure f); // kullanıcıya söylenecek hâli

// El sıkışması bitmiş, şifreli bağlantı. Yazma ve okuma kendi iş parçacıklarında: okuyan hiçbir zaman yazmayı beklemez,
// iki taraf aynı anda dosya gönderirken birbirini kilitlemez.
class Channel {
public:
    struct Opened {
        std::unique_ptr<Channel> channel;
        Failure failure = Failure::None;
        uint8_t theirVersion = 0;
    };
    // Arayan taraf. expected: bu kişiyle konuşulacak; başkasıysa kimliğimiz söylenmeden kapanır.
    static Opened connect(const Address& to, const Key& secret, const Key& expected, const std::atomic<bool>& cancel);
    static Opened pair(const Address& to, const Key& secret, const std::string& code, const std::atomic<bool>& cancel);

    // Dinleyen taraf
    struct Door {
        std::function<bool(const Key&)> knows;       // eşleşmiş mi
        std::function<std::string()> code;            // eşleşme açıksa şu anki kod, değilse boş
        std::function<bool(const std::string& code, bool right)> tried; // sonucu bildirir; false: kod bu arada değişti
    };
    static Opened accept(Socket socket, const Key& secret, const Door& door, const std::atomic<bool>& cancel);

    ~Channel(); // kapatır ve iş parçacıklarını bekler; kendi geri çağırmasından yıkılamaz

    const Key& peer() const { return m_peer; }
    bool pairing() const { return m_pairing; }       // bu bağlantı kodla kuruldu
    const Key& finderKey() const { return m_finder; } // yalnızca pairing(): sonra birbirini bulmak için ortak sır

    // onMessage okuyan iş parçacığında, sırayla. onClosed bir kez, son çağrı olarak; bye: karşının söylediği neden.
    using OnMessage = std::function<void(Msg, Reader&)>;
    using OnClosed = std::function<void(std::optional<Bye>)>;
    void start(OnMessage onMessage, OnClosed onClosed);

    // Beklemez; bağlantı kapandıysa false
    bool send(Msg type, const Bytes& body = {});
    // Dosya verisi: kuyruk doluysa boşalmasını bekler. Öbür mesajlar bunların önüne geçer.
    bool sendBulk(Msg type, const Bytes& body);
    void close(Bye why = Bye::Closing); // söyler, kısa süre bekler, kapatır; onClosed yine çağrılır
    bool closed() const { return m_closed; }
    void join(); // kapatır, onClosed dahil bütün geri çağırmaların bitmesini bekler; onların içinden çağrılamaz

private:
    Channel(Socket socket, Handshake& done, bool pairing);
    void write();
    void read();
    void finish();

    Socket m_socket;
    Key m_peer, m_finder{};
    bool m_pairing;
    Cipher m_out, m_in;

    std::mutex m_lock;
    std::condition_variable m_wake, m_room;
    std::deque<Bytes> m_urgent, m_bulk; // şifrelenmemiş mesajlar
    size_t m_bulkBytes = 0;
    bool m_leaving = false; // kuyruktakiler gidince kapat
    std::atomic<bool> m_closed{false};

    std::thread m_reader, m_writer;
    OnMessage m_onMessage;
    OnClosed m_onClosed;
};

} // namespace gardi
