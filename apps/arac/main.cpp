// gardi-link: çekirdeği Gardi olmadan denemek için komut satırı aracı. Ana bilgisayarda yönetici izni istemez, dinlemez.
//
//   gardi-link ara                        kablodaki eşleşme bekleyenleri bulur, kod sorar, eşleşir
//   gardi-link esles <adres[:kapı]> <kod> bulmadan, adresle
//   gardi-link gonder <dosya ya da klasör>...  eşleşilen bilgisayara gönderir, bitince çıkar
//   gardi-link paket <surum-... klasörü> Misafir Gardi'yi gönderir (Gardi bunu kendisi yapar)
//   gardi-link el <satır>...            öbüründe fareyi ve klavyeyi kullanır (Reach.h); "bekle <ms>" de olur
//   gardi-link esitle <klasör> [ad]    klasörü öbür bilgisayardakiyle eşitler, durulunca çıkar; bir dahakinde kaldığı yerden
//   gardi-link ekran <saniye> [resim.bmp]  öbürünün ekranına bakar, hızını yazar, son gördüğünü saklar (yalnızca Windows)
//   gardi-link bekle                      bağlı kalır, gelen dosyaları alır, olanları yazar
//   gardi-link dinle                      Karşılayıcı'nın yaptığını konsolda yapar
//   gardi-link liste | unut <numara>
// Seçenekler (en başta): --veri <klasör>   --gelen <klasör>   --her-yer (kablo dışındaki ağlarda da ara)
#include "Screen.h"
#include "Station.h"
#include "Sync.h"

#include <cstdio>
#include <fstream>
#include <iostream>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#else
#include <unistd.h>
#endif

using namespace gardi;
using namespace std::chrono_literals;

namespace {

std::mutex outLock;
template <typename... A>
void say(const char* format, A... a)
{
    const std::lock_guard<std::mutex> hold(outLock);
    if constexpr (sizeof...(a) == 0)
        std::fputs(format, stdout);
    else
        std::printf(format, a...);
    std::printf("\n");
    std::fflush(stdout);
}

fs::path home()
{
#ifdef _WIN32
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &p)))
        out = p;
    CoTaskMemFree(p);
    return out / "Gardi" / "link-arac";
#else
    const char* h = std::getenv("HOME");
    return fs::path(h ? h : ".") / ".gardi-link";
#endif
}
std::string computer()
{
#ifdef _WIN32
    wchar_t name[256];
    DWORD n = 256;
    if (GetComputerNameExW(ComputerNameDnsHostname, name, &n))
        return utf8(fs::path(name));
#else
    char name[256] = "";
    if (gethostname(name, sizeof name - 1) == 0)
        return name;
#endif
    return "bilgisayar";
}

std::string size(uint64_t n)
{
    char b[32];
    if (n >= 1u << 30)
        std::snprintf(b, sizeof b, "%.1f GB", double(n) / (1u << 30));
    else if (n >= 1u << 20)
        std::snprintf(b, sizeof b, "%.1f MB", double(n) / (1u << 20));
    else
        std::snprintf(b, sizeof b, "%.0f KB", double(n) / 1024);
    return b;
}
const char* text(Outcome::How h)
{
    switch (h) {
    case Outcome::Ok: return "tamam";
    case Outcome::Partial: return "bir kısmı alınamadı";
    case Outcome::Cancelled: return "vazgeçildi";
    case Outcome::NoSpace: return "karşıda yer yok";
    case Outcome::Refused: return "karşı taraf kabul etmedi";
    case Outcome::Failed: return "olmadı";
    }
    return "";
}

struct Args {
    std::vector<std::string> all;
    size_t at = 0;
    std::string next() { return at < all.size() ? all[at++] : std::string(); }
    bool take(const char* name)
    {
        if (at < all.size() && all[at] == name)
            return ++at;
        return false;
    }
};

struct State {
    std::mutex lock;
    std::condition_variable wake;
    std::vector<Found> found;
    std::optional<Failure> paired;
    std::vector<std::pair<TransferId, Outcome>> finished;
    std::map<TransferId, std::chrono::steady_clock::time_point> told, began;

    template <typename F>
    bool wait(std::chrono::milliseconds limit, F f)
    {
        std::unique_lock<std::mutex> hold(lock);
        return wake.wait_for(hold, limit, f);
    }
};

int look(Args& args, Station& station, std::atomic<ScreenViewer*>& shown, const std::function<bool()>& linked)
{
#ifdef _WIN32
    const int seconds = std::max(1, std::atoi(args.next().c_str()));
    const std::string file = args.next();
    if (!linked())
        return 1;
    std::mutex lock;
    std::shared_ptr<const Picture> last;
    int frames = 0, delays = 0, moves = 0;
    ScreenState state = ScreenState::Failed;
    ScreenViewer::Events e;
    e.picture = [&](std::shared_ptr<const Picture> p, int delay) {
        const std::lock_guard<std::mutex> hold(lock);
        last = std::move(p);
        ++frames;
        delays += delay;
    };
    e.state = [&](ScreenState s, Size) {
        const std::lock_guard<std::mutex> hold(lock);
        state = s;
    };
    e.pointer = [&](const Pointer&) {
        const std::lock_guard<std::mutex> hold(lock);
        ++moves;
    };
    auto viewer = std::make_unique<ScreenViewer>(station.links()[0].key, [&](const Key& k, const Bytes& b) { return station.screen(k, b); }, windowsDecoder, e);
    shown = viewer.get();
    viewer->show({kMaxSide, kMaxSide});
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    shown = nullptr;
    std::this_thread::sleep_for(100ms);
    viewer.reset();
    const std::lock_guard<std::mutex> hold(lock);
    say("Ekran: durum %d, %dx%d, %d kare, ortalama gecikme %d ms, imleç %d kez", int(state), last ? last->w : 0, last ? last->h : 0, frames, frames ? delays / frames : 0, moves);
    if (!last)
        return 1;
    if (!file.empty()) {
        BITMAPFILEHEADER f{};
        BITMAPINFOHEADER i{sizeof i, last->w, -last->h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
        f.bfType = 0x4D42;
        f.bfOffBits = sizeof f + sizeof i;
        f.bfSize = DWORD(f.bfOffBits + last->px.size());
        std::ofstream out(pathOf(file), std::ios::binary);
        out.write(reinterpret_cast<const char*>(&f), sizeof f).write(reinterpret_cast<const char*>(&i), sizeof i).write(reinterpret_cast<const char*>(last->px.data()), std::streamsize(last->px.size()));
    }
    return state == ScreenState::Showing ? 0 : 1;
#else
    (void)args, (void)station, (void)shown, (void)linked;
    say("Bu yalnızca Windows'ta var.");
    return 1;
#endif
}

Station::Events eventsFor(State& s)
{
    Station::Events e;
    e.code = [](const std::string& c) {
        if (c.empty())
            say("Eşleşme kapandı.");
        else
            say("Kod: %s", c.c_str());
    };
    e.found = [&s](const std::vector<Found>& f) {
        const std::lock_guard<std::mutex> hold(s.lock);
        s.found = f;
        s.wake.notify_all();
    };
    e.paired = [&s](const std::optional<Peer>& p, Failure f) {
        if (p)
            say("Eşleşti: %s", p->name.c_str());
        else
            say("Eşleşme olmadı: %s", gardi::text(f));
        const std::lock_guard<std::mutex> hold(s.lock);
        s.paired = f;
        s.wake.notify_all();
    };
    e.linked = [](const Linked& l) { say("Bağlandı: %s", l.name.c_str()); };
    e.unlinked = [](const Key&, Failure f) { say("Bağlantı koptu: %s", gardi::text(f)); };
    e.progress = [&s](const Progress& p) {
        const auto now = std::chrono::steady_clock::now();
        {
            const std::lock_guard<std::mutex> hold(s.lock);
            s.began.try_emplace(p.id, now);
            auto& last = s.told[p.id];
            if (now - last < 1s)
                return;
            last = now;
        }
        say("%s %s: %s / %s", p.incoming ? "Geliyor" : "Gidiyor", p.name.c_str(), size(p.done).c_str(), size(p.bytes).c_str());
    };
    e.finished = [&s](const Progress& p, const Outcome& o) {
        double seconds = 0;
        {
            const std::lock_guard<std::mutex> hold(s.lock);
            if (const auto it = s.began.find(p.id); it != s.began.end())
                seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - it->second).count();
        }
        say("%s %s: %s (%u dosya, %s, %.1f sn)", p.incoming ? "Geldi" : "Gitti", p.name.c_str(), text(o.how), o.saved, size(p.bytes).c_str(), seconds);
        for (const std::string& m : o.missed)
            say("  alınamadı: %s", m.c_str());
        for (const fs::path& at : o.places)
            say("  -> %s", utf8(at).c_str());
        const std::lock_guard<std::mutex> hold(s.lock);
        s.finished.emplace_back(p.id, o);
        s.wake.notify_all();
    };
    e.input = [](const Key&, const std::string& line) { say("Cevap: %s", line.c_str()); };
    e.note = [](const Key&, const std::string& title, const Bytes& b) { say("Haber: %s %s", title.c_str(), std::string(b.begin(), b.end()).c_str()); };
    return e;
}

std::string ask(const char* question)
{
    std::printf("%s", question);
    std::fflush(stdout);
    std::string line;
    std::getline(std::cin, line);
    return line;
}

int usage()
{
    say("gardi-link ara\ngardi-link esles <adres[:kapi]> <kod>\ngardi-link gonder <dosya ya da klasor>...\ngardi-link bekle\ngardi-link dinle\ngardi-link liste\ngardi-link unut <numara>\n\n"
        "Seçenekler, en başta: --veri <klasör>  --gelen <klasör>  --her-yer");
    return 2;
}

int run(Args args)
{
    Station::Options o;
    o.data = home();
    fs::path incoming;
    bool wide = false;
    for (;;) {
        if (args.take("--veri"))
            o.data = pathOf(args.next());
        else if (args.take("--gelen"))
            incoming = pathOf(args.next());
        else if (args.take("--her-yer"))
            wide = true;
        else
            break;
    }
    if (incoming.empty())
        incoming = o.data / "gelen";
    const std::string command = args.next();
    o.name = computer();
    o.version = "arac";
    o.folder = [incoming](Cargo c) {
        std::error_code e;
        fs::create_directories(incoming, e);
        return c == Cargo::Files ? incoming : fs::path();
    };

    if (command == "liste" || command == "unut") {
        Store store(o.data / "baglanti.gizli");
        const auto peers = store.peers();
        if (command == "unut") {
            const size_t n = size_t(std::atoi(args.next().c_str()));
            if (n < 1 || n > peers.size())
                return usage();
            return store.remove(peers[n - 1].key) ? 0 : 1;
        }
        for (size_t i = 0; i < peers.size(); ++i)
            say("%zu  %s  %s", i + 1, peers[i].name.c_str(), peers[i].address.c_str());
        if (peers.empty())
            say("Eşleşilmiş bilgisayar yok.");
        return 0;
    }

    State s;
    if (command == "dinle") {
        o.listen = true;
        Station station(o, eventsFor(s));
        if (!station.listening()) {
            say("%u numaralı kapı açılamadı: başka bir program (Karşılayıcı?) kullanıyor.", unsigned(kPort));
            return 1;
        }
        say("Dinliyorum. Gelenler: %s\nÇıkmak için Ctrl+C.", utf8(incoming).c_str());
        if (station.store().peers().empty())
            station.openPairing();
        for (;;) {
            const std::string line = ask("");
            if (!std::cin)
                std::this_thread::sleep_for(1h);
            if (line == "kod")
                station.openPairing();
        }
    }
    if (command != "ara" && command != "esles" && command != "gonder" && command != "paket" && command != "el" && command != "esitle" && command != "bekle" && command != "ekran")
        return usage();

    std::atomic<Station*> wired{nullptr};
    const auto ready = [&] {
        while (!wired)
            std::this_thread::sleep_for(2ms);
        return wired.load();
    };
    std::unique_ptr<SyncMaster> sync;
    std::atomic<ScreenViewer*> viewer{nullptr};
    Station::Events events = eventsFor(s);
    if (command == "esitle") {
        sync = std::make_unique<SyncMaster>(o.data, computer(),
                                            SyncWire{[&](const Key& k, const Bytes& b) { return ready()->sync(k, b); },
                                                     [&](const Key& k, const fs::path& r, const std::vector<std::string>& p, const std::string& top) { return ready()->sendInside(k, r, p, top); },
                                                     [&](const TransferId& id) { ready()->cancel(id); }},
                                            nullptr);
        o.folder = [&](Cargo c) { return c == Cargo::Sync ? sync->folder() : fs::path(); };
        events.linked = [&](const Linked& l) { sync->linked(l.key, l.name); };
        events.unlinked = [&](const Key& k, Failure) { sync->unlinked(k); };
        events.sync = [&](const Key& k, const Bytes& b) { sync->heard(k, b); };
        events.finished = [&](const Progress& p, const Outcome& x) { sync->finished(p, x); };
        events.progress = nullptr;
    }
    events.screen = [&](const Key& k, const Bytes& b) {
        if (ScreenViewer* v = viewer)
            v->heard(k, b);
    };
    Station station(o, std::move(events));
    wired = &station;
    if (!station.store().saved()) {
        say("Kimliğimi diske yazamadım: %s", utf8(o.data).c_str());
        return 1;
    }
    const auto paired = [&] {
        s.wait(20s, [&] { return s.paired.has_value(); });
        const std::lock_guard<std::mutex> hold(s.lock);
        return s.paired == Failure::None;
    };
    if (command == "esles") {
        std::string host = args.next();
        uint16_t port = kPort;
        if (const size_t at = host.rfind(':'); at != std::string::npos && host.find(':') == at) {
            port = uint16_t(std::atoi(host.c_str() + at + 1));
            host = host.substr(0, at);
        }
        const auto to = Address::parse(host, port);
        const std::string code = args.next();
        if (!to || code.empty())
            return usage();
        station.pair(*to, code, true);
        return paired() ? 0 : 1;
    }
    if (command == "ara") {
        for (const Adapter& a : adapters())
            say("Ağ kartı: %s (%s)", a.name.c_str(), a.cable() ? "kablo, burada arıyorum" : !a.real ? "sanal" : a.wired ? "ağ" : "kablosuz");
        say(wide ? "Bütün ağlarda arıyorum..." : "Kabloda arıyorum...");
        if (!wide)
            station.search(true);
        for (int i = 0; i < 15; ++i) {
            if (wide)
                station.searchWide();
            if (s.wait(2s, [&] { return !s.found.empty(); }))
                break;
            if (const auto links = station.links(); i >= 1 && !links.empty()) {
                for (const Linked& l : links)
                    say("Zaten eşleşik ve bağlı: %s. Doğrudan gönderebilirsin: gardi-link gonder <dosya>", l.name.c_str());
                say("Başka bir bilgisayar eklemek için oradaki Karşılayıcı kod gösteriyor olmalı.");
                return 0;
            }
        }
        std::vector<Found> found;
        {
            const std::lock_guard<std::mutex> hold(s.lock);
            found = s.found;
        }
        station.search(false);
        if (found.empty()) {
            say("Kimse cevap vermedi. Öbür bilgisayarda Karşılayıcı açık mı, kod gösteriyor mu?");
            return 1;
        }
        for (size_t i = 0; i < found.size(); ++i)
            say("%zu  %s  %s", i + 1, found[i].name.c_str(), found[i].at.text().c_str());
        size_t pick = 1;
        if (found.size() > 1)
            pick = size_t(std::atoi(ask("Hangisi? ").c_str()));
        if (pick < 1 || pick > found.size())
            return 1;
        const std::string code = ask("Öbür ekrandaki kod: ");
        station.pair(found[pick - 1].at, code, wide);
        return paired() ? 0 : 1;
    }

    const auto peers = station.store().peers();
    if (peers.empty()) {
        say("Önce eşleşin: gardi-link ara");
        return 1;
    }
    if (command == "el") {
        if (!s.wait(20s, [&] { return !station.links().empty(); }))
            return 1;
        while (args.at < args.all.size()) {
            const std::string line = args.next();
            if (line.rfind("bekle ", 0) == 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(line.c_str() + 6)));
            else if (!station.input(station.links().empty() ? Key{} : station.links()[0].key, line))
                return 1;
        }
        std::this_thread::sleep_for(300ms); // cevap
        return 0;
    }
    if (command == "ekran")
        return look(args, station, viewer, [&] { return s.wait(20s, [&] { return !station.links().empty(); }); });
    if (command == "esitle") {
        std::error_code e;
        const fs::path folder = fs::absolute(pathOf(args.next()), e);
        std::string name = args.next();
        if (name.empty())
            name = utf8(folder.filename());
        PairId id{};
        for (const SyncPair& p : sync->pairs())
            if (p.folder == folder)
                id = p.id;
        if (id == PairId{}) {
            if (const std::string why = folderProblem(folder, {}); !why.empty()) {
                say("%s", why.c_str());
                sync->stop();
                return 1;
            }
            id = sync->add(peers.back().key, name, folder, Flow::Both);
        }
        SyncState state;
        int calm = 0;
        for (int i = 0; i < 1200 && calm < 10; ++i) { // en çok iki dakika
            std::this_thread::sleep_for(100ms);
            state = sync->state(id);
            calm = state.phase == SyncState::Done || state.phase == SyncState::Held || state.phase == SyncState::Failed ? calm + 1 : 0;
        }
        sync->stop();
        const char* words[] = {"bekliyor", "bakıyor", "taşıyor", "tamam", "çok silme var, onay bekliyor", "olmadı"};
        say("Eşitleme %s: %d dosya, orada %s%s%s", words[state.phase], state.files, state.there.c_str(), state.trouble.empty() ? "" : ": ", state.trouble.c_str());
        return state.phase == SyncState::Done ? 0 : 1;
    }
    if (command == "bekle") {
        say("Bekliyorum. Gelenler: %s\nÇıkmak için Ctrl+C.", utf8(incoming).c_str());
        for (;;)
            std::this_thread::sleep_for(1h);
    }
    std::vector<fs::path> items;
    while (args.at < args.all.size())
        items.push_back(pathOf(args.next()));
    std::vector<std::string> skipped;
    const auto id = items.empty() ? std::nullopt : station.send(peers.back().key, items, command == "paket" ? Cargo::Package : Cargo::Files, &skipped);
    for (const std::string& name : skipped)
        say("Gitmeyecek (okunamıyor ya da bir bağ): %s", name.c_str());
    if (!id) {
        say("Gönderilecek bir şey bulamadım.");
        return 1;
    }
    say("%s bekleniyor...", peers.back().name.c_str());
    std::unique_lock<std::mutex> hold(s.lock);
    s.wake.wait(hold, [&] { return !s.finished.empty(); });
    return s.finished[0].second.how == Outcome::Ok ? 0 : 1;
}

} // namespace

#ifdef _WIN32
int main()
{
    SetConsoleOutputCP(CP_UTF8);
    Args args;
    int n = 0;
    if (wchar_t** v = CommandLineToArgvW(GetCommandLineW(), &n)) {
        for (int i = 1; i < n; ++i)
            args.all.push_back(utf8(fs::path(v[i])));
        LocalFree(v);
    }
    return run(args);
}
#else
int main(int argc, char** argv) { return run({std::vector<std::string>(argv + 1, argv + argc)}); }
#endif
