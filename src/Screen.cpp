#include "Screen.h"

#include "Protocol.h"

#include <algorithm>
#include <cmath>
#include <system_error>
#include <utility>

namespace gardi {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

enum Ask : uint8_t { Open = 1, Seen = 2, Again = 3, Close = 4 };             // gösteren -> dinleyen
enum Tell : uint8_t { FrameIs = 1, StateIs = 2, PointerIs = 3, LookIs = 4 }; // dinleyen -> gösteren

constexpr size_t kMaxMessage = 48 * 1024 * 1024;
constexpr int kMaxLook = 512;
constexpr auto kPace = milliseconds(15);    // saniyede en çok 60 küsur kare
constexpr auto kSharpen = milliseconds(40); // ekran durunca aynı resim birkaç kez daha: netleşir, çözücüde kalan çıkar
constexpr int kSharpenTimes = 5;

int64_t elapsedMs(Clock::time_point since) { return std::chrono::duration_cast<milliseconds>(Clock::now() - since).count(); }

// Büyük resimde satırları birkaç iş parçacığına böler. f(ilk, son)
template <typename F>
void rows(int from, int to, size_t work, F f)
{
    const int n = work < 600000 ? 1 : std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 4);
    std::vector<std::thread> more;
    const int each = ((to - from) / n + 1) & ~1; // çift: renk satırı bölünmesin
    int at = from;
    for (int i = 0; i + 1 < n && at + each < to; ++i, at += each) {
        try {
            more.emplace_back(f, at, at + each);
        } catch (const std::system_error&) {
            f(at, at + each);
        }
    }
    f(at, to);
    for (std::thread& t : more)
        t.join();
}

// BT.709, tam aralık, 16 bit kesirli
uint8_t lumaOf(int b, int g, int r) { return uint8_t((4732 * b + 46871 * g + 13933 * r + 32768) >> 16); }

void lumaRow(const uint8_t* p, uint8_t* out, int n)
{
    for (int i = 0; i < n; ++i)
        out[i] = lumaOf(p[4 * i], p[4 * i + 1], p[4 * i + 2]);
}
void chromaRow(const uint8_t* a, const uint8_t* b, uint8_t* out, int pairs) // iki satırın dörder noktası
{
    for (int i = 0; i < pairs; ++i) {
        const int bl = a[8 * i] + a[8 * i + 4] + b[8 * i] + b[8 * i + 4];
        const int gr = a[8 * i + 1] + a[8 * i + 5] + b[8 * i + 1] + b[8 * i + 5];
        const int re = a[8 * i + 2] + a[8 * i + 6] + b[8 * i + 2] + b[8 * i + 6];
        const int u = (32768 * bl - 25259 * gr - 7509 * re + (128 << 18) + (1 << 17)) >> 18;
        const int v = (32768 * re - 29763 * gr - 3005 * bl + (128 << 18) + (1 << 17)) >> 18;
        out[2 * i] = uint8_t(std::min(u, 255));
        out[2 * i + 1] = uint8_t(std::min(v, 255));
    }
}

struct Span { // bir hedef noktasının kapladığı kaynak noktaları ve ağırlıkları (toplam 256)
    int at = 0;
    std::vector<uint16_t> weight;
};
std::vector<Span> spans(int from, int to, int first, int last)
{
    std::vector<Span> out;
    out.reserve(size_t(last - first));
    for (int i = first; i < last; ++i) {
        const int64_t a = int64_t(i) * from, b = int64_t(i + 1) * from; // to katı büyütülmüş koordinatla
        Span s;
        s.at = int(a / to);
        int left = 256;
        for (int k = s.at; int64_t(k) * to < b; ++k) {
            const int64_t part = std::min(b, int64_t(k + 1) * to) - std::max(a, int64_t(k) * to);
            const bool end = int64_t(k + 1) * to >= b;
            const int w = end ? left : int(std::min<int64_t>(left, (part * 256 + from / 2) / from));
            s.weight.push_back(uint16_t(w));
            left -= w;
        }
        out.push_back(std::move(s));
    }
    return out;
}

} // namespace

void Picture::resize(int width, int height)
{
    w = width;
    h = height;
    px.resize(size_t(w) * size_t(h) * 4);
}
void Yuv::resize(int width, int height)
{
    w = width;
    h = height;
    y.resize(size_t(w) * size_t(h));
    uv.resize(size_t(w) * size_t(h) / 2);
}

Size fitVideo(Size s, Size room)
{
    if (s.w < 2 || s.h < 2)
        return {};
    room = {std::max(room.w, 160), std::max(room.h, 120)};
    double scale = std::min({1.0, double(room.w) / s.w, double(room.h) / s.h});
    // H.264'ün ve işlemcinin sınırı: 2560x1440 kadar nokta, 4096 en
    scale = std::min({scale, 4096.0 / s.w, 2304.0 / s.h});
    if (const double points = double(s.w) * s.h * scale * scale; points > 2560.0 * 1440)
        scale *= std::sqrt(2560.0 * 1440 / points);
    if (scale >= 1)
        return {std::max(s.w & ~1, 64), std::max(s.h & ~1, 64)};
    return {std::max(int(s.w * scale) & ~1, 64), std::max(int(s.h * scale) & ~1, 64)};
}

void toYuv(const Picture& from, Box part, Yuv& to)
{
    part = {std::max(part.l, 0), std::max(part.t, 0), std::min(part.r, from.w), std::min(part.b, from.h)};
    if (part.l >= part.r || part.t >= part.b || to.w < 2 || to.h < 2)
        return;
    const size_t stride = size_t(from.w) * 4;
    if ((from.w & ~1) == to.w && (from.h & ~1) == to.h) { // aynı boy
        const int l = part.l & ~1, t = part.t & ~1, r = std::min((part.r + 1) & ~1, to.w), b = std::min((part.b + 1) & ~1, to.h);
        if (l >= r || t >= b)
            return;
        rows(t, b, size_t(r - l) * size_t(b - t), [&, l, r](int first, int last) {
            for (int y = first; y < last; y += 2) {
                const uint8_t* a = from.px.data() + size_t(y) * stride + size_t(l) * 4;
                lumaRow(a, to.y.data() + size_t(y) * size_t(to.w) + l, r - l);
                lumaRow(a + stride, to.y.data() + size_t(y + 1) * size_t(to.w) + l, r - l);
                chromaRow(a, a + stride, to.uv.data() + size_t(y / 2) * size_t(to.w) + l, (r - l) / 2);
            }
        });
        return;
    }
    // Küçültme: her nokta kapladığı alanın ortalaması, yazı okunur kalsın
    const auto down = [](int v, int a, int b) { return int(int64_t(v) * a / b); };
    const int l = down(part.l, to.w, from.w) & ~1, t = down(part.t, to.h, from.h) & ~1;
    const int r = std::min((down(part.r, to.w, from.w) + 2) & ~1, to.w), b = std::min((down(part.b, to.h, from.h) + 2) & ~1, to.h);
    if (l >= r || t >= b)
        return;
    const std::vector<Span> across = spans(from.w, to.w, l, r), along = spans(from.h, to.h, t, b);
    const int firstX = across.front().at, lastX = std::min(across.back().at + int(across.back().weight.size()), from.w);
    rows(t, b, size_t(part.r - part.l) * size_t(part.b - part.t), [&, l, r, t](int first, int last) {
        const size_t wide = size_t(lastX - firstX) * 4;
        std::vector<uint32_t> sum(wide);
        Bytes pair(size_t(r - l) * 4 * 2);
        for (int y = first; y < last; ++y) {
            std::fill(sum.begin(), sum.end(), 0u);
            const Span& v = along[size_t(y - t)];
            for (size_t k = 0; k < v.weight.size(); ++k) {
                const int row = std::min(v.at + int(k), from.h - 1);
                const uint8_t* p = from.px.data() + size_t(row) * stride + size_t(firstX) * 4;
                const uint32_t w = v.weight[k];
                for (size_t i = 0; i < wide; ++i)
                    sum[i] += p[i] * w;
            }
            uint8_t* out = pair.data() + (y & 1 ? size_t(r - l) * 4 : 0);
            for (int x = l; x < r; ++x, out += 4) {
                const Span& s = across[size_t(x - l)];
                const uint32_t* p = sum.data() + size_t(s.at - firstX) * 4;
                uint32_t c0 = 1 << 15, c1 = 1 << 15, c2 = 1 << 15;
                for (const uint32_t w : s.weight) {
                    c0 += p[0] * w;
                    c1 += p[1] * w;
                    c2 += p[2] * w;
                    p += 4;
                }
                out[0] = uint8_t(c0 >> 16);
                out[1] = uint8_t(c1 >> 16);
                out[2] = uint8_t(c2 >> 16);
            }
            lumaRow(pair.data() + (y & 1 ? size_t(r - l) * 4 : 0), to.y.data() + size_t(y) * size_t(to.w) + l, r - l);
            if (y & 1)
                chromaRow(pair.data(), pair.data() + size_t(r - l) * 4, to.uv.data() + size_t(y / 2) * size_t(to.w) + l, (r - l) / 2);
        }
    });
}

void toPicture(const uint8_t* ys, size_t yStride, const uint8_t* uvs, size_t uvStride, Picture& to)
{
    const int w = to.w;
    rows(0, to.h, size_t(to.w) * size_t(to.h), [&, w](int first, int last) {
        std::vector<int> add(size_t(w + 1) * 3); // renk iki satırda bir aynı
        for (int y = first; y < last; ++y) {
            if (!(y & 1) || y == first) {
                const uint8_t* uv = uvs + size_t(y / 2) * uvStride;
                int* a = add.data();
                for (int x = 0; x < w; x += 2) {
                    const int u = uv[x] - 128, v = uv[x + 1] - 128;
                    a[3 * x] = a[3 * x + 3] = 121609 * u + 32768;
                    a[3 * x + 1] = a[3 * x + 4] = -12276 * u - 30679 * v + 32768;
                    a[3 * x + 2] = a[3 * x + 5] = 103206 * v + 32768;
                }
            }
            const uint8_t* in = ys + size_t(y) * yStride;
            const int* a = add.data();
            uint8_t* out = to.px.data() + size_t(y) * size_t(w) * 4;
            for (int x = 0; x < w; ++x) {
                const int l = in[x] << 16;
                out[4 * x] = uint8_t(std::clamp((l + a[3 * x]) >> 16, 0, 255));
                out[4 * x + 1] = uint8_t(std::clamp((l + a[3 * x + 1]) >> 16, 0, 255));
                out[4 * x + 2] = uint8_t(std::clamp((l + a[3 * x + 2]) >> 16, 0, 255));
                out[4 * x + 3] = 255;
            }
        }
    });
}

// ---------------------------------------------------------------- ekranı veren

ScreenHost::ScreenHost(ScreenParts parts, ScreenWire wire, std::function<void(const std::optional<Key>&)> watched)
    : m_parts(std::move(parts)), m_wire(std::move(wire)), m_watched(std::move(watched)), m_thread([this] { run(); })
{
}

void ScreenHost::stop()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_stop = true;
        m_wake.notify_all();
    }
    if (m_thread.joinable())
        m_thread.join();
}

void ScreenHost::heard(const Key& from, const Bytes& message)
{
    Reader r(message);
    const uint8_t what = r.u8();
    const uint32_t session = r.u32();
    const std::lock_guard<std::mutex> hold(m_lock);
    if (what == Open) {
        const Size room{r.u16(), r.u16()};
        if (!r.ok)
            return;
        if (!m_view || m_view->who != from || m_view->session != session) { // yenisi eskisinin yerine geçer
            m_sent = m_seen = 0;
            m_times.clear();
            m_delay = 0;
        }
        m_view = View{from, session, room};
    } else if (!r.ok || !m_view || m_view->who != from || m_view->session != session) {
        return;
    } else if (what == Seen) {
        const uint32_t n = r.u32();
        if (!r.ok || n <= m_seen || n > m_sent)
            return;
        for (; m_seen < n; ++m_seen) {
            m_delay = int(std::min<int64_t>(elapsedMs(m_times.front()), 9999));
            m_times.pop_front();
        }
    } else if (what == Again) {
        m_again = true;
    } else if (what == Close) {
        m_view.reset();
    }
    m_wake.notify_all();
}

void ScreenHost::unlinked(const Key& who)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    if (m_view && m_view->who == who)
        m_view.reset();
    m_wake.notify_all();
}

// Her mesaj parça parça gider: oturum, bütünün boyu, bu parçanın yeri, içerik
bool ScreenHost::say(const View& v, const Bytes& body)
{
    for (size_t at = 0; at < body.size(); at += kChunk)
        if (!m_wire(v.who, Writer().u32(v.session).u32(uint32_t(body.size())).u32(uint32_t(at)).raw(body.data() + at, std::min(kChunk, body.size() - at)).out))
            return false;
    return true;
}

void ScreenHost::run()
{
    std::unique_ptr<ScreenSource> source;
    std::unique_ptr<VideoEncoder> encoder;
    std::optional<Key> told; // watched'a son söylenen
    uint32_t session = 0;
    bool fresh = true; // bu oturuma daha hiçbir şey söylenmedi
    Yuv yuv;
    Size screen, video, saidScreen;
    std::optional<ScreenState> said;
    std::optional<Pointer> saidPointer;
    std::optional<Look> look;
    Box dirty{};
    int still = 0, failures = 0;
    Clock::time_point last{}, taken{};
    const auto join = [](Box a, const Box& b) {
        if (a.l >= a.r || a.t >= a.b)
            return b;
        return b.l >= b.r || b.t >= b.b ? a : Box{std::min(a.l, b.l), std::min(a.t, b.t), std::max(a.r, b.r), std::max(a.b, b.b)};
    };

    for (;;) {
        std::optional<View> v;
        bool full, again;
        {
            std::unique_lock<std::mutex> hold(m_lock);
            const auto looking = [&] { return m_view && m_view->room.w > 0 && m_view->room.h > 0; };
            if (!m_stop && !looking()) { // bakan yok: ekran da alınmaz
                hold.unlock();
                encoder.reset();
                source.reset();
                fresh = true;
                hold.lock();
            }
            const std::optional<Key> who = m_view ? std::optional<Key>(m_view->who) : std::nullopt;
            if (who != told && !m_stop) {
                told = who;
                hold.unlock();
                if (m_watched)
                    m_watched(who);
                continue;
            }
            if (!m_stop && !looking()) {
                m_wake.wait(hold);
                continue;
            }
            if (m_stop)
                return;
            v = m_view;
            full = m_sent - m_seen >= kFlight;
            again = std::exchange(m_again, false);
        }
        if (v->session != session) {
            encoder.reset();
            session = v->session;
            fresh = true;
        }
        if (again)
            encoder.reset();
        const auto state = [&](ScreenState s) {
            if (!fresh && said == s && saidScreen == screen)
                return true;
            if (fresh) {
                saidPointer.reset();
                if (look && !say(*v, Writer().u8(LookIs).u16(uint16_t(look->w)).u16(uint16_t(look->h)).u16(uint16_t(look->hotX)).u16(uint16_t(look->hotY)).raw(look->px).out))
                    return false;
            }
            fresh = false;
            said = s;
            saidScreen = screen;
            return say(*v, Writer().u8(StateIs).u8(uint8_t(s)).u16(uint16_t(screen.w)).u16(uint16_t(screen.h)).out);
        };
        const auto rest = [&](milliseconds t) {
            std::unique_lock<std::mutex> hold(m_lock);
            m_wake.wait_for(hold, t, [&] { return m_stop || !m_view || m_view->session != session || m_view->room != v->room; });
        };

        if (!source) {
            source = m_parts.source ? m_parts.source() : nullptr;
            dirty = {};
            screen = {};
        }
        Box changed{};
        const bool due = Clock::now() - last >= kPace, waiting = dirty.l < dirty.r || !encoder;
        const ScreenState s = source ? source->next(full || (waiting && due) ? 0 : waiting ? 4 : 16, changed) : ScreenState::Failed;
        bool up = true;
        if (s != ScreenState::Showing) {
            encoder.reset();
            if (!state(s))
                unlinked(v->who);
            rest(milliseconds(200));
            if (s == ScreenState::Failed)
                source.reset();
            continue;
        }
        const Picture& p = source->picture();
        if (Size{p.w, p.h} != screen) {
            screen = {p.w, p.h};
            encoder.reset();
        }
        if (p.w < 2 || p.h < 2)
            continue; // ilk resim daha gelmedi
        std::optional<Look> newLook;
        const Pointer pointer = source->pointer(newLook);
        up = state(ScreenState::Showing);
        if (newLook && newLook->w <= kMaxLook && newLook->h <= kMaxLook) {
            look = std::move(newLook);
            up = up && say(*v, Writer().u8(LookIs).u16(uint16_t(look->w)).u16(uint16_t(look->h)).u16(uint16_t(look->hotX)).u16(uint16_t(look->hotY)).raw(look->px).out);
        }
        if (!(saidPointer == pointer)) {
            saidPointer = pointer;
            up = up && say(*v, Writer().u8(PointerIs).u8(pointer.shown).u32(uint32_t(pointer.x)).u32(uint32_t(pointer.y)).out);
        }
        if (!up) {
            unlinked(v->who);
            continue;
        }
        if (changed.l < changed.r && changed.t < changed.b) {
            if (dirty.l >= dirty.r)
                taken = Clock::now();
            dirty = join(dirty, changed);
        }

        const Size want = fitVideo(screen, v->room);
        bool key = false;
        if (!encoder || want != video) {
            encoder.reset();
            video = want;
            encoder = m_parts.encoder ? m_parts.encoder(video) : nullptr;
            if (!encoder) {
                if (!state(ScreenState::NoVideo))
                    unlinked(v->who);
                rest(milliseconds(2000));
                continue;
            }
            yuv.resize(video.w, video.h);
            dirty = {0, 0, screen.w, screen.h};
            taken = Clock::now();
            key = true;
        }
        if (full || (!key && Clock::now() - last < kPace)) {
            if (full && !key) { // yer açılınca hemen sürsün
                std::unique_lock<std::mutex> hold(m_lock);
                m_wake.wait_for(hold, milliseconds(4), [&] { return m_stop || m_sent - m_seen < kFlight; });
            }
            if (!key)
                continue;
        }
        if (dirty.l < dirty.r) {
            toYuv(p, dirty, yuv);
            dirty = {};
            still = 0;
        } else if (still < kSharpenTimes && Clock::now() - last >= kSharpen) {
            ++still;
            taken = Clock::now();
        } else {
            continue;
        }
        Bytes data;
        if (!encoder->encode(yuv, data)) {
            encoder.reset();
            if (++failures >= 5) { // kendine gelmiyor
                if (!state(ScreenState::NoVideo))
                    unlinked(v->who);
                rest(milliseconds(2000));
            }
            continue;
        }
        last = Clock::now();
        failures = 0;
        if (data.empty())
            continue;
        uint32_t number;
        int delay;
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            if (!m_view || m_view->session != session || m_view->who != v->who) {
                encoder.reset(); // bu kare gitmedi, sonrakiler ona dayanamaz
                continue;
            }
            number = ++m_sent;
            m_times.push_back(taken);
            delay = m_delay;
        }
        if (!say(*v, Writer().u8(FrameIs).u32(number).u16(uint16_t(video.w)).u16(uint16_t(video.h)).u8(key).u16(uint16_t(delay)).raw(data).out))
            unlinked(v->who);
    }
}

// ---------------------------------------------------------------- gösteren

ScreenViewer::ScreenViewer(const Key& host, ScreenWire wire, DecoderMaker decoder, Events events)
    : m_host(host), m_wire(std::move(wire)), m_decoder(std::move(decoder)), m_events(std::move(events)), m_session(Reader(randomArray<4>().data(), 4).u32()), m_thread([this] { run(); })
{
}

ScreenViewer::~ScreenViewer()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_stop = true;
        m_wake.notify_all();
    }
    m_thread.join();
    m_wire(m_host, Writer().u8(Close).u32(m_session).out);
}

void ScreenViewer::open()
{
    Bytes b;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        b = Writer().u8(Open).u32(m_session).u16(uint16_t(std::clamp(m_room.w, 0, kMaxSide))).u16(uint16_t(std::clamp(m_room.h, 0, kMaxSide))).out;
    }
    m_wire(m_host, b);
}

void ScreenViewer::show(Size room)
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (room == m_room)
            return;
        m_room = room;
    }
    open();
}

void ScreenViewer::linked()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        ++m_session;
        m_frames.clear();
        m_waiting = 0;
        m_part.clear();
        m_whole = 0;
    }
    open();
}

void ScreenViewer::heard(const Key& from, const Bytes& message)
{
    if (from != m_host)
        return;
    Reader r(message);
    const uint32_t session = r.u32();
    const size_t whole = r.u32(), at = r.u32();
    Bytes body;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (!r.ok || session != m_session)
            return;
        if (at == 0) {
            m_part.clear();
            m_whole = whole;
        }
        if (whole == 0 || whole > kMaxMessage || whole != m_whole || at != m_part.size() || r.left() == 0 || r.left() > whole - at) {
            m_part.clear();
            m_whole = 0;
            return;
        }
        m_part.insert(m_part.end(), r.data(), r.data() + r.left());
        if (m_part.size() < whole)
            return;
        body = std::exchange(m_part, {});
        m_whole = 0;
    }
    take(session, body);
}

void ScreenViewer::take(uint32_t session, const Bytes& body)
{
    Reader r(body);
    switch (r.u8()) {
    case FrameIs: {
        Frame f;
        f.session = session;
        f.number = r.u32();
        f.size.w = r.u16();
        f.size.h = r.u16();
        f.key = r.u8() != 0;
        f.delay = r.u16();
        if (!r.ok || f.size.w < 2 || f.size.h < 2 || f.size.w > kMaxSide || f.size.h > kMaxSide || (f.size.w | f.size.h) & 1)
            return;
        f.data = r.rest();
        const std::lock_guard<std::mutex> hold(m_lock);
        if (m_waiting + f.data.size() > 2 * kMaxMessage) // karşısı bizi beklemiyor
            return;
        m_waiting += f.data.size();
        m_frames.push_back(std::move(f));
        m_wake.notify_all();
        break;
    }
    case StateIs: {
        const uint8_t s = r.u8();
        const Size screen{r.u16(), r.u16()};
        if (r.ok && s <= uint8_t(ScreenState::NoVideo) && m_events.state)
            m_events.state(ScreenState(s), screen);
        break;
    }
    case PointerIs: {
        Pointer p;
        p.shown = r.u8() != 0;
        p.x = int(r.u32());
        p.y = int(r.u32());
        if (r.ok && m_events.pointer)
            m_events.pointer(p);
        break;
    }
    case LookIs: {
        Look l;
        l.w = r.u16();
        l.h = r.u16();
        l.hotX = r.u16();
        l.hotY = r.u16();
        if (r.ok && l.w <= kMaxLook && l.h <= kMaxLook && r.left() == size_t(l.w) * size_t(l.h) * 4 && m_events.look) {
            l.px = r.rest();
            m_events.look(l);
        }
        break;
    }
    default: break;
    }
}

void ScreenViewer::run()
{
    // Resimler büyük: her karede yeniden ayrılmaz, penceredekinin işi bitince geri gelir
    struct Pool {
        std::mutex lock;
        std::vector<std::unique_ptr<Picture>> idle;
    };
    const auto pool = std::make_shared<Pool>();
    const auto fresh = [&] {
        std::unique_ptr<Picture> p;
        {
            const std::lock_guard<std::mutex> hold(pool->lock);
            if (!pool->idle.empty()) {
                p = std::move(pool->idle.back());
                pool->idle.pop_back();
            }
        }
        if (!p)
            p = std::make_unique<Picture>();
        return std::shared_ptr<Picture>(p.release(), [pool](Picture* done) {
            std::unique_ptr<Picture> own(done);
            const std::lock_guard<std::mutex> hold(pool->lock);
            if (pool->idle.size() < 3)
                pool->idle.push_back(std::move(own));
        });
    };

    std::unique_ptr<VideoDecoder> decoder;
    uint32_t session = 0;
    bool asked = false; // baştan çözülebilir kare istendi, gelmesi bekleniyor (ya da burada hiç çözülemiyor)
    for (;;) {
        Frame f;
        {
            std::unique_lock<std::mutex> hold(m_lock);
            m_wake.wait(hold, [&] { return m_stop || !m_frames.empty(); });
            if (m_stop)
                return;
            f = std::move(m_frames.front());
            m_frames.pop_front();
            m_waiting -= f.data.size();
        }
        if (f.session != session || f.key) {
            decoder.reset();
            session = f.session;
            asked = false;
        }
        bool ok = decoder != nullptr;
        if (f.key) {
            decoder = m_decoder ? m_decoder(f.size) : nullptr;
            ok = decoder != nullptr;
            if (!ok) {
                asked = true;
                if (m_events.state)
                    m_events.state(ScreenState::NoVideo, {});
            }
        }
        if (ok) {
            const auto picture = fresh();
            picture->resize(f.size.w, f.size.h);
            bool got = false;
            ok = decoder->decode(f.data, *picture, got);
            if (ok && got && m_events.picture)
                m_events.picture(picture, f.delay);
        }
        if (!ok) {
            decoder.reset();
            if (!f.key && !std::exchange(asked, true))
                m_wire(m_host, Writer().u8(Again).u32(f.session).out);
        }
        m_wire(m_host, Writer().u8(Seen).u32(f.session).u32(f.number).out); // çözülemese de: yol açılsın
    }
}

} // namespace gardi
