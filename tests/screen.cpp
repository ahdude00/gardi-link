// Uzak ekran: ekranı alan ve videoyu çeviren parçalar burada taklittir; geri kalanı (akış, sıra, kopma, boy) gerçektir.
// Windows'ta gerçek çevirici ve gerçek ekran da denenir.
#include "Screen.h"
#include "Test.h"

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <random>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace gardi;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

template <typename F>
static bool until(F f, std::chrono::milliseconds limit = 10000ms)
{
    for (const auto end = Clock::now() + limit; Clock::now() < end; std::this_thread::sleep_for(2ms))
        if (f())
            return true;
    return f();
}

static void fill(Picture& p, Box b, int blue, int green, int red)
{
    for (int y = b.t; y < b.b; ++y)
        for (int x = b.l; x < b.r; ++x) {
            uint8_t* o = p.px.data() + (size_t(y) * size_t(p.w) + size_t(x)) * 4;
            o[0] = uint8_t(blue), o[1] = uint8_t(green), o[2] = uint8_t(red), o[3] = 255;
        }
}
static int off(const Picture& a, const Picture& b) // en büyük fark
{
    if (a.w != b.w || a.h != b.h)
        return 999;
    int most = 0;
    for (size_t i = 0; i < a.px.size(); ++i)
        if (i % 4 != 3)
            most = std::max(most, std::abs(int(a.px[i]) - int(b.px[i])));
    return most;
}
static double psnr(const Picture& a, const Picture& b)
{
    if (a.w != b.w || a.h != b.h)
        return 0;
    double sum = 0;
    for (size_t i = 0; i < a.px.size(); ++i)
        if (i % 4 != 3)
            sum += std::pow(double(a.px[i]) - b.px[i], 2);
    sum /= double(a.px.size()) * 3 / 4;
    return sum < 1e-9 ? 99 : 10 * std::log10(255 * 255 / sum);
}

static void colors()
{
    CHECK((fitVideo({1920, 1080}, {4000, 4000}) == Size{1920, 1080}) && (fitVideo({1920, 1080}, {960, 2000}) == Size{960, 540}));
    CHECK((fitVideo({1367, 769}, {3000, 3000}) == Size{1366, 768}) && fitVideo({0, 0}, {100, 100}).w == 0);
    const Size big = fitVideo({3840, 2160}, {8000, 8000}), tall = fitVideo({1080, 1920}, {8000, 8000}), wide = fitVideo({7680, 1440}, {8000, 8000});
    CHECK(big.w * big.h <= 2560 * 1440 && big.w > 2500 && (tall == Size{1080, 1920}) && wide.w <= 4096 && wide.h <= 2304);
    std::mt19937 rng(7);
    for (int round = 0; round < 60; ++round) {
        // Bütün renkler gidip gelince en çok birkaç basamak kayar
        Picture p, back;
        p.resize(64 + int(rng() % 40), 64 + int(rng() % 40));
        fill(p, {0, 0, p.w, p.h}, int(rng() % 256), int(rng() % 256), int(rng() % 256));
        Yuv yuv;
        const Size s = round % 2 ? fitVideo({p.w, p.h}, {9000, 9000}) : Size{(p.w * 2 / 3) & ~1, (p.h * 3 / 5) & ~1};
        yuv.resize(s.w, s.h);
        toYuv(p, {0, 0, p.w, p.h}, yuv);
        back.resize(s.w, s.h);
        toPicture(yuv.y.data(), size_t(s.w), yuv.uv.data(), size_t(s.w), back);
        Picture want;
        want.resize(s.w, s.h);
        fill(want, {0, 0, s.w, s.h}, p.px[0], p.px[1], p.px[2]);
        CHECK(off(want, back) <= 3);
    }
    // Yalnızca değişen yeri çevirmek, hepsini çevirmekle aynı sonucu verir; taşan ve boş yerler zararsız
    for (int round = 0; round < 200; ++round) {
        Picture p;
        p.resize(120 + int(rng() % 90), 100 + int(rng() % 90));
        for (uint8_t& x : p.px)
            x = uint8_t(rng());
        const Size s = round % 3 ? Size{(p.w * int(3 + rng() % 6) / 9) & ~1, (p.h * int(3 + rng() % 6) / 9) & ~1} : Size{p.w & ~1, p.h & ~1};
        Yuv part, all;
        part.resize(s.w, s.h);
        all.resize(s.w, s.h);
        toYuv(p, {0, 0, p.w, p.h}, part);
        for (int i = 0; i < 4; ++i) {
            const int l = int(rng() % unsigned(p.w)), t = int(rng() % unsigned(p.h));
            const Box b{l, t, std::min(p.w, l + 1 + int(rng() % 50)), std::min(p.h, t + 1 + int(rng() % 50))};
            fill(p, b, int(rng() % 256), int(rng() % 256), int(rng() % 256));
            toYuv(p, i % 2 ? b : Box{b.l ? b.l : -5, b.t, b.r == p.w ? b.r + 9 : b.r, b.b}, part);
        }
        toYuv(p, {5, 5, 5, 9}, part);
        toYuv(p, {0, 0, p.w, p.h}, all);
        CHECK(part.y == all.y && part.uv == all.uv);
    }
    // İki kat küçültme: dört noktanın ortalaması
    Picture dots;
    dots.resize(128, 128);
    for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x)
            fill(dots, {x, y, x + 1, y + 1}, (x + y) % 2 * 255, (x + y) % 2 * 255, (x + y) % 2 * 255);
    Yuv half;
    half.resize(64, 64);
    toYuv(dots, {0, 0, 128, 128}, half);
    CHECK(std::all_of(half.y.begin(), half.y.end(), [](uint8_t v) { return std::abs(v - 128) <= 1; }));
}

// ---------------------------------------------------------------- taklit parçalar

struct Fake { // öbür bilgisayar
    std::mutex lock;
    Picture screen;
    Box changed{};
    ScreenState state = ScreenState::Showing;
    Pointer pointer;
    std::optional<Look> look;
    std::atomic<int> sources{0}, encoders{0}, alive{0};
    std::atomic<bool> noEncoder{false}, breakEncoder{false};
    std::atomic<int> encodeMs{0};

    void paint(Box b, int v)
    {
        const std::lock_guard<std::mutex> hold(lock);
        fill(screen, b, v, v / 2, 255 - v);
        changed = changed.l < changed.r ? Box{std::min(changed.l, b.l), std::min(changed.t, b.t), std::max(changed.r, b.r), std::max(changed.b, b.b)} : b;
    }
    void size(int w, int h)
    {
        const std::lock_guard<std::mutex> hold(lock);
        screen.resize(w, h);
        fill(screen, {0, 0, w, h}, 40, 80, 120);
        changed = {0, 0, w, h};
    }
    struct Source : ScreenSource {
        Fake& f;
        Picture mine;
        bool lookTold = false;
        explicit Source(Fake& x) : f(x) { ++f.sources, ++f.alive; }
        ~Source() override { --f.alive; }
        ScreenState next(int ms, Box& changed) override
        {
            for (const auto end = Clock::now() + std::chrono::milliseconds(ms);;) {
                {
                    const std::lock_guard<std::mutex> hold(f.lock);
                    if (f.state != ScreenState::Showing)
                        return f.state;
                    if (f.changed.l < f.changed.r || mine.w == 0) {
                        changed = mine.w == 0 || mine.w != f.screen.w || mine.h != f.screen.h ? Box{0, 0, f.screen.w, f.screen.h} : f.changed;
                        mine = f.screen;
                        f.changed = {};
                        return ScreenState::Showing;
                    }
                }
                if (Clock::now() >= end)
                    return ScreenState::Showing;
                std::this_thread::sleep_for(1ms);
            }
        }
        const Picture& picture() const override { return mine; }
        Pointer pointer(std::optional<Look>& look) override
        {
            const std::lock_guard<std::mutex> hold(f.lock);
            if (f.look && !std::exchange(lookTold, true))
                look = f.look;
            return f.pointer;
        }
    };
    // Kareler gerçek videodaki gibi öncekine dayanır: biri atlanırsa ya da sırası bozulursa çözülemez
    struct Encoder : VideoEncoder {
        Fake& f;
        uint32_t number = 0, chain;
        Yuv before;
        explicit Encoder(Fake& x) : f(x), chain(uint32_t(++x.encoders) << 16) {}
        bool encode(const Yuv& p, Bytes& out) override
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(f.encodeMs));
            if (f.breakEncoder)
                return false;
            Writer w;
            w.u32(chain).u32(number++);
            for (const auto& [now, old] : {std::pair(&p.y, &before.y), std::pair(&p.uv, &before.uv)})
                for (size_t i = 0; i < now->size(); ++i)
                    w.out.push_back(uint8_t((*now)[i] - (old->empty() ? 0 : (*old)[i])));
            before = p;
            out = std::move(w.out);
            return true;
        }
    };
    ScreenParts parts()
    {
        return {[this] { return std::make_unique<Source>(*this); }, [this](Size) { return noEncoder ? nullptr : std::make_unique<Encoder>(*this); }};
    }
};
struct FakeDecoder : VideoDecoder {
    Size size;
    uint32_t chain = 0, number = 0;
    Yuv now;
    std::atomic<int>& breakAt;
    explicit FakeDecoder(Size s, std::atomic<int>& b) : size(s), breakAt(b) { now.resize(s.w, s.h); }
    bool decode(const Bytes& frame, Picture& out, bool& got) override
    {
        Reader r(frame);
        const uint32_t c = r.u32(), n = r.u32();
        if (n == 0)
            chain = c;
        CHECK(c == chain && n == number);
        if (c != chain || n != number || r.left() != now.y.size() + now.uv.size())
            return false;
        ++number;
        if (breakAt > 0 && --breakAt == 0)
            return false;
        for (uint8_t& y : now.y)
            y = uint8_t(y + r.u8());
        for (uint8_t& u : now.uv)
            u = uint8_t(u + r.u8());
        toPicture(now.y.data(), size_t(size.w), now.uv.data(), size_t(size.w), out);
        return got = true;
    }
};

struct Pair { // aradaki tel: sırayı koruyan, istenirse yavaş ya da kopuk
    Key hostKey{}, viewerKey{};
    Fake fake;
    std::atomic<bool> cut{false};
    std::atomic<int> wireMs{0}, breakAt{0}, pictures{0}, delay{0};
    std::mutex lock;
    std::shared_ptr<const Picture> last;
    std::vector<ScreenState> states;
    std::vector<Pointer> pointers;
    std::vector<Look> looks;
    std::vector<std::optional<Key>> watchers;
    Size screen;
    std::deque<std::pair<Clock::time_point, Bytes>> wire;
    bool stop = false;
    size_t mostInWire = 0;
    std::unique_ptr<ScreenHost> host;
    std::unique_ptr<ScreenViewer> viewer;
    std::thread carrier;

    Pair()
    {
        hostKey[0] = 1, viewerKey[0] = 2;
        fake.size(320, 200);
        host = std::make_unique<ScreenHost>(fake.parts(), [this](const Key& to, const Bytes& b) {
            CHECK(to == viewerKey);
            const std::lock_guard<std::mutex> hold(lock);
            if (cut)
                return false;
            wire.emplace_back(Clock::now() + std::chrono::milliseconds(wireMs), b);
            mostInWire = std::max(mostInWire, wire.size());
            return true; }, [this](const std::optional<Key>& k) { const std::lock_guard<std::mutex> hold(lock); watchers.push_back(k); });
        ScreenViewer::Events e;
        e.picture = [this](std::shared_ptr<const Picture> p, int d) { ++pictures; delay = d; const std::lock_guard<std::mutex> hold(lock); last = std::move(p); };
        e.state = [this](ScreenState s, Size z) { const std::lock_guard<std::mutex> hold(lock); states.push_back(s); screen = z; };
        e.pointer = [this](const Pointer& p) { const std::lock_guard<std::mutex> hold(lock); pointers.push_back(p); };
        e.look = [this](const Look& l) { const std::lock_guard<std::mutex> hold(lock); looks.push_back(l); };
        viewer = std::make_unique<ScreenViewer>(hostKey, [this](const Key& to, const Bytes& b) {
            CHECK(to == hostKey);
            if (cut)
                return false;
            host->heard(viewerKey, b);
            return true; }, [this](Size s) { return std::make_unique<FakeDecoder>(s, breakAt); }, e);
        carrier = std::thread([this] {
            for (;;) {
                std::unique_lock<std::mutex> hold(lock);
                if (stop)
                    return;
                if (wire.empty() || wire.front().first > Clock::now()) {
                    hold.unlock();
                    std::this_thread::sleep_for(200us);
                    continue;
                }
                const Bytes b = std::move(wire.front().second);
                wire.pop_front();
                hold.unlock();
                viewer->heard(hostKey, b);
            }
        });
    }
    void end()
    {
        host->stop();
        {
            const std::lock_guard<std::mutex> hold(lock);
            stop = true;
        }
        carrier.join();
    }
    bool shows() // gösterilen, ekranın şimdiki hâli mi
    {
        Picture now;
        {
            const std::lock_guard<std::mutex> hold(fake.lock);
            now = fake.screen;
        }
        const std::lock_guard<std::mutex> hold(lock);
        if (!last)
            return false;
        Yuv y;
        y.resize(last->w, last->h);
        toYuv(now, {0, 0, now.w, now.h}, y);
        Picture want;
        want.resize(last->w, last->h);
        toPicture(y.y.data(), size_t(y.w), y.uv.data(), size_t(y.w), want);
        return want.px == last->px;
    }
    Size seen()
    {
        const std::lock_guard<std::mutex> hold(lock);
        return last ? Size{last->w, last->h} : Size{};
    }
    ScreenState state()
    {
        const std::lock_guard<std::mutex> hold(lock);
        return states.empty() ? ScreenState::Failed : states.back();
    }
};

static void flow()
{
    Pair p;
    std::this_thread::sleep_for(100ms);
    CHECK(p.fake.alive == 0); // bakan yokken ekran alınmaz
    {
        const std::lock_guard<std::mutex> hold(p.fake.lock);
        p.fake.pointer = {true, 10, 20};
        p.fake.look = Look{2, 1, 1, 0, {1, 2, 3, 4, 5, 6, 7, 8}};
    }
    p.viewer->show({1000, 1000});
    CHECK(until([&] { return p.shows(); }) && (p.seen() == Size{320, 200}) && p.state() == ScreenState::Showing);
    {
        const std::lock_guard<std::mutex> hold(p.lock);
        CHECK((p.screen == Size{320, 200}) && p.pointers.size() == 1 && p.pointers[0].x == 10 && p.looks.size() == 1 && p.looks[0].px.size() == 8 && p.looks[0].hotX == 1);
        CHECK(p.watchers.size() == 1 && p.watchers[0] == p.viewerKey);
    }
    std::mt19937 rng(3);
    for (int i = 0; i < 40; ++i) {
        const int l = int(rng() % 300), t = int(rng() % 180);
        p.fake.paint({l, t, l + 20, t + 20}, int(rng() % 256));
        std::this_thread::sleep_for(5ms);
    }
    CHECK(until([&] { return p.shows(); }));
    // Durunca birkaç kare daha, sonra hiç
    std::this_thread::sleep_for(500ms);
    const int still = p.pictures;
    std::this_thread::sleep_for(200ms);
    CHECK(p.pictures == still);
    // Yalnızca imleç: video gitmez. Eksi yer de geçer
    {
        const std::lock_guard<std::mutex> hold(p.fake.lock);
        p.fake.pointer = {true, -3, 7};
    }
    CHECK(until([&] { const std::lock_guard<std::mutex> hold(p.lock); return p.pointers.back().x == -3; }) && p.pictures == still);
    // Pencere küçülür, görünmez olur, geri gelir
    p.viewer->show({160, 400});
    CHECK(until([&] { return p.seen().w == 160 && p.shows(); }));
    p.viewer->show({0, 0});
    CHECK(until([&] { return p.fake.alive == 0; }));
    p.fake.paint({0, 0, 50, 50}, 200);
    p.viewer->show({500, 500});
    CHECK(until([&] { return p.seen().w == 320 && p.shows(); }));
    // Ekranın boyu değişir
    p.fake.size(400, 300);
    CHECK(until([&] { return p.seen().w == 400 && p.shows(); }));
    // İzin ekranı: söylenir, geçince sürer
    {
        const std::lock_guard<std::mutex> hold(p.fake.lock);
        p.fake.state = ScreenState::Protected;
    }
    CHECK(until([&] { return p.state() == ScreenState::Protected; }));
    p.fake.paint({0, 0, 90, 90}, 10);
    {
        const std::lock_guard<std::mutex> hold(p.fake.lock);
        p.fake.state = ScreenState::Showing;
    }
    CHECK(until([&] { return p.state() == ScreenState::Showing && p.shows(); }));
    // Çözücü takılır: baştan ister, düzelir
    p.breakAt = 2;
    for (int i = 0; i < 20; ++i) {
        p.fake.paint({i, i, i + 90, i + 90}, i * 10);
        std::this_thread::sleep_for(10ms);
    }
    CHECK(until([&] { return p.breakAt == 0 && p.shows(); }));
    p.end();
}

static void closing() // gösteren kapanınca, kopunca ya da yerine başkası gelince
{
    Fake fake;
    fake.size(100, 100);
    std::mutex lock;
    std::vector<std::optional<Key>> watchers;
    ScreenHost host(fake.parts(), [&](const Key&, const Bytes&) { return true; }, [&](const std::optional<Key>& k) { const std::lock_guard<std::mutex> hold(lock); watchers.push_back(k); });
    Key a{}, b{};
    a[0] = 1, b[0] = 2;
    const auto now = [&] { const std::lock_guard<std::mutex> hold(lock); return watchers.empty() ? std::optional<Key>() : watchers.back(); };
    {
        ScreenViewer v(a, [&](const Key&, const Bytes& m) { host.heard(a, m); return true; }, nullptr, {});
        v.show({300, 300});
        CHECK(until([&] { return now() == a && fake.alive == 1; }));
    }
    CHECK(until([&] { return !now() && fake.alive == 0; }));
    // İkinci bir bakan birincinin yerine geçer; birincinin kapanması ikinciyi etkilemez
    {
        ScreenViewer w(b, [&](const Key&, const Bytes& m) { host.heard(b, m); return true; }, nullptr, {});
        {
            ScreenViewer v(a, [&](const Key&, const Bytes& m) { host.heard(a, m); return true; }, nullptr, {});
            v.show({300, 300});
            CHECK(until([&] { return now() == a; }));
            w.show({300, 300});
            CHECK(until([&] { return now() == b; }));
        }
        std::this_thread::sleep_for(50ms);
        CHECK(now() == b);
        host.unlinked(a);
        std::this_thread::sleep_for(50ms);
        CHECK(now() == b);
        host.unlinked(b);
        CHECK(until([&] { return !now() && fake.alive == 0; }));
    }
    host.stop();
}

static void slow() // yavaş tel ve yavaş çevirici: gecikme birikmez, sonunda son hâl görünür
{
    Pair p;
    p.wireMs = 40;
    p.fake.encodeMs = 5;
    p.viewer->show({1000, 1000});
    CHECK(until([&] { return p.shows(); }));
    p.pictures = 0;
    for (int i = 0; i < 100; ++i) {
        p.fake.paint({i, 0, i + 100, 100}, i * 2);
        std::this_thread::sleep_for(10ms);
    }
    const int n = p.pictures;
    CHECK(until([&] { return p.shows(); }));
    std::printf("yavas tel (40 ms): saniyede %d kare, gecikme %d ms\n", n, int(p.delay));
    CHECK(n > 8 && p.delay >= 40 && p.delay < 400);
    // Kopar: dinleyen bırakır. Yeniden bağlanınca baştan
    p.cut = true;
    p.fake.paint({0, 0, 40, 40}, 99);
    CHECK(until([&] { return p.fake.alive == 0; }));
    {
        const std::lock_guard<std::mutex> hold(p.lock);
        p.wire.clear();
    }
    p.cut = false;
    p.viewer->linked();
    CHECK(until([&] { return p.shows(); }));
    // Çevirici yok ya da hep bozuk
    p.viewer->show({0, 0});
    CHECK(until([&] { return p.fake.alive == 0; }));
    p.fake.breakEncoder = true;
    p.viewer->show({900, 900});
    CHECK(until([&] { return p.state() == ScreenState::NoVideo; }));
    p.fake.breakEncoder = false;
    CHECK(until([&] { return p.state() == ScreenState::Showing && p.shows(); }));
    p.end();
}

static void hostile() // bozuk ve yalan mesajlar: çökmez, bellek şişmez
{
    std::mt19937 rng(11);
    Fake fake;
    fake.size(100, 100);
    ScreenHost host(fake.parts(), [](const Key&, const Bytes&) { return true; }, nullptr);
    Key a{}, b{};
    b[0] = 9;
    ScreenViewer v(a, [](const Key&, const Bytes&) { return true; }, [&](Size) { return std::unique_ptr<VideoDecoder>(); }, {});
    for (int i = 0; i < 40000; ++i) {
        Bytes m(rng() % 40);
        for (uint8_t& x : m)
            x = uint8_t(rng() % (rng() % 3 ? 5 : 256));
        host.heard(rng() % 2 ? a : b, m);
        v.heard(rng() % 4 ? a : b, m);
    }
    host.stop();
}

// ---------------------------------------------------------------- gerçek Windows
#ifdef _WIN32
static void text(Picture& p, int seed) // yazıya benzeyen ince çizgiler, renkli başlık
{
    fill(p, {0, 0, p.w, p.h}, 250, 250, 250);
    fill(p, {0, 0, p.w, 40}, 180, 90, 30);
    std::mt19937 rng{unsigned(seed)};
    for (int y = 60; y + 12 < p.h; y += 18)
        for (int x = 20; x + 8 < p.w - 20; x += 8)
            if (rng() % 6)
                fill(p, {x, y, x + 2, y + 12}, 20, 20, 20), fill(p, {x, y + int(rng() % 10), x + 6, y + int(rng() % 10) + 2}, 20, 20, 20);
}

static void video()
{
    for (const Size s : {Size{1920, 1080}, Size{1366, 768}, Size{640, 362}}) {
        auto encoder = windowsEncoder(s);
        auto decoder = windowsDecoder(s);
        std::printf("video %dx%d: cevirici %d, cozucu %d\n", s.w, s.h, encoder != nullptr, decoder != nullptr);
        CHECK((encoder && decoder) || !std::getenv("GARDI_VIDEO_SART"));
        if (!encoder || !decoder)
            return;
        Picture p, out;
        p.resize(s.w, s.h);
        out.resize(s.w, s.h);
        text(p, 1);
        Yuv yuv;
        yuv.resize(s.w, s.h);
        toYuv(p, {0, 0, s.w, s.h}, yuv);
        double enc = 0, dec = 0, conv = 0;
        size_t bytes = 0, first = 0;
        int came = 0, late = 0;
        const auto ms = [](Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); };
        for (int i = 0; i < 60; ++i) {
            const Box b{20 + i * 8, 200, 120 + i * 8, 300};
            fill(p, b, i * 4, 255 - i * 4, 80);
            auto t = Clock::now();
            toYuv(p, i ? b : Box{0, 0, s.w, s.h}, yuv);
            conv += ms(t);
            Bytes data;
            t = Clock::now();
            CHECK(encoder->encode(yuv, data));
            enc += ms(t);
            late += data.empty();
            bytes += data.size();
            first = i ? first : data.size();
            if (data.empty())
                continue;
            bool got = false;
            t = Clock::now();
            CHECK(decoder->decode(data, out, got));
            dec += ms(t);
            came += got;
        }
        const double q = psnr(p, out);
        std::printf("  ilk kare %zu KB, sonrakiler ortalama %zu KB; cevirme %.1f + %.1f ms, cozme %.1f ms; gelen %d, geciken %d; benzerlik %.1f dB\n", first / 1024, (bytes - first) / 59 / 1024, conv / 60, enc / 60, dec / 60, came, late, q);
        CHECK(came == 60 && late == 0 && q > 30);
        // Bozuk veri çökmez
        std::mt19937 rng(5);
        for (int i = 0; i < 30; ++i) {
            Bytes junk(200 + rng() % 5000);
            for (uint8_t& x : junk)
                x = uint8_t(rng());
            bool got = false;
            decoder->decode(junk, out, got);
        }
    }
}

static void capture()
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const auto parts = windowsScreen();
    const auto source = parts.source();
    CHECK(source != nullptr);
    Box changed{};
    ScreenState s = ScreenState::Failed;
    const bool ok = until([&] { return (s = source->next(100, changed)) == ScreenState::Showing && source->picture().w > 0; }, 5000ms);
    std::printf("ekran: durum %d, %dx%d\n", int(s), source->picture().w, source->picture().h);
    if (!ok) {
        CHECK(!std::getenv("GARDI_VIDEO_SART"));
        return;
    }
    CHECK(source->picture().w == GetSystemMetrics(SM_CXSCREEN) && source->picture().h == GetSystemMetrics(SM_CYSCREEN));
    // Ekrana bir pencere koy: renkleri resimde aynı yerde olmalı, değişen yer onu içermeli
    const HWND w = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 100, 120, 200, 100, nullptr, nullptr, nullptr, nullptr);
    ShowWindow(w, SW_SHOWNOACTIVATE);
    const auto paint = [&](COLORREF c) {
        const HDC dc = GetDC(w);
        const RECT r{0, 0, 200, 100};
        const HBRUSH brush = CreateSolidBrush(c);
        FillRect(dc, &r, brush);
        DeleteObject(brush);
        ReleaseDC(w, dc);
        GdiFlush();
    };
    const auto pump = [] { for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) DispatchMessageW(&m); };
    int64_t most = 0;
    for (int i = 0; i < 12; ++i) {
        pump();
        const COLORREF c = RGB(40 + i * 15, 200 - i * 10, i * 20);
        paint(c);
        const auto start = Clock::now();
        const auto at = [&](int x, int y) { return source->picture().px.data() + (size_t(y) * size_t(source->picture().w) + size_t(x)) * 4; };
        Box all{};
        const bool seen = until([&] {
            Box b{};
            source->next(20, b);
            if (b.l < b.r)
                all = all.l < all.r ? Box{std::min(all.l, b.l), std::min(all.t, b.t), std::max(all.r, b.r), std::max(all.b, b.b)} : b;
            return at(110, 130)[2] == GetRValue(c) && at(290, 210)[1] == GetGValue(c) && at(200, 170)[0] == GetBValue(c);
        }, 3000ms);
        CHECK(seen && all.l <= 110 && all.t <= 130 && all.r > 290 && all.b > 210);
        most = std::max<int64_t>(most, std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
    }
    DestroyWindow(w);
    std::printf("ekran: degisiklik en gec %lld ms'de goruldu\n", static_cast<long long>(most));
    std::optional<Look> look;
    const Pointer p = source->pointer(look);
    std::printf("imlec: %d %d,%d; %dx%d\n", p.shown, p.x, p.y, look ? look->w : 0, look ? look->h : 0);
}
#endif

int main(int argc, char** argv)
{
    const std::pair<const char*, void (*)()> all[] = {{"colors", colors}, {"flow", flow}, {"closing", closing}, {"slow", slow}, {"hostile", hostile},
#ifdef _WIN32
        {"video", video}, {"capture", capture},
#endif
    };
    for (const auto& [name, run] : all) {
        if (argc > 1 && std::string(argv[1]) != name)
            continue;
        const auto start = Clock::now();
        const int before = failures();
        run();
        std::printf("%-10s %s  %.1f sn\n", name, failures() == before ? "tamam" : "BASARISIZ", std::chrono::duration<double>(Clock::now() - start).count());
        std::fflush(stdout);
    }
    return finish("screen");
}
