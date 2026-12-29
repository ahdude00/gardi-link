// İki bilgisayar tek süreçte: gerçek soketler, gerçek dosyalar. Arada bir vekil (proxy) kabloyu çeker, trafiği bozar.
#include "Station.h"
#include "Test.h"

#include <chrono>
#include <fstream>
#include <iterator>

using namespace gardi;
using namespace std::chrono_literals;

static fs::path root;

template <typename F>
static bool until(F f, std::chrono::milliseconds limit = 15000ms)
{
    for (const auto end = std::chrono::steady_clock::now() + limit; std::chrono::steady_clock::now() < end; std::this_thread::sleep_for(5ms))
        if (f())
            return true;
    return f();
}

struct Pc {
    std::mutex lock;
    std::string code;
    std::vector<Found> found;
    std::vector<Failure> paired;
    std::vector<Failure> unlinked;
    std::vector<std::pair<Progress, Outcome>> finished;
    std::vector<std::pair<std::string, Bytes>> notes;
    std::vector<std::string> inputs;
    std::vector<Bytes> clips;
    uint64_t most = 0; // bildirilen en ileri nokta
    int links = 0;
    std::atomic<bool> refuse{false};
    fs::path dir;
    std::unique_ptr<Station> station;

    Pc(const std::string& name, bool listen, std::vector<Address> also = {}) : dir(root / name) { open(name, listen, std::move(also)); }
    void open(const std::string& name, bool listen, std::vector<Address> also)
    {
        fs::create_directories(dir / "gelen");
        Station::Options o;
        o.data = dir / "veri";
        o.name = name;
        o.version = "1.2.3";
        o.listen = listen;
        o.port = 0;
        o.cables = false;
        o.also = std::move(also);
        o.folder = [this](Cargo c) { return refuse || c == Cargo::Package ? fs::path() : dir / "gelen"; };
        Station::Events e;
        const auto with = [this](auto f) { const std::lock_guard<std::mutex> hold(lock); f(); };
        e.code = [=](const std::string& c) { with([&] { code = c; }); };
        e.found = [=](const std::vector<Found>& f) { with([&] { found = f; }); };
        e.paired = [=](const std::optional<Peer>& p, Failure f) { with([&] { CHECK(p.has_value() == (f == Failure::None)); paired.push_back(f); }); };
        e.linked = [=](const Linked& l) { with([&] { CHECK(l.version == "1.2.3"); ++links; }); };
        e.unlinked = [=](const Key&, Failure f) { with([&] { unlinked.push_back(f); }); };
        e.progress = [=](const Progress& p) { with([&] { CHECK(p.done <= p.bytes); most = std::max(most, p.done); }); };
        e.finished = [=](const Progress& p, const Outcome& x) { with([&] { finished.emplace_back(p, x); }); };
        e.clip = [=](const Key&, Bytes all) { with([&] { clips.push_back(std::move(all)); }); };
        e.input = [=](const Key&, const std::string& line) { with([&] { inputs.push_back(line); }); };
        e.note = [=](const Key&, const std::string& t, const Bytes& b) { with([&] { notes.emplace_back(t, b); }); };
        station = std::make_unique<Station>(std::move(o), std::move(e));
    }
    template <typename F>
    auto get(F f)
    {
        const std::lock_guard<std::mutex> hold(lock);
        return f();
    }
    size_t done() { return get([&] { return finished.size(); }); }
    std::string shownCode() { return get([&] { return code; }); }
    Address address() const { return Address::v4(0x7f000001, station->port()); }
};

// Karşıya aynen aktarır; istenince keser, susturur ya da bir baytı bozar
struct Proxy {
    Socket door;
    uint16_t port = 0;
    Address target;
    std::atomic<bool> stop{false}, cut{false}, mute{false};
    std::atomic<int64_t> cutAfter{-1}, flipAt{-1};
    std::atomic<int> passed{0};
    std::thread thread;
    std::vector<std::thread> pipes;

    explicit Proxy(const Address& to) : target(to)
    {
        door = Socket::listen(0, &port);
        thread = std::thread([this] {
            while (!stop)
                if (door.waitReadable(50)) {
                    auto a = std::make_shared<Socket>(door.accept(nullptr));
                    auto b = std::make_shared<Socket>(Socket::connect(target, 2000, stop));
                    if (!a->valid() || !b->valid())
                        continue;
                    ++passed;
                    pipes.emplace_back([=] { pump(a, b, true); });
                    pipes.emplace_back([=] { pump(b, a, false); });
                }
        });
    }
    void pump(std::shared_ptr<Socket> from, std::shared_ptr<Socket> to, bool forward)
    {
        Bytes b(64 * 1024);
        while (!stop && !cut) {
            if (!from->waitReadable(20))
                continue;
            const int n = from->read(b.data(), b.size());
            if (n == -2)
                continue;
            if (n <= 0)
                break;
            if (mute)
                continue;
            if (forward) {
                if (const int64_t at = flipAt; at >= 0) {
                    if (at < n) {
                        b[size_t(at)] ^= 1;
                        flipAt = -1;
                    } else {
                        flipAt = at - n;
                    }
                }
                if (const int64_t left = cutAfter; left >= 0) {
                    cutAfter = left - n;
                    if (left - n < 0) {
                        cutAfter = -1;
                        break;
                    }
                }
            }
            if (!to->writeAll(b.data(), size_t(n), 3000))
                break;
        }
        from->stop();
        to->stop();
    }
    ~Proxy()
    {
        stop = true;
        thread.join();
        for (std::thread& t : pipes)
            t.join();
    }
    Address address() const { return Address::v4(0x7f000001, port); }
};

static void put(const fs::path& p, size_t n, unsigned seed)
{
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    std::string block(1 << 16, 0);
    while (n > 0) {
        for (char& c : block)
            c = char((seed = seed * 1103515245u + 12345u) >> 16);
        f.write(block.data(), std::streamsize(std::min(n, block.size())));
        n -= std::min(n, block.size());
    }
}
static std::string content(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}
static bool same(const fs::path& a, const fs::path& b)
{
    if (fs::is_directory(a) != fs::is_directory(b) || !fs::exists(b))
        return false;
    if (!fs::is_directory(a))
        return content(a) == content(b);
    size_t n = 0, m = 0;
    for (const auto& e : fs::directory_iterator(a)) {
        ++n;
        if (!same(e.path(), b / e.path().filename()))
            return false;
    }
    for (const auto& e : fs::directory_iterator(b))
        (void)e, ++m;
    return n == m;
}
static size_t count(const fs::path& dir)
{
    return size_t(std::distance(fs::directory_iterator(dir), fs::directory_iterator()));
}

static Address none() { return Address::v4(0x7f000001, 1); }

static bool join(Pc& a, Pc& b, const Address& at) // a arar, b dinler
{
    b.station->openPairing();
    const std::string code = b.shownCode();
    CHECK(code.size() == 6 && code.find_first_not_of("0123456789") == std::string::npos);
    const size_t before = a.get([&] { return a.paired.size(); });
    a.station->pair(at, code.substr(0, 3) + " " + code.substr(3), true);
    CHECK(until([&] { return a.get([&] { return a.paired.size(); }) > before; }));
    CHECK(until([&] { return a.station->links().size() == 1 && b.station->links().size() == 1; }));
    return a.get([&] { return a.paired.back() == Failure::None; });
}

static void pairing()
{
    Pc b("dinleyen1", true);
    Pc a("arayan1", false, {Address::v4(0x7f000001, b.station->port())});
    CHECK(b.station->listening() && !a.station->listening());

    // Eşleşme ekranı kapalı
    a.station->pair(b.address(), "123456");
    CHECK(until([&] { return a.get([&] { return a.paired.size(); }) == 1; }));
    CHECK(a.get([&] { return a.paired[0]; }) == Failure::PairingClosed);
    a.station->search(true);
    std::this_thread::sleep_for(1500ms);
    CHECK(a.get([&] { return a.found.empty(); }));

    // Açılınca görünür; üç yanlış kodda kod değişir, eski kod artık geçmez
    b.station->openPairing();
    const std::string first = b.shownCode();
    CHECK(until([&] { return a.get([&] { return a.found.size() == 1 && a.found[0].name == "dinleyen1" && a.found[0].at.port == b.station->port(); }); }));
    const std::string wrong = first == "000000" ? "000001" : "000000";
    for (int i = 0; i < 3; ++i) {
        a.station->pair(b.address(), wrong);
        CHECK(until([&] { return a.get([&] { return a.paired.size(); }) == size_t(i + 2); }));
        CHECK(a.get([&] { return a.paired.back(); }) == Failure::WrongCode);
    }
    CHECK(until([&] { return b.shownCode() != first; }));
    CHECK(!b.shownCode().empty());
    CHECK(a.station->store().peers().empty() && b.station->store().peers().empty());

    CHECK(join(a, b, b.address()));
    CHECK(until([&] { return b.shownCode().empty(); })); // tek kullanımlık
    CHECK(a.station->store().peers().size() == 1 && b.station->store().peers().size() == 1);
    CHECK(a.station->store().peers()[0].name == "dinleyen1" && b.station->store().peers()[0].name == "arayan1");
    CHECK(a.station->store().peers()[0].finder == b.station->store().peers()[0].finder);
    const Key kb = b.station->store().own(), ka = a.station->store().own();
    CHECK(a.station->links()[0].key == kb && b.station->links()[0].key == ka);

    // Haber iki yöne
    CHECK(a.station->note(kb, "merhaba", {1, 2, 3}) && b.station->note(ka, "selam"));
    CHECK(until([&] { return a.get([&] { return a.notes.size() == 1; }) && b.get([&] { return b.notes.size() == 1; }); }));
    Bytes big(20 * 1024 * 1024 + 5);
    for (size_t i = 0; i < big.size(); ++i)
        big[i] = uint8_t(i * 31 >> 7);
    const std::atomic<bool> go{false}, cancelled{true};
    CHECK(!a.station->clip(kb, big, cancelled) && !a.station->clip(kb, {}, go));
    CHECK(a.station->clip(kb, big, go) && a.station->clip(kb, {9}, go) && b.station->clip(ka, {1, 2}, go));
    CHECK(until([&] { return b.get([&] { return b.clips.size() == 2; }) && a.get([&] { return a.clips.size() == 1; }); }));
    CHECK(b.get([&] { return b.clips[0] == big && b.clips[1] == Bytes{9}; }));
    for (int i = 0; i < 2000; ++i)
        CHECK(a.station->input(kb, "m " + std::to_string(i) + " 0"));
    CHECK(b.station->input(ka, "don 5"));
    CHECK(until([&] { return b.get([&] { return b.inputs.size() == 2000; }) && a.get([&] { return a.inputs.size() == 1; }); }));
    CHECK(b.get([&] { return b.inputs.back() == "m 1999 0"; })); // sırayla, eksiksiz
    CHECK(b.get([&] { return b.notes[0].first == "merhaba" && b.notes[0].second == Bytes{1, 2, 3}; }));

    // Dinleyen kapanıp aynı kapıda yeniden açılır: kodsuz, kendiliğinden
    CHECK(a.station->allow(kb, 5));
    b.station.reset();
    CHECK(until([&] { return a.station->links().empty(); }));
    Pc* again = &b;
    const uint16_t old = a.station->store().peers()[0].address.empty() ? uint16_t(0) : uint16_t(std::stoi(a.station->store().peers()[0].address.substr(10)));
    Station::Options o;
    o.data = again->dir / "veri";
    o.name = "yeni ad";
    o.version = "1.2.3";
    o.listen = true;
    o.port = old;
    o.folder = [](Cargo) { return fs::path(); };
    again->station = std::make_unique<Station>(o, Station::Events{});
    CHECK(until([&] { return a.station->links().size() == 1; }));
    CHECK(until([&] { return a.station->store().peers()[0].name == "yeni ad"; }));
    CHECK(a.station->store().peers()[0].allowed == 5);

    // Unutan taraf: karşıya söyler, bir daha bağlanılmaz
    CHECK(again->station->forget(ka));
    CHECK(until([&] { return a.get([&] { return !a.unlinked.empty() && a.unlinked.back() == Failure::NotPaired; }); }));
    std::this_thread::sleep_for(2500ms);
    CHECK(a.station->links().empty());
}

static void manyWrong()
{
    Pc b("dinleyen2", true), a("arayan2", false);
    b.station->openPairing();
    int tries = 0;
    for (; tries < 40 && !b.shownCode().empty(); ++tries) {
        const std::string wrong = b.shownCode() == "000000" ? "000001" : "000000";
        const size_t before = a.get([&] { return a.paired.size(); });
        a.station->pair(b.address(), wrong);
        CHECK(until([&] { return a.get([&] { return a.paired.size(); }) > before; }));
        std::this_thread::sleep_for(20ms);
    }
    CHECK(tries == 15); // 5 kod, her birine 3 deneme
    CHECK(b.station->store().peers().empty());
}

static void files()
{
    Pc b("dinleyen3", true), a("arayan3", false, {none()});
    CHECK(join(a, b, b.address()));
    const Key kb = b.station->store().own(), ka = a.station->store().own();

    const fs::path from = root / "kaynak";
    put(from / "Tatil/IMG 1.jpg", 300000, 1);
    put(from / "Tatil/alt/çiğ köfte 🎉.pdf", 5 << 20, 2);
    put(from / "Tatil/alt/bos.txt", 0, 0);
    fs::create_directories(from / "Tatil/bos klasor");
    for (int i = 0; i < 200; ++i)
        put(from / "Tatil/cok" / fs::u8path(std::to_string(i) + ".txt"), size_t(i), unsigned(i));
    put(from / "rapor.pdf", 60 * 1024, 3); // tam bir parça
#ifndef _WIN32
    fs::create_symlink("/etc", from / "Tatil/bag");
#endif
    const auto stamp = fs::file_time_type::clock::now() - std::chrono::hours(1000);
    fs::last_write_time(from / "rapor.pdf", stamp);
    put(b.dir / "gelen/rapor.pdf", 10, 9);
    const std::string mine = content(b.dir / "gelen/rapor.pdf");

    std::vector<std::string> skipped;
    CHECK(a.station->send(kb, {from / "Tatil", from / "rapor.pdf"}, Cargo::Files, &skipped));
#ifndef _WIN32
    CHECK(skipped == std::vector<std::string>{"Tatil/bag"});
#endif
    CHECK(until([&] { return a.done() == 1 && b.done() == 1; }));
#ifndef _WIN32
    fs::remove(from / "Tatil/bag"); // izlenmedi, gitmedi
#endif
    for (Pc* p : {&a, &b}) {
        const auto [info, x] = p->get([&] { return p->finished[0]; });
        CHECK(info.peer == (p == &a ? b : a).station->store().own()); // iki yan da kiminle olduğunu bilir
        CHECK(x.how == Outcome::Ok && x.missedCount == 0 && x.saved == 204);
        CHECK(info.items == 2 && info.files == 204 && info.name == "Tatil");
    }
    CHECK(same(from / "Tatil", b.dir / "gelen/Tatil"));
    CHECK(content(b.dir / "gelen/rapor.pdf") == mine); // var olanın üstüne yazılmadı
    CHECK(same(from / "rapor.pdf", b.dir / "gelen/rapor (2).pdf"));
    const auto off = fs::last_write_time(b.dir / "gelen/rapor (2).pdf") - stamp;
    CHECK(off < 3s && off > -3s);
    CHECK(count(b.dir / "gelen") == 3); // ara klasör kalmadı

    // Aynı anda iki yönde büyük dosyalar: kimse kimseyi kilitlemez
    put(from / "buyuk1.bin", 40 << 20, 4);
    put(from / "buyuk2.bin", 40 << 20, 5);
    CHECK(a.station->send(kb, {from / "buyuk1.bin"}) && b.station->send(ka, {from / "buyuk2.bin"}));
    CHECK(until([&] { return a.done() == 3 && b.done() == 3; }, 60000ms));
    CHECK(same(from / "buyuk1.bin", b.dir / "gelen/buyuk1.bin") && same(from / "buyuk2.bin", a.dir / "gelen/buyuk2.bin"));

    // Karşısı kabul etmiyor
    b.refuse = true;
    CHECK(a.station->send(kb, {from / "rapor.pdf"}));
    CHECK(until([&] { return a.done() == 4; }));
    CHECK(a.get([&] { return a.finished.back().second.how; }) == Outcome::Refused);
    b.refuse = false;

    // Gönderenin vazgeçmesi, alanın vazgeçmesi
    put(from / "dev.bin", 300 << 20, 6);
    for (Pc* who : {&a, &b}) {
        const size_t before = a.done(), theirs = b.done();
        a.get([&] { a.most = 0; });
        const auto id = a.station->send(kb, {from / "dev.bin"});
        CHECK(until([&] { return a.get([&] { return a.most > 0; }); }));
        who->station->cancel(*id);
        CHECK(until([&] { return a.done() == before + 1 && b.done() == theirs + 1; }));
        CHECK(a.get([&] { return a.finished.back().second.how; }) == Outcome::Cancelled);
        CHECK(!fs::exists(b.dir / "gelen/dev.bin") && count(b.dir / "gelen") == 4);
    }

    // Gönderirken değişen dosya yarım yamalak konmaz
    const size_t before = a.done();
    a.get([&] { a.most = 0; });
    CHECK(a.station->send(kb, {from / "dev.bin", from / "rapor.pdf"}));
    CHECK(until([&] { return a.get([&] { return a.most > 0; }); }));
    std::ofstream(from / "dev.bin", std::ios::app) << "x";
    CHECK(until([&] { return a.done() == before + 1; }, 60000ms));
    const Outcome x = a.get([&] { return a.finished.back().second; });
    CHECK(x.how == Outcome::Partial && x.saved == 1 && x.missedCount == 1 && x.missed == std::vector<std::string>{"dev.bin"});
    CHECK(!fs::exists(b.dir / "gelen/dev.bin") && fs::exists(b.dir / "gelen/rapor (3).pdf"));
    CHECK(count(b.dir / "gelen") == 5);
    CHECK(!a.station->send(kb, {root / "yok"}));
    fs::remove(from / "dev.bin");
}

static void broken()
{
    Pc b("dinleyen4", true);
    Proxy cable(b.address());
    Pc a("arayan4", false);
    CHECK(join(a, b, cable.address()));
    const Key kb = b.station->store().own();
    const fs::path from = root / "kaynak4";
    put(from / "Film/1.bin", 30 << 20, 7);
    put(from / "Film/2.bin", 70 << 20, 8);
    for (int i = 0; i < 50; ++i)
        put(from / "Film/k" / fs::u8path(std::to_string(i)), 1000, unsigned(i));

    // Kablo aktarımın ortasında iki kez kopar; bir keresinde bir bayt bozulur
    cable.cutAfter = 50 << 20;
    CHECK(a.station->send(kb, {from / "Film"}));
    CHECK(until([&] { return cable.passed == 2; }, 30000ms));
    cable.flipAt = 10 << 20;
    CHECK(until([&] { return cable.passed == 3; }, 40000ms));
    CHECK(until([&] { return a.done() == 1 && b.done() == 1; }, 60000ms));
    CHECK(b.get([&] { return b.finished[0].second.how == Outcome::Ok && b.finished[0].second.saved == 52; }));
    CHECK(same(from / "Film", b.dir / "gelen/Film") && count(b.dir / "gelen") == 1);
    CHECK(a.get([&] { return a.unlinked.size() >= 2; }));

    // Ses kesilir ama bağlantı kapanmaz (çekilen kablo): iki taraf da birkaç saniyede fark eder
    cable.mute = true;
    const auto start = std::chrono::steady_clock::now();
    CHECK(until([&] { return a.station->links().empty() && b.station->links().empty(); }, 12000ms));
    CHECK(std::chrono::steady_clock::now() - start < 10s);
    cable.mute = false;
    CHECK(until([&] { return a.station->links().size() == 1; }, 25000ms));
}

static void strangers()
{
    Pc b("dinleyen5", true), a("arayan5", false), c("yabanci5", false), d("dinleyen5b", true);
    CHECK(join(a, b, b.address()));
    const std::atomic<bool> go{false};
    const Key kb = b.station->store().own();

    // Eşleşmemiş biri: el sıkışır ama "tanımıyorum" yanıtını alır
    const auto o = Channel::connect(b.address(), c.station->store().secret(), kb, go);
    CHECK(o.channel);
    std::optional<Bye> why;
    std::atomic<bool> ended{false};
    if (o.channel) {
        o.channel->start([](Msg, Reader&) {}, [&](std::optional<Bye> x) { why = x; ended = true; });
        CHECK(until([&] { return bool(ended); }));
        CHECK(why == Bye::NotPaired);
    }
    // Başkası onun yerine geçmiş: kimliğimizi söylemeden vazgeçeriz
    CHECK(Channel::connect(d.address(), a.station->store().secret(), kb, go).failure == Failure::WrongPeer);
    CHECK(b.station->links().size() == 1);

    // Çöp gönderen, susan ve başka sürüm konuşan bağlantılar
    for (const Bytes& junk : {bytesOf("GET / HTTP/1.1\r\n\r\n"), Bytes(5000, 0xff), Bytes{'G', 'R', 'D', 'L', 1, 1, 0xff, 0xff}, Bytes{'G', 'R', 'D', 'L', 1, 9}, Bytes{}}) {
        const Socket s = Socket::connect(b.address(), 1000, go);
        CHECK(s.valid());
        s.writeAll(junk.data(), junk.size(), 1000);
    }
    const Socket s = Socket::connect(b.address(), 1000, go);
    const Bytes future{'G', 'R', 'D', 'L', 99, 1};
    s.writeAll(future.data(), future.size(), 1000);
    Bytes reply(6);
    CHECK(until([&] { return s.waitReadable(10) && s.read(reply.data(), 6) == 6; }));
    CHECK(reply[4] == kProtocol && reply[5] == uint8_t(Greeting::OtherVersion));
    CHECK(b.station->links().size() == 1);
}

// Aynı kimlikle iki program açık kalırsa sırayla birbirini düşürüp durmamalı; kapanan kendi kapanışını kopma diye duyurmamalı
static void twins()
{
    Pc b("dinleyen8", true), a("arayan8", false);
    CHECK(join(a, b, b.address()));
    std::this_thread::sleep_for(300ms);
    a.station.reset();
    CHECK(a.get([&] { return a.unlinked.empty(); }));
    b.get([&] { b.links = 0; });
    a.open("arayan8", false, {});
    CHECK(until([&] { return a.station->links().size() == 1 && b.get([&] { return b.links == 1; }); })); // öbür yan biraz sonra duyar
    a.get([&] { a.links = 0; });
    b.get([&] { b.links = 0; });
    Pc c("arayan8b", false);
    c.station.reset();
    fs::copy_file(a.dir / "veri/baglanti.gizli", c.dir / "veri/baglanti.gizli", fs::copy_options::overwrite_existing);
    c.open("arayan8b", false, {});
    CHECK(until([&] { return c.station->links().size() == 1; }));
    CHECK(until([&] { return a.get([&] { return a.unlinked == std::vector<Failure>{Failure::Elsewhere}; }); }));
    std::this_thread::sleep_for(4s);
    CHECK(b.get([&] { return b.links; }) == 1 && c.station->links().size() == 1 && a.station->links().empty());
}

// Eşleşmiş ama kötü niyetli bir gönderen hedefin dışına yazamaz
static void hostile()
{
    Pc b("dinleyen6", true), a("arayan6", false);
    CHECK(join(a, b, b.address()));
    const std::atomic<bool> go{false};
    const Key secret = a.station->store().secret(), kb = b.station->store().own();
    a.station.reset();
    const auto offer = [](const std::vector<std::pair<std::string, bool>>& entries) {
        Writer w;
        w.raw(randomArray<16>()).u8(0).u32(0).u8(1).u16(uint16_t(entries.size()));
        for (const auto& [path, dir] : entries)
            w.u8(dir).u64(3).i64(0).text(path);
        return w.out;
    };
    for (const Bytes& bad : {offer({{"../kacak", false}}), offer({{"a", true}, {"a/../../kacak", false}}), offer({{"yok/dosya", false}}), offer({{"C:/kacak", false}}), Bytes{1, 2, 3}}) {
        auto o = Channel::connect(b.address(), secret, kb, go);
        CHECK(o.channel);
        std::atomic<bool> ended{false}, asked{false};
        o.channel->start([&](Msg t, Reader&) { asked = asked || t == Msg::Want; }, [&](std::optional<Bye>) { ended = true; });
        o.channel->send(Msg::Hello, Writer().text("x").text("1.2.3").text("").out);
        o.channel->send(Msg::Offer, bad);
        CHECK(until([&] { return bool(ended); }));
        CHECK(!asked);
    }
    // Tanışmadan önce gönderilen teklif işlenmez; fazla veri dosyayı büyütmez
    auto o = Channel::connect(b.address(), secret, kb, go);
    std::atomic<int> wants{0};
    std::atomic<int> how{-1};
    o.channel->start([&](Msg t, Reader& r) {
        if (t == Msg::Want)
            ++wants;
        if (t == Msg::Done) {
            r.fixed<16>();
            how = r.u8();
        }
    }, [](std::optional<Bye>) {});
    o.channel->send(Msg::Offer, offer({{"erken", false}}));
    o.channel->send(Msg::Hello, Writer().text("x").text("1.2.3").text("").out);
    const Bytes good = offer({{"uc bayt", false}});
    o.channel->send(Msg::Offer, good);
    CHECK(until([&] { return wants == 1; }));
    const TransferId id = Reader(good).fixed<16>();
    o.channel->send(Msg::Data, Writer().raw(id).u32(0).raw(Bytes(5000, 7)).out);
    o.channel->send(Msg::FileEnd, Writer().raw(id).u32(0).u8(0).raw(Key{}).out);
    CHECK(until([&] { return how >= 0; }));
    CHECK(how == Outcome::Failed);
    CHECK(count(b.dir / "gelen") == 0);
    CHECK(!fs::exists(b.dir / "kacak") && !fs::exists(root / "kacak"));
}

// Gerçek ağ kartları üzerinden bulma; kartı olmayan ya da ağı kapalı yerde atlanır
static void cable()
{
    Pc b("dinleyen7", true);
    Station::Options o;
    o.data = root / "kablo-b";
    o.name = "kablodaki";
    o.listen = true;
    std::mutex lock;
    std::string code;
    std::vector<Found> found;
    Station::Events eb;
    eb.code = [&](const std::string& c) { const std::lock_guard<std::mutex> hold(lock); code = c; };
    Station listener(o, eb);
    if (!listener.listening() || adapters().empty()) {
        std::printf("kablo: atlandi (kapi dolu ya da ag karti yok)\n");
        return;
    }
    Station::Options p;
    p.data = root / "kablo-a";
    p.name = "arayan";
    Station::Events ea;
    ea.found = [&](const std::vector<Found>& f) { const std::lock_guard<std::mutex> hold(lock); if (!f.empty()) found = f; };
    Station caller(p, ea);
    listener.openPairing();
    caller.searchWide();
    const bool ok = until([&] { const std::lock_guard<std::mutex> hold(lock); return !found.empty(); }, 6000ms);
    const std::lock_guard<std::mutex> hold(lock);
    if (!ok) {
        std::printf("kablo: cevap gelmedi\n");
        for (const Adapter& a : adapters())
            std::printf("  %s kablo=%d v4=%zu v6=%d\n", a.name.c_str(), a.cable(), a.v4.size(), a.v6);
#ifdef GARDI_LINK_KABLO_SART
        CHECK(ok);
#endif
        return;
    }
    CHECK(found.size() == 1 && found[0].name == "kablodaki" && found[0].at.port == kPort);
    std::printf("kablo: %s uzerinden bulundu\n", found[0].at.text().c_str());
}

int main(int argc, char** argv)
{
    root = fs::temp_directory_path() / ("gardi-link-" + hex(randomArray<6>()));
    fs::create_directories(root);
    const std::pair<const char*, void (*)()> all[] = {{"pairing", pairing}, {"manyWrong", manyWrong}, {"files", files}, {"broken", broken}, {"strangers", strangers}, {"hostile", hostile}, {"twins", twins}, {"cable", cable}};
    for (const auto& [name, run] : all) {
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
    return finish("station");
}
