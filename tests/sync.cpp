// Klasör eşitleme, iki bilgisayar tek süreçte: gerçek bağlantı, gerçek dosyalar
#include "Disk.h"
#include "Station.h"
#include "Sync.h"
#include "Test.h"

#include <chrono>
#include <fstream>
#include <random>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace gardi;
using namespace std::chrono_literals;

namespace {

fs::path root;

template <typename F>
bool until(F f, std::chrono::milliseconds limit = 20000ms)
{
    for (const auto end = std::chrono::steady_clock::now() + limit; std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(5ms))
        if (f())
            return true;
    return f();
}

struct Pc {
    fs::path dir;
    std::unique_ptr<SyncMaster> master;
    std::unique_ptr<SyncHost> host;
    std::unique_ptr<Station> station;
    std::mutex lock;
    std::string code;
    std::vector<SyncState> states;

    std::atomic<Station*> ready{nullptr};
    Station* wired() const // kurulurken gelen ilk iş onu bekler
    {
        while (!ready)
            std::this_thread::sleep_for(1ms);
        return ready;
    }
    SyncWire wire()
    {
        return {[this](const Key& k, const Bytes& b) { return wired()->sync(k, b); },
                [this](const Key& k, const fs::path& r, const std::vector<std::string>& p, const std::string& top) { return wired()->sendInside(k, r, p, top); },
                [this](const TransferId& id) { wired()->cancel(id); }};
    }
    void open(bool listen, std::vector<Address> also = {}, uint16_t port = 0)
    {
        fs::create_directories(dir / "veri");
        Station::Options o;
        o.data = dir / "veri";
        o.name = listen ? "LAPTOP" : "ANA";
        o.version = "1";
        o.listen = listen;
        o.port = port;
        o.cables = false;
        o.also = std::move(also);
        o.folder = [this](Cargo c) { return c != Cargo::Sync ? fs::path() : master ? master->folder() : host ? host->folder() : fs::path(); };
        Station::Events e;
        e.code = [this](const std::string& c) { const std::lock_guard<std::mutex> hold(lock); code = c; };
        e.linked = [this](const Linked& l) { if (master) master->linked(l.key, l.name); };
        e.unlinked = [this](const Key& k, Failure) { master ? master->unlinked(k) : host->unlinked(k); };
        e.sync = [this](const Key& k, const Bytes& b) { master ? master->heard(k, b) : host->heard(k, b); };
        e.finished = [this](const Progress& p, const Outcome& x) { if (p.cargo == Cargo::Sync) master ? master->finished(p, x) : host->finished(p, x); };
        if (listen) {
            host = std::make_unique<SyncHost>(dir / "veri", "LAPTOP", wire(), [this](const std::string& name) { return dir / "Belgeler" / pathOf(name); }, nullptr);
            host->setPace(200);
        } else {
            master = std::make_unique<SyncMaster>(dir / "veri", "ANA", wire(), [this](const PairId&, const SyncState& s) { const std::lock_guard<std::mutex> hold(lock); states.push_back(s); });
            master->setPace(200, 500);
        }
        station = std::make_unique<Station>(std::move(o), std::move(e));
        ready = station.get();
    }
    void shut()
    {
        if (master)
            master->stop();
        if (host)
            host->stop();
        station.reset();
        ready = nullptr;
        master.reset();
        host.reset();
    }
    ~Pc() { shut(); }
};

void write(const fs::path& p, const std::string& text)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
}
std::string read(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return f ? std::string(std::istreambuf_iterator<char>(f), {}) : "(yok)";
}
std::map<std::string, std::string> all(const fs::path& dir)
{
    std::map<std::string, std::string> out;
    for (fs::recursive_directory_iterator it(dir), end; it != end; ++it) {
        const std::string rel = utf8(it->path().lexically_relative(dir));
        if (rel.rfind(".gardi-", 0) != 0)
            out[rel] = it->is_directory() ? "/" : read(it->path());
    }
    return out;
}

struct Two {
    Pc ana, lap;
    Key la{};
    explicit Two(const std::string& name)
    {
        ana.dir = root / name / "ana";
        lap.dir = root / name / "lap";
        lap.open(true);
        lap.station->openPairing();
        CHECK(until([&] { const std::lock_guard<std::mutex> hold(lap.lock); return !lap.code.empty(); }));
        ana.open(false, {at()});
        ana.station->pair(at(), lap.code, true);
        CHECK(until([&] { return ana.station->links().size() == 1 && lap.station->links().size() == 1; }));
        la = ana.station->links()[0].key;
    }
    Address at() const { return Address::v4(0x7f000001, lap.station->port()); }
    // Durulana kadar: son bakışta yapılacak bir şey kalmamış
    SyncState calm(const PairId& id, SyncState::Phase want = SyncState::Done)
    {
        ana.master->syncNow(id);
        std::this_thread::sleep_for(50ms);
        SyncState s;
        int quiet = 0;
        CHECK(until([&] {
            s = ana.master->state(id);
            quiet = s.phase == want ? quiet + 1 : 0;
            return quiet > 60; // tur arası 100 ms
        }, 40000ms));
        return s;
    }
};

void basics()
{
    Two t("temel");
    const fs::path mine = t.ana.dir / "Projeler";
    write(mine / "a.txt", "a");
    write(mine / pathOf("alt/ğ ü 🎉.txt"), "türkçe");
    write(t.lap.dir / "Belgeler/Projeler/zaten.txt", "orada vardı");
    const PairId id = t.ana.master->add(t.la, "Projeler", mine, Flow::Both);
    SyncState s = t.calm(id);
    const fs::path theirs = t.lap.dir / "Belgeler/Projeler";
    CHECK(pathOf(s.there) == theirs && s.files == 3);
    CHECK(all(mine) == all(theirs) && all(mine).size() == 4 && read(mine / "zaten.txt") == "orada vardı");
    CHECK(!fs::exists(mine / ".gardi-gelen") && !fs::exists(theirs / ".gardi-gelen"));

    // Boş ve büyük dosya, boş klasör, silme, iki yanda değişme
    write(mine / "bos.txt", "");
    std::string big(9 * 1024 * 1024 + 7, 'x');
    for (size_t i = 0; i < big.size(); i += 97)
        big[i] = char(i);
    write(theirs / "buyuk.bin", big);
    fs::create_directories(theirs / pathOf("boş klasör/içi de boş"));
    fs::remove(theirs / "a.txt");
    write(mine / "zaten.txt", "burada değişti");
    std::this_thread::sleep_for(20ms);
    write(theirs / "zaten.txt", "orada da değişti!");
    s = t.calm(id);
    CHECK(all(mine) == all(theirs) && read(mine / "buyuk.bin") == big && !fs::exists(mine / "a.txt"));
    CHECK(read(mine / "zaten.txt") == "orada da değişti!" && read(theirs / pathOf("zaten (çakışma, ANA).txt")) == "burada değişti");
    bool kept = false;
    for (fs::recursive_directory_iterator it(mine / ".gardi-eski"), end; it != end; ++it)
        kept = kept || (it->path().filename() == "a.txt" && read(it->path()) == "a");
    CHECK(kept);

    // Yeniden açılınca bildiğini hatırlar: silinen geri gelmez, hiçbir şey yeniden taşınmaz
    const uint16_t port = t.lap.station->port();
    t.ana.shut();
    t.lap.shut();
    fs::remove(theirs / "bos.txt");
    t.lap.open(true, {}, port);
    t.ana.open(false, {t.at()});
    CHECK(until([&] { return t.ana.station->links().size() == 1; }));
    CHECK(t.ana.master->pairs().size() == 1 && t.lap.host->shared().size() == 1);
    s = t.calm(id);
    CHECK(!fs::exists(mine / "bos.txt") && all(mine) == all(theirs) && s.conflicts.empty());

    // Öbür bilgisayarda klasör değişince eskisine bakıp silmez: yenisiyle birleşir
    write(t.lap.dir / "Baska yer/yeni ev.txt", "y");
    const size_t before = all(mine).size();
    CHECK(!t.lap.host->setFolder(id, t.lap.dir / "olmayan").empty());
    CHECK(t.lap.host->setFolder(id, t.lap.dir / "Baska yer").empty());
    s = t.calm(id);
    CHECK(all(mine) == all(t.lap.dir / "Baska yer") && all(mine).size() == before + 1 && pathOf(s.there) == t.lap.dir / "Baska yer");

    // Tek yön
    t.ana.master->setFlow(id, Flow::ToThem);
    write(t.lap.dir / "Baska yer/orada kalsin.txt", "k");
    write(mine / "gitsin.txt", "g");
    t.calm(id);
    CHECK(!fs::exists(mine / "orada kalsin.txt") && read(t.lap.dir / "Baska yer/gitsin.txt") == "g");

    t.ana.master->remove(id);
    CHECK(until([&] { return t.lap.host->shared().empty(); }));
    CHECK(fs::exists(mine / "gitsin.txt") && fs::exists(t.lap.dir / "Baska yer/gitsin.txt"));
}

void many()
{
    Two t("cok");
    const fs::path mine = t.ana.dir / pathOf("Fotoğraflar"), theirs = t.lap.dir / pathOf("Belgeler/Fotoğraflar");
    for (int i = 0; i < 1500; ++i)
        write((i % 2 ? mine : theirs) / ("k" + std::to_string(i % 37)) / ("dosya " + std::to_string(i) + ".jpg"), std::string(size_t(i * 7 % 5000), char('a' + i % 26)));
    const PairId id = t.ana.master->add(t.la, "Fotoğraflar", mine, Flow::Both);
    SyncState s = t.calm(id);
    CHECK(s.files == 1500 && all(mine) == all(theirs));

    // Çoğu silindi: sorulur, onaylanınca olur
    for (int k = 0; k < 30; ++k)
        fs::remove_all(theirs / ("k" + std::to_string(k)));
    s = t.calm(id, SyncState::Held);
    CHECK(s.removes > 1000 && all(mine).size() == 1537);
    t.ana.master->confirm(id);
    s = t.calm(id);
    CHECK(all(mine) == all(theirs) && all(mine).size() < 400);

    // Bu kez silinmesin: öbür yandan geri gelir
    const auto full = all(mine);
    for (const auto& [path, text] : full)
        if (text != "/")
            fs::remove(theirs / pathOf(path));
    t.calm(id, SyncState::Held);
    t.ana.master->reunite(id);
    s = t.calm(id);
    CHECK(all(mine) == full && all(theirs) == full);

    // Klasör bulunamıyorsa (disk çıkmış) boş sayılmaz
    fs::rename(theirs, t.lap.dir / "baska");
    s = t.calm(id, SyncState::Failed);
    CHECK(!s.trouble.empty() && all(mine).size() > 200);
    fs::rename(t.lap.dir / "baska", theirs);
    t.calm(id);
    CHECK(all(mine) == all(theirs) && all(mine).size() > 200);
}

// Taşırken öbür bilgisayar defalarca kapanıp açılır; sonunda eksiksiz olmalı
void broken()
{
    Two t("kopuk");
    const fs::path mine = t.ana.dir / pathOf("Büyük"), theirs = t.lap.dir / pathOf("Belgeler/Büyük");
    std::mt19937 rng(7);
    for (int i = 0; i < 900; ++i) {
        std::string text(20000 + rng() % 200000, 0);
        for (size_t k = 0; k < text.size(); k += 13)
            text[k] = char(rng());
        write((i % 3 ? mine : theirs) / ("d" + std::to_string(i % 11)) / (std::to_string(i) + ".bin"), text);
    }
    const uint16_t port = t.lap.station->port();
    const PairId id = t.ana.master->add(t.la, "Büyük", mine, Flow::Both);
    for (int i = 0; i < 6; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(150 + rng() % 500));
        t.lap.shut();
        std::this_thread::sleep_for(100ms);
        t.lap.open(true, {}, port);
    }
    CHECK(until([&] { return t.ana.station->links().size() == 1; }, 40000ms));
    const SyncState s = t.calm(id);
    CHECK(s.files == 900 && s.conflicts.empty() && all(mine) == all(theirs));
    CHECK(!fs::exists(mine / ".gardi-eski") && !fs::exists(theirs / ".gardi-eski")); // hiçbir şeyin üstüne yazılmadı
}

// Klasör izleme: kimse bir şeye basmadan (yalnızca Windows)
void alone()
{
#ifdef _WIN32
    Two t("kendi");
    const fs::path mine = t.ana.dir / "Notlar", theirs = t.lap.dir / "Belgeler/Notlar";
    write(mine / "bir.txt", "1");
    const PairId id = t.ana.master->add(t.la, "Notlar", mine, Flow::Both);
    CHECK(until([&] { return read(theirs / "bir.txt") == "1"; }));
    CHECK(until([&] { return t.ana.master->state(id).phase == SyncState::Done; }));
    std::this_thread::sleep_for(1500ms);
    write(theirs / "alt/iki.txt", "2");
    CHECK(until([&] { return read(mine / "alt/iki.txt") == "2"; }));
    write(mine / "bir.txt", "bir");
    CHECK(until([&] { return read(theirs / "bir.txt") == "bir"; }));
    // Açık tutulan dosya atlanır, kapanınca gelir
    {
        const HANDLE h = CreateFileW((theirs / "bir.txt").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(h != INVALID_HANDLE_VALUE);
        write(mine / "bir.txt", "açıkken değişti");
        std::this_thread::sleep_for(2500ms);
        CloseHandle(h);
    }
    CHECK(until([&] { return read(theirs / "bir.txt") == "açıkken değişti"; }));
    // Durulunca turlar da durur
    std::this_thread::sleep_for(2500ms);
    size_t n;
    {
        const std::lock_guard<std::mutex> hold(t.ana.lock);
        n = t.ana.states.size();
    }
    std::this_thread::sleep_for(3000ms);
    const std::lock_guard<std::mutex> hold(t.ana.lock);
    CHECK(t.ana.states.size() == n);
#endif
}

void folders()
{
    fs::create_directories(root / "f/x/y");
    CHECK(folderProblem(root / "f/x", {}).empty());
    CHECK(!folderProblem(root / "f/x", {root / "f"}).empty() && !folderProblem(root / "f", {root / "f/x/y"}).empty() && folderProblem(root / "f/x", {root / "f/xx"}).empty());
    CHECK(!folderProblem(root / "yok", {}).empty() && !folderProblem({}, {}).empty() && !folderProblem(root.root_path(), {}).empty());
#ifdef _WIN32
    for (const char* v : {"USERPROFILE", "SystemRoot", "ProgramFiles", "LOCALAPPDATA"})
        CHECK(!folderProblem(fs::path(std::getenv(v)), {}).empty());
#endif
}

} // namespace

int main(int argc, char** argv)
{
#ifdef _WIN32
    root = fs::current_path() / ("gardi-sync-" + hex(randomArray<6>())); // geçici klasör AppData'nın içinde: orası eşitlenmez
#else
    root = fs::temp_directory_path() / ("gardi-sync-" + hex(randomArray<6>()));
#endif
    fs::create_directories(root);
    const std::pair<const char*, void (*)()> tests[] = {{"folders", folders}, {"basics", basics}, {"many", many}, {"broken", broken}, {"alone", alone}};
    for (const auto& [name, run] : tests) {
        if (argc > 1 && std::string(argv[1]) != name)
            continue;
        const auto start = std::chrono::steady_clock::now();
        const int before = failures();
        run();
        std::printf("%-10s %s  %.1f sn\n", name, failures() == before ? "tamam" : "BASARISIZ", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        std::fflush(stdout);
    }
    std::error_code e;
    fs::remove_all(root, e);
    return finish("sync");
}
