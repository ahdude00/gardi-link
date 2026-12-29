#pragma once

#include "Channel.h"

#include <filesystem>
#include <map>
#include <memory>

// Dosya ve klasör taşıma. Alan taraf ister (Want), gönderen verir: kopan bağlantıdan sonra eksikler istenir, kaldığı yerden
// sürer. Gelenler önce hedefteki gizli bir ara klasörde birikir; her dosyanın özeti tutunca ve hepsi bitince yerine konur.
// Var olan hiçbir dosyanın üstüne yazılmaz.
namespace gardi {

namespace fs = std::filesystem;

using TransferId = std::array<uint8_t, 16>;
enum class Cargo : uint8_t { Files = 0, Package = 1, Sync = 2 }; // Package: Misafir Gardi'nin programı, Sync: klasör eşitleme

struct Entry {
    std::string path; // en üstteki adla başlar, '/' ile: "Tatil/IMG_1.jpg"
    bool dir = false;
    uint64_t size = 0;
    int64_t changed = 0; // 1970'ten beri ms
};

struct Progress {
    TransferId id{};
    Key peer{};
    bool incoming = false;
    Cargo cargo = Cargo::Files;
    std::string name;          // tek öğeyse adı, değilse ilkinin adı
    int items = 0;             // en üstteki öğe sayısı
    uint32_t files = 0;        // dosya sayısı, klasörler sayılmaz
    uint64_t bytes = 0, done = 0;
};
struct Outcome {
    enum How { Ok, Partial, Cancelled, NoSpace, Refused, Failed } how = Failed;
    uint32_t saved = 0;
    std::vector<std::string> missed; // alınamayan dosyalar (en çok kMissed ad) — sayısı missedCount
    uint32_t missedCount = 0;
    std::vector<fs::path> places;     // alan tarafta: en üstteki öğelerin son yerleri
    static constexpr size_t kMissed = 20;
};

fs::path pathOf(const std::string& utf8);
std::string utf8(const fs::path& p);
fs::path longPath(const fs::path& p); // Windows'ta 260 karakter sınırı olmasın
// Karşıdan gelen yol yalnızca hedefin içine gidebiliyorsa ve Windows'un da kabul edeceği adlardan oluşuyorsa
bool safePath(const std::string& path);

// ---------------------------------------------------------------- gönderen

class Outgoing {
public:
    // Verilenleri tarar; bağlar (junction, sembolik bağ) izlenmez. Uzun sürebilir.
    Outgoing(const Key& to, const std::vector<fs::path>& items, Cargo cargo);

    // Eşitleme: root'un içinden yalnızca bu dosyalar, hepsi top adlı bir klasörün altında. Okunamayan listeye girmez.
    Outgoing(const Key& to, const fs::path& root, const std::vector<std::string>& paths, const std::string& top);

    const Progress& progress() const { return m_progress; }
    const std::vector<Entry>& entries() const { return m_entries; }
    const std::vector<std::string>& unreadable() const { return m_unreadable; }

    void prepare(); // her run()'dan önce; ondan sonra gelen disconnected() kaçırılmaz
    // Bağlantı kurulunca (yeniden de): listeyi gönderir, sonra istekleri karşılar. Bitince, vazgeçince ya da bağlantı kopunca
    // döner; kopmuşsa boş. tell: ilerleme. Kendi iş parçacığından çağrılır.
    std::optional<Outcome> run(Channel& channel, const std::function<void(const Progress&)>& tell);
    // Okuyan iş parçacığından: bu taşımaya ait mesajlar
    void onMessage(Msg type, Reader& r);
    void cancel();        // run() sürüyorsa Cancelled ile döner
    void disconnected();

private:
    void scan(const fs::path& at, const std::string& name, int depth);
    bool sendOffer(Channel& channel);
    bool serve(Channel& channel, uint32_t index, uint64_t from, const std::function<void(const Progress&)>& tell);

    std::vector<Entry> m_entries;
    std::vector<fs::path> m_sources; // m_entries ile aynı sırada
    std::vector<std::string> m_unreadable;
    Progress m_progress;

    std::mutex m_lock;
    std::condition_variable m_wake;
    struct Wanted {
        uint32_t index;
        uint64_t from, done; // done: karşıda şimdiye kadar biten
    };
    std::deque<Wanted> m_wanted;
    std::optional<Outcome> m_outcome;
    bool m_cancel = false, m_gone = false;
};

// ---------------------------------------------------------------- alan

// Bir bağlantıdan gelen taşımalar. Bütün çağrılar okuyan iş parçacığından; yalnızca cancel() her yerden.
class Incoming {
public:
    struct Events {
        std::function<void(const Progress&)> progress;
        std::function<void(const Progress&, const Outcome&)> finished;
    };
    // folder: o tür için hedef klasör; boşsa kabul edilmez
    Incoming(Channel& channel, std::function<fs::path(Cargo)> folder, Events events);
    ~Incoming(); // yarım kalanlar diskte durur, aynı taşıma yeniden önerilince sürer

    bool onMessage(Msg type, Reader& r); // false: bozuk mesaj, bağlantı kesilmeli
    void cancel(const TransferId& id);
    void poll(); // iptal isteklerini uygular; okuyan iş parçacığından ara ara

    // Yedi günden eski yarım taşımaları siler
    static void sweep(const fs::path& folder);

private:
    struct Job;
    bool onOffer(Reader& r);
    bool declared(Job& job, const Entry& e);
    void begin(Job& job);
    void ask(Job& job);
    void onData(Job& job, Reader& r);
    void onEnd(Job& job, Reader& r);
    void settle(Job& job, uint32_t index, bool ok);
    void conclude(Job& job);
    void end(Job& job, Outcome outcome, bool tellPeer);

    Channel& m_channel;
    std::function<fs::path(Cargo)> m_folder;
    Events m_events;
    std::map<TransferId, std::unique_ptr<Job>> m_jobs;
    std::mutex m_lock;
    std::vector<TransferId> m_cancels;
};

} // namespace gardi
