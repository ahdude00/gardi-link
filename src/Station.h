#pragma once

#include "Files.h"
#include "Finder.h"
#include "Store.h"

// Bir bilgisayarın bağlantı istasyonu: Gardi de Karşılayıcı da bunu kullanır.
//
// Ana bilgisayar yalnızca arar (listen = false): Windows'ta dinlemek yönetici izni ister. Öbür bilgisayarlar dinler.
// Eşleşilenler kabloda görünür görünmez kendiliğinden bağlanır, kopunca yeniden aranır, yarım kalan dosyalar sürer.
namespace gardi {

struct Linked { // bağlı bir bilgisayar
    Key key{};
    std::string name;
    std::string version;  // karşıdaki programın sürümü
    std::string package;  // orada kurulu Misafir Gardi'nin sürümü; yoksa boş
};

class Station {
public:
    struct Options {
        fs::path data;            // kimliğin ve eşleşmelerin klasörü
        std::string name;         // karşıda görünecek ad (bilgisayarın adı)
        std::string version, package;
        bool listen = false;
        uint16_t port = kPort;    // dinlerken; 0: boş bir port
        std::function<fs::path(Cargo)> folder; // gelenlerin konacağı yer; boş dönerse kabul edilmez
        std::vector<Address> also; // kablo dışında bakılacak adresler (sınama)
        bool cables = true;        // false: yalnızca also (sınama)
    };
    // Hepsi arka plandaki iş parçacıklarından çağrılır; hızlı dönmeli, Station'ı yıkmamalı. Boş bırakılabilir.
    struct Events {
        std::function<void(const std::vector<Found>&)> found;           // arama açıkken: eşleşme bekleyenler (her turda)
        std::function<void(const std::string&)> code;                    // dinleyende: gösterilecek kod; boş: eşleşme kapandı
        std::function<void(const std::optional<Peer>&, Failure)> paired; // eşleşme bitti ya da olmadı
        std::function<void(const Linked&)> linked;
        std::function<void(const Key&, Failure)> unlinked;               // None: forget() ile biz bıraktık
        std::function<void(const Progress&)> progress;
        std::function<void(const Progress&, const Outcome&)> finished;
        std::function<void(const Key&, const std::string&, const Bytes&)> note;
        std::function<void(const Key&, const Bytes&)> sync; // klasör eşitleme (Sync.h)
        std::function<void(const Key&, const Bytes&)> screen; // ekran görüntüsü (Screen.h); çok sık gelir
        std::function<void(const Key&, Bytes)> clip; // panonun bütünü (Clip.h); yalnızca bağlı olandan
        std::function<void(const Key&, const std::string&)> input; // fare ve klavye satırı; çok sık gelir
    };

    Station(Options options, Events events);
    ~Station(); // bağlantıları kapatır, iş parçacıklarını bekler (birkaç saniye sürebilir)
    Station(const Station&) = delete;
    Station& operator=(const Station&) = delete;

    bool listening() const { return m_port != 0; } // istenip de olmadıysa kapı başka programdadır
    uint16_t port() const { return m_port; }
    const Store& store() const { return m_store; }
    void setPackage(const std::string& version); // yeni paket kuruldu: bundan sonraki bağlantılarda söylenir
    std::vector<Linked> links() const;

    // ---- dinleyen
    void openPairing(); // kod üretir ve events.code ile bildirir; beş dakika sonra ya da çok yanlış denemede kapanır
    void closePairing();

    // ---- arayan
    void search(bool on);          // kablodaki eşleşme bekleyenler
    void searchWide();             // bir kereye mahsus bütün ağlarda; yalnızca kullanıcı isteyince
    void pair(const Address& at, const std::string& code, bool remember = false); // sonuç events.paired ile. remember: adresi sakla

    bool forget(const Key& peer);
    bool allow(const Key& peer, uint32_t what); // Peer::allowed'ı değiştirir

    // Klasörleri tarar, uzun sürebilir. Bağlı değilse bağlanınca gider; program kapanınca unutulur. Verilecek bir şey yoksa boş.
    // skipped: okunamadığı ya da bağ olduğu için gitmeyecekler
    std::optional<TransferId> send(const Key& peer, const std::vector<fs::path>& items, Cargo cargo = Cargo::Files, std::vector<std::string>* skipped = nullptr);
    std::optional<TransferId> sendInside(const Key& peer, const fs::path& root, const std::vector<std::string>& paths, const std::string& top); // Cargo::Sync
    void cancel(const TransferId& id);
    bool sync(const Key& peer, const Bytes& message); // sırasını bekler: okuyan iş parçacığından çağrılamaz
    bool note(const Key& peer, const std::string& title, const Bytes& body = {}); // bağlıysa
    bool input(const Key& peer, const std::string& line);
    bool screen(const Key& peer, const Bytes& message); // beklemez, dosyaların önüne geçer
    bool clip(const Key& peer, const Bytes& all, const std::atomic<bool>& cancel); // gidene kadar bekler

private:
    struct Link;
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };

    void acceptLoop();
    void answerLoop();
    void dialLoop();
    void tendLoop();
    void work(std::function<void()> job);
    void greet(std::unique_ptr<Channel> channel, bool caller, const std::string& address);
    void onMessage(Link& link, Msg type, Reader& r);
    void onHello(Link& link, Reader& r);
    void onClosed(Link& link, std::optional<Bye> bye);
    void deliver(Link& link);
    void dial(const Address& at, const Key& peer);
    std::string code();
    bool tried(const std::string& code, bool right);
    std::shared_ptr<Link> linkOf(const Key& peer) const;

    const Options m_options;
    const Events m_events;
    Store m_store;
    std::string m_package; // m_lock altında
    const std::array<uint8_t, 8> m_instance = randomArray<8>();
    std::atomic<bool> m_stop{false};
    uint16_t m_port = 0;
    Socket m_door, m_udp4, m_udp6;

    mutable std::mutex m_lock;
    std::condition_variable m_wake, m_dialWake;
    std::vector<std::shared_ptr<Link>> m_links; // el sıkışması bitmiş olanlar; kapanan tendLoop'ta yıkılır
    std::map<Key, std::deque<std::shared_ptr<Outgoing>>> m_outbox;
    std::vector<Worker> m_workers;
    std::vector<Key> m_otherVersion; // sürümü anlaşamayanlar: bir kez söylenir
    std::map<Key, std::chrono::steady_clock::time_point> m_later; // o zamana kadar aranmaz
    std::vector<Key> m_refused; // bizi tanımadığını söyleyenler: yeniden eşleşene kadar aranmaz
    bool m_search = false, m_wide = false;

    std::string m_code;
    int m_wrong = 0, m_rounds = 0;
    std::chrono::steady_clock::time_point m_codeUntil;

    std::vector<std::thread> m_threads;
};

} // namespace gardi
