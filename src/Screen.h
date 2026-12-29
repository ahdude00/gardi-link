#pragma once

#include "Crypto.h"
#include "Reach.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

// Öbür bilgisayarın ekranı burada bir pencerede. ScreenHost dinleyende çalışır: ekranı alır, videoya çevirir, yollar.
// ScreenViewer ana bilgisayarda: açar, çözer, resmi verir.
//
// Görüntü geride kalmasın diye gösteren aldığı her kareyi söyler ve yolda en çok kFlight kare olur: kablo ya da bilgisayar
// yetişemezse kare sayısı düşer, gecikme artmaz. İmleç resmin içinde değildir, ayrı gider: kendi başına oynayınca video gerekmez.
//
// Ekranı almak (Capture.cpp) ve video (Video.cpp) Windows'un işi; buradaki her şey onlarsız da sınanır.
namespace gardi {

struct Size {
    int w = 0, h = 0;
    bool operator==(const Size& o) const { return w == o.w && h == o.h; }
    bool operator!=(const Size& o) const { return !(*this == o); }
};
struct Picture { // BGRA, satırlar bitişik
    int w = 0, h = 0;
    Bytes px;
    void resize(int width, int height);
};
struct Yuv { // NV12, BT.709, tam aralık; w ve h çift
    int w = 0, h = 0;
    Bytes y, uv;
    void resize(int width, int height);
};

constexpr int kMaxSide = 8192;
Size fitVideo(Size screen, Size room); // oranı bozmadan sığan, büyütmeden; çift sayılar
// from'un part içindeki yeri to'da yenilenir; boyları farklıysa küçülterek
void toYuv(const Picture& from, Box part, Yuv& to);
void toPicture(const uint8_t* y, size_t yStride, const uint8_t* uv, size_t uvStride, Picture& to); // boyu to'nunki

enum class ScreenState : uint8_t {
    Showing,
    Protected, // Windows'un izin ekranı ya da kilit ekranı: yalnızca yönetici görebilir
    NoDisplay, // açık ekran yok
    Failed,
    NoVideo,   // bu Windows'ta video çevirici yok
};
struct Pointer {
    bool shown = false;
    int x = 0, y = 0; // ekranın noktalarıyla, ucu
    bool operator==(const Pointer& o) const { return shown == o.shown && x == o.x && y == o.y; }
};
struct Look { // imlecin görünüşü: BGRA, saydamlığı çarpılmış
    int w = 0, h = 0, hotX = 0, hotY = 0;
    Bytes px;
};

// Üçü de yalnızca onları yaratan iş parçacığında kullanılır ve yıkılır
class ScreenSource {
public:
    virtual ~ScreenSource() = default;
    // En çok bu kadar bekler. changed: picture()'da değişen yerin çevresi; değişmediyse boş kalır
    virtual ScreenState next(int milliseconds, Box& changed) = 0;
    virtual const Picture& picture() const = 0;
    virtual Pointer pointer(std::optional<Look>& look) = 0; // look: yalnızca görünüşü değiştiyse dolar
};
class VideoEncoder {
public:
    virtual ~VideoEncoder() = default;
    virtual bool encode(const Yuv& picture, Bytes& out) = 0; // out boş kalabilir; ilk çıkan kendi başına çözülür
};
class VideoDecoder {
public:
    virtual ~VideoDecoder() = default;
    virtual bool decode(const Bytes& frame, Picture& out, bool& got) = 0; // out'un boyu videonunkidir
};
// Olmuyorsa boş döner
struct ScreenParts {
    std::function<std::unique_ptr<ScreenSource>()> source;
    std::function<std::unique_ptr<VideoEncoder>(Size)> encoder;
};
using DecoderMaker = std::function<std::unique_ptr<VideoDecoder>(Size)>;
#ifdef _WIN32
ScreenParts windowsScreen();
std::unique_ptr<VideoEncoder> windowsEncoder(Size size);
std::unique_ptr<VideoDecoder> windowsDecoder(Size size);
#endif

using ScreenWire = std::function<bool(const Key&, const Bytes&)>; // Station::screen

class ScreenHost {
public:
    // watched: kim bakıyor, değişince; arka plandan
    ScreenHost(ScreenParts parts, ScreenWire wire, std::function<void(const std::optional<Key>&)> watched);
    ~ScreenHost() { stop(); }
    void heard(const Key& from, const Bytes& message);
    void unlinked(const Key& who);
    void stop(); // Station kapanmadan önce

    static constexpr uint32_t kFlight = 2;

private:
    struct View {
        Key who{};
        uint32_t session = 0;
        Size room; // {0,0}: şimdilik bakmıyor
    };
    void run();
    bool say(const View& v, const Bytes& body);

    const ScreenParts m_parts;
    const ScreenWire m_wire;
    const std::function<void(const std::optional<Key>&)> m_watched;

    std::mutex m_lock;
    std::condition_variable m_wake;
    std::optional<View> m_view;
    bool m_stop = false, m_again = false; // m_again: baştan çözülebilir kare istendi
    uint32_t m_sent = 0, m_seen = 0;
    std::deque<std::chrono::steady_clock::time_point> m_times; // yoldakilerin ekrandan alındığı an
    int m_delay = 0; // ekrandan alınıp öbür yanda çözüldüğü duyulana kadar, ms
    std::thread m_thread;
};

class ScreenViewer {
public:
    struct Events { // arka plandan; hızlı dönmeli
        std::function<void(std::shared_ptr<const Picture>, int delay)> picture;
        std::function<void(ScreenState, Size screen)> state;
        std::function<void(const Pointer&)> pointer;
        std::function<void(const Look&)> look;
    };
    ScreenViewer(const Key& host, ScreenWire wire, DecoderMaker decoder, Events events);
    ~ScreenViewer(); // kapatıldığını söyler
    void show(Size room); // penceredeki yer, noktayla; {0,0}: görünmüyor, yollanmasın
    void linked();        // bağlantı yeniden kuruldu: baştan ister
    void heard(const Key& from, const Bytes& message);

private:
    struct Frame {
        uint32_t session = 0, number = 0;
        Size size;
        bool key = false;
        int delay = 0;
        Bytes data;
    };
    void run();
    void open(); // m_lock altında çağrılmaz
    void take(uint32_t session, const Bytes& body);

    const Key m_host;
    const ScreenWire m_wire;
    const DecoderMaker m_decoder;
    const Events m_events;

    std::mutex m_lock;
    std::condition_variable m_wake;
    bool m_stop = false;
    uint32_t m_session = 0;
    Size m_room;
    Bytes m_part;        // yarım gelen
    size_t m_whole = 0;
    std::deque<Frame> m_frames;
    size_t m_waiting = 0; // m_frames'in baytı
    std::thread m_thread;
};

} // namespace gardi
