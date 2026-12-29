#pragma once

#include "Tree.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <thread>

// Klasör eşitlemenin iki ucu. Ana bilgisayar yönetir (SyncMaster): iki yana bakar, karar verir, sırayla yaptırır. Öbür bilgisayar
// (SyncHost) yalnızca kendi seçtiği klasörde, sorulanı söyler ve isteneni yapar. Dosyalar olağan taşımayla gider (Cargo::Sync).
//
// Değişiklikler parça parça yapılır ve her parçadan sonra bilinen hâl yazılır: kopan bağlantı en çok bir parçayı baştan başlatır.
namespace gardi {

using PairId = std::array<uint8_t, 16>;

// Station'ın bu iki ucun kullandığı yanı. Station daha kurulurken de çağrılabilir: hazır olmasını beklemelidir.
struct SyncWire {
    std::function<bool(const Key&, const Bytes&)> say; // gidene kadar bekleyebilir
    std::function<std::optional<TransferId>(const Key&, const fs::path& root, const std::vector<std::string>& paths, const std::string& top)> send;
    std::function<void(const TransferId&)> cancel;
};

// Bu klasör eşitlenemezse nedeni (kullanıcıya söylenecek), eşitlenebilirse boş. others: eşitlenmekte olanlar
std::string folderProblem(const fs::path& folder, const std::vector<fs::path>& others);

// Klasörde bir şey değişince haber verir; yalnızca Windows'ta çalışır, başka yerde sessizdir
class Watch {
public:
    Watch(const fs::path& folder, std::function<void()> changed);
    ~Watch();
    bool on() const { return m_change != nullptr; }

private:
    void *m_change = nullptr, *m_stop = nullptr;
    std::thread m_thread;
};

struct SyncPair { // ana bilgisayardaki kayıt
    PairId id{};
    Key peer{};
    std::string name;
    fs::path folder;
    Flow flow = Flow::Both;
};
struct SyncState {
    enum Phase { Waiting, Looking, Moving, Done, Held, Failed } phase = Waiting; // Waiting: bağlantı yok ya da sırası gelmedi
    std::string trouble;        // Failed: nedeni
    std::string there;          // öbür bilgisayardaki klasör
    int files = 0;              // Done: eşit tutulan dosya
    int total = 0, moved = 0;   // Moving: taşınacak ve taşınan dosya
    int brought = 0, gave = 0, removed = 0; // son işte
    std::vector<std::string> conflicts;     // son işte iki yanda da değişmiş olanlar
    int removes = 0;            // Held: silinecek dosya sayısı; confirm() beklenir
    int skipped = 0;            // okunamayan ya da kullanımda olan
};

class SyncMaster {
public:
    using Tell = std::function<void(const PairId&, const SyncState&)>; // arka plandan
    SyncMaster(const fs::path& data, std::string ownName, SyncWire wire, Tell tell);
    ~SyncMaster() { stop(); }
    void stop(); // SyncWire artık kullanılmaz, gelen haberler boşa gider: önce bu, sonra Station kapanır

    std::vector<SyncPair> pairs() const;
    SyncState state(const PairId& id) const;
    PairId add(const Key& peer, const std::string& name, const fs::path& folder, Flow flow);
    void setFlow(const PairId& id, Flow flow);
    void remove(const PairId& id); // dosyalar iki yanda da kalır
    void forget(const Key& peer);
    void syncNow(const PairId& id);
    void confirm(const PairId& id); // Held: bir kereliğine çok silmeye izin
    void reunite(const PairId& id); // Held: silme; bir yanda silinmiş olanlar öbüründen geri gelsin (ilk karşılaşma gibi)

    // Station'dan gelenler
    void linked(const Key& peer, const std::string& name);
    void unlinked(const Key& peer);
    void heard(const Key& peer, const Bytes& message);
    void finished(const Progress& p, const Outcome& o); // yalnızca Cargo::Sync
    fs::path folder() const;                             // gelen Cargo::Sync nereye

    void setPace(int settleMs, int retryMs) { m_settle = settleMs, m_retry = retryMs; } // sınama

private:
    void run();
    bool pass(const SyncPair& pair, bool confirmed); // true: bir şey değişti, birazdan bir daha bakılmalı
    std::optional<Bytes> ask(const Key& peer, uint8_t op, const PairId& id, const Bytes& body);
    void report(const PairId& id, const SyncState& s);
    Bytes living(const Key& peer) const;
    void save() const;
    void watchAll();
    void due(const PairId& id, int ms);

    const fs::path m_data;
    const std::string m_name;
    const SyncWire m_wire;
    const Tell m_tell;
    int m_settle = 2500, m_retry = 60000;

    mutable std::mutex m_lock;
    std::condition_variable m_wake;
    bool m_stop = false;
    std::vector<SyncPair> m_pairs;
    std::map<PairId, SyncState> m_states;
    std::map<PairId, std::chrono::steady_clock::time_point> m_due;
    std::set<PairId> m_confirmed, m_reunite;
    std::set<Key> m_prune; // birini kaldırdık, öbür yan da unutsun
    std::map<Key, std::string> m_links;
    std::optional<Key> m_with;     // süren işin karşısı; koparsa m_broken
    std::optional<PairId> m_doing;
    bool m_broken = false;
    uint32_t m_question = 0;       // beklenen cevap
    Bytes m_parts;
    std::optional<Bytes> m_answer;
    std::string m_top;             // süren taşımanın adı
    std::optional<Outcome> m_moved;
    std::vector<fs::path> m_places;
    fs::path m_incoming;
    std::map<PairId, std::unique_ptr<Watch>> m_watches; // yalnızca m_thread'den
    std::thread m_thread;
};

class SyncHost {
public:
    struct Shared {
        PairId id{};
        Key peer{};
        std::string name;
        fs::path folder;
    };
    // place: yeni bir eşitleme için klasör önerir (Belgeler\Gardi\<ad>); changed: liste değişti
    SyncHost(const fs::path& data, std::string ownName, SyncWire wire, std::function<fs::path(const std::string& name)> place, std::function<void()> changed);
    ~SyncHost() { stop(); }
    void stop(); // SyncMaster'daki gibi

    std::vector<Shared> shared() const;
    std::string setFolder(const PairId& id, const fs::path& folder); // olmadıysa nedeni

    void unlinked(const Key& peer);
    void heard(const Key& peer, const Bytes& message);
    void finished(const Progress& p, const Outcome& o);
    fs::path folder() const;
    void setPace(int settleMs) { m_settle = settleMs; }

private:
    struct Entry {
        Shared about;
        PairId token{}; // klasör değişince yenilenir: ana bilgisayar eski hâle bakıp silmesin
        std::unique_ptr<Watch> watch;
        std::shared_ptr<std::atomic<bool>> dirty = std::make_shared<std::atomic<bool>>(false);
    };
    struct Ask {
        Key peer{};
        uint8_t op = 0;
        PairId id{};
        uint32_t question = 0;
        Bytes body;
    };
    void run();
    Bytes answer(const Ask& ask);
    void prune(const Key& peer, Reader& r);
    void save() const;
    void watch(Entry& e);

    const fs::path m_data;
    const std::string m_name;
    const SyncWire m_wire;
    const std::function<fs::path(const std::string&)> m_place;
    const std::function<void()> m_changed;
    int m_settle = 2000;

    mutable std::mutex m_lock;
    std::condition_variable m_wake;
    bool m_stop = false;
    std::vector<Entry> m_entries;
    std::map<Key, Bytes> m_parts;
    std::deque<Ask> m_asks;
    std::optional<Key> m_linked;
    fs::path m_incoming;
    std::map<std::string, fs::path> m_arrived; // taşımanın adı -> yeri
    std::thread m_thread;
};

} // namespace gardi
