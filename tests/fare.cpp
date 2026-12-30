// Yalnızca Windows, gerçek bir masaüstünde: fareyi ve klavyeyi oynatır. İki ucu ayrı ayrı dener, çünkü aynı bilgisayarda
// Kumanda, Karşılayıcı'nın yaptığını da duyar.
//   test_fare <GardiKumanda.exe> <Karsilayici.exe> <boş klasör>
#include "Child.h"
#include "Clip.h"
#include "Reach.h"
#include "Station.h"
#include "Test.h"

#include <windows.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <fstream>

using namespace gardi;

namespace {

// ---------------------------------------------------------------- yazılanı ve tıklananı gösteren pencere
HWND edit = nullptr;
WNDPROC old = nullptr;
std::atomic<int> clicks{0}, wheel{0}, down{0};

LRESULT CALLBACK watch(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_LBUTTONDOWN || m == WM_LBUTTONDBLCLK)
        ++clicks, ++down;
    if (m == WM_LBUTTONUP)
        --down;
    if (m == WM_MOUSEWHEEL)
        wheel += GET_WHEEL_DELTA_WPARAM(wp);
    return CallWindowProcW(old, w, m, wp, lp);
}
void window(HANDLE ready)
{
    const int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    edit = CreateWindowExW(WS_EX_TOPMOST, L"EDIT", L"", WS_POPUP | WS_VISIBLE | ES_MULTILINE, 0, 0, w, h - 60, nullptr, nullptr, nullptr, nullptr); // tam ekran sayılmasın
    old = WNDPROC(SetWindowLongPtrW(edit, GWLP_WNDPROC, LONG_PTR(watch)));
    SetForegroundWindow(edit);
    SetFocus(edit);
    SetEvent(ready);
    for (MSG m; GetMessageW(&m, nullptr, 0, 0) > 0;) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}
std::string typed()
{
    wchar_t s[256];
    const LRESULT n = SendMessageW(edit, WM_GETTEXT, 256, LPARAM(s));
    return std::string(s, s + n);
}
Spot cursor()
{
    POINT p;
    GetCursorPos(&p);
    return {p.x, p.y};
}

template <typename F>
bool until(F f, int ms = 5000)
{
    for (const ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(10))
        if (f())
            return true;
    return f();
}

// ---------------------------------------------------------------- bu bilgisayarın faresi ve klavyesi
void hand(DWORD flags, int x = 0, int y = 0, int data = 0)
{
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flags;
    in.mi.dx = x;
    in.mi.dy = y;
    in.mi.mouseData = DWORD(data);
    SendInput(1, &in, sizeof in);
}
void press(WORD vk, bool isDown)
{
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = WORD(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    in.ki.dwFlags = isDown ? 0 : KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof in);
    Sleep(20);
}
void tap(WORD vk) { press(vk, true), press(vk, false); }
void lean(int side, int y) // kenara gidip dayanır
{
    const int w = GetSystemMetrics(SM_CXSCREEN);
    SetCursorPos(side > 0 ? w - 5 : 5, y);
    for (int i = 0; i < 20; ++i) {
        hand(MOUSEEVENTF_MOVE, side * 12);
        Sleep(15);
    }
}

// ---------------------------------------------------------------- kullanıcının panosu
using Pieces = std::vector<std::pair<UINT, Bytes>>;
void copy(const Pieces& pieces)
{
    CHECK(until([] { return OpenClipboard(edit) != 0; }));
    EmptyClipboard();
    for (const auto& [format, data] : pieces) {
        const HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, data.size());
        memcpy(GlobalLock(h), data.data(), data.size());
        GlobalUnlock(h);
        SetClipboardData(format, h);
    }
    CloseClipboard();
}
Bytes utf16(const std::wstring& s) { return Bytes(reinterpret_cast<const uint8_t*>(s.data()), reinterpret_cast<const uint8_t*>(s.data() + s.size())); }
Bytes ended(Bytes b) { return b.push_back(0), b.push_back(0), b; }
std::wstring copied()
{
    std::wstring out = L"(yok)";
    if (!until([] { return OpenClipboard(edit) != 0; }))
        return out;
    if (const HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        out = static_cast<const wchar_t*>(GlobalLock(h));
        GlobalUnlock(h);
    }
    CloseClipboard();
    return out;
}
Bytes picture()
{
    Writer o;
    o.u32(40).u32(3).u32(2).u16(1).u16(32).u32(0).u32(24).u64(0).u32(0).u32(0);
    for (uint8_t i = 0; i < 24; ++i)
        o.u8(uint8_t(i * 9));
    return o.out;
}

// ---------------------------------------------------------------- öbür bilgisayar
void remote(const fs::path& greeter, const fs::path& dir)
{
    std::wstring line = L"\"" + greeter.wstring() + L"\" --deneme \"" + (dir / "k").wstring() + L"\"";
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    CHECK(CreateProcessW(greeter.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi));
    std::string code;
    CHECK(until([&] { std::ifstream f(dir / "k" / "kod.txt"); return std::getline(f, code) && code.size() == 6; }, 15000));

    std::mutex lock;
    std::vector<std::string> replies;
    std::vector<Bytes> clips;
    Station::Options o;
    o.data = dir / "a";
    fs::create_directories(o.data);
    o.name = "ana";
    o.version = "sinama";
    Station::Events e;
    e.input = [&](const Key&, const std::string& s) {
        const std::lock_guard<std::mutex> hold(lock);
        replies.push_back(s);
    };
    e.clip = [&](const Key&, Bytes all) {
        const std::lock_guard<std::mutex> hold(lock);
        clips.push_back(std::move(all));
    };
    auto station = std::make_unique<Station>(o, e);
    station->pair(*Address::parse("127.0.0.1", kPort), code, true);
    CHECK(until([&] { return !station->links().empty(); }, 15000));
    if (station->links().empty()) {
        TerminateProcess(pi.hProcess, 1);
        return;
    }
    const Key there = station->links()[0].key;
    const auto tell = [&](const std::string& s) { CHECK(station->input(there, s)); };

    // Karşılayıcı'nın penceresi öne geçmiş olabilir
    if (const HWND w = FindWindowW(L"GardiKarsilayici", nullptr))
        ShowWindow(w, SW_HIDE);
    SetForegroundWindow(edit);
    Sleep(300);
    UINT dpi = 96, same = 96;
    GetDpiForMonitor(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), MDT_EFFECTIVE_DPI, &dpi, &same);
    const std::string enter = "gir 1 32768 " + std::to_string(dpi);

    tell("m 50 50"); // girmeden hiçbir şey olmaz
    tell("k 65 30 0 1");
    Sleep(200);
    CHECK(typed().empty());
    tell(enter);
    tell("m 100 -50");
    tell("m 7 3");
    const int mid = Desk({{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)}}).entrance(-1, 32768).y;
    CHECK(until([&] { return cursor().x == 107 && cursor().y == mid - 47; }));
    std::printf("imlec: %d,%d (beklenen 107,%d)\n", cursor().x, cursor().y, mid - 47);
    tell("b 1 1");
    tell("b 1 0");
    tell("t 120 0");
    CHECK(until([] { return clicks == 1 && down == 0 && wheel == 120; }));
    for (const char* s : {"k 65 30 0 1", "k 65 30 0 0", "k 160 42 0 1", "k 66 48 0 1", "k 66 48 0 0", "k 160 42 0 0", "k 161 54 1 1", "k 67 46 0 1", "k 67 46 0 0", "k 161 54 1 0", "k 68 32 0 1", "k 68 32 0 0"})
        tell(s);
    CHECK(until([] { return typed() == "aBCd"; })); // iki Shift de, bırakılınca da
    std::printf("yazi: %s\n", typed().c_str());

    // Geldiği kenardan geri çıkış; sürüklerken çıkmaz
    tell("b 1 1");
    for (int i = 0; i < 5; ++i)
        tell("m -200 0");
    Sleep(200);
    {
        const std::lock_guard<std::mutex> hold(lock);
        CHECK(replies.size() == 1 && readAct(replies[0]) && readAct(replies[0])->what == Act::Screen); // bağlanınca ekranını söyledi
        std::printf("%s\n", replies.empty() ? "" : replies[0].c_str());
    }
    tell("b 1 0");
    tell("m -200 0");
    CHECK(until([&] {
        const std::lock_guard<std::mutex> hold(lock);
        return replies.size() == 2 && readAct(replies[1]) && readAct(replies[1])->what == Act::Back;
    }));
    tell("m 300 0"); // yolda kalan
    Sleep(200);
    CHECK(cursor().x == 0);

    // Pano: gelen konur, istenince buradaki gider; ikisi de gerekmedikçe olmaz
    const std::atomic<bool> go{false};
    const auto bring = [&](const std::vector<ClipPart>& parts) { CHECK(station->clip(there, packClip(parts), go)); };
    const auto asked = [&](size_t many) { // "pano" deyince gelenler
        {
            const std::lock_guard<std::mutex> hold(lock);
            clips.clear();
        }
        tell("pano");
        until([&] { const std::lock_guard<std::mutex> hold(lock); return clips.size() > 0; }, many ? 5000 : 700);
        const std::lock_guard<std::mutex> hold(lock);
        CHECK(clips.size() == many);
        const auto parts = clips.empty() ? std::nullopt : unpackClip(clips[0]);
        return parts ? *parts : std::vector<ClipPart>();
    };
    const UINT html = RegisterClipboardFormatW(L"HTML Format"), hush = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    copy({{CF_UNICODETEXT, ended(utf16(L"eski"))}});
    bring({{ClipPart::Text, utf16(L"istenmeden")}}); // geçmeden gönderilen
    Sleep(400);
    CHECK(copied() == L"eski");
    tell(enter);
    bring({{ClipPart::Text, utf16(L"çığ 🎉\r\nikinci satır")}, {ClipPart::Html, bytesOf("<b>x</b>")}});
    CHECK(until([] { return copied() == L"çığ 🎉\r\nikinci satır"; }));
    CHECK(IsClipboardFormatAvailable(html));
    CHECK(asked(0).empty()); // az önce gelen geri gitmez
    copy({{CF_UNICODETEXT, ended(utf16(L"orada kopyalandı ğ"))}, {html, bytesOf("<i>y</i>")}});
    auto got = asked(1);
    CHECK(got.size() == 2 && got[0].kind == ClipPart::Text && got[0].data == utf16(L"orada kopyalandı ğ") && got[1].kind == ClipPart::Html);
    CHECK(asked(0).empty()); // değişmedi
    copy({{CF_UNICODETEXT, ended(utf16(L"parola"))}, {hush, {1}}});
    CHECK(asked(0).empty());
    copy({{CF_UNICODETEXT, ended(utf16(L"parola"))}, {history, {0, 0, 0, 0}}});
    CHECK(asked(0).empty());
    copy({{CF_DIB, picture()}});
    got = asked(1);
    CHECK(got.size() == 1 && got[0].kind == ClipPart::Dib && got[0].data.size() >= picture().size() && Bytes(got[0].data.begin(), got[0].data.begin() + ptrdiff_t(picture().size())) == picture());
    tell(enter);
    bring({{ClipPart::Dib, picture()}});
    CHECK(until([] { return IsClipboardFormatAvailable(CF_BITMAP) != 0; }));
    tell(enter);
    Sleep(200);
    copy({{CF_UNICODETEXT, ended(utf16(L"daha yeni"))}}); // gelen yoldayken burada kopyalandı
    bring({{ClipPart::Text, utf16(L"geç kalan")}});
    Sleep(500);
    CHECK(copied() == L"daha yeni");
    std::printf("pano denendi\n");

    // Tuş ve düğme basılıyken bağlantı gider: ikisi de bırakılır
    tell("gir -2 65535 " + std::to_string(dpi)); // ana bilgisayarın üstünden: buranın altından girer
    CHECK(until([] { return cursor().x == GetSystemMetrics(SM_CXSCREEN) - 1 && cursor().y == GetSystemMetrics(SM_CYSCREEN) - 1; }));
    tell("cik");
    tell("gir 0 0 " + std::to_string(dpi)); // aynı monitör: ortadan girer, kenardan çıkmaz
    CHECK(until([] { return std::abs(cursor().x - GetSystemMetrics(SM_CXSCREEN) / 2) < 2; }));
    for (int i = 0; i < 20; ++i)
        tell("m -300 0");
    Sleep(300);
    {
        const std::lock_guard<std::mutex> hold(lock);
        CHECK(replies.size() == 2);
    }
    tell("cik");
    // Uzak ekran penceresi: imleç yerinden başlar, söylenen noktaya gider, kenardan çıkmaz
    SetCursorPos(200, 150);
    tell("yer 300 300"); // girmeden olmaz
    tell("pencere");
    Sleep(200);
    CHECK(cursor().x == 200 && cursor().y == 150);
    const int right = GetSystemMetrics(SM_CXSCREEN) - 1, bottom = GetSystemMetrics(SM_CYSCREEN) - 1;
    for (const POINT p : {POINT{300, 260}, POINT{0, 0}, POINT{right, bottom}, POINT{1, bottom}, POINT{right, 1}, POINT{317, 283}}) {
        tell("yer " + std::to_string(p.x) + " " + std::to_string(p.y));
        CHECK(until([&] { return cursor().x == p.x && cursor().y == p.y; }));
    }
    tell("yer 60000 60000"); // ekranın dışı: en yakın köşe
    CHECK(until([&] { return cursor().x == right && cursor().y == bottom; }));
    for (int i = 0; i < 5; ++i)
        tell("yer " + std::to_string(right) + " 200");
    Sleep(300);
    {
        const std::lock_guard<std::mutex> hold(lock);
        CHECK(replies.size() == 2);
    }
    tell("cik");
    tell("yer 100 100");
    Sleep(150);
    CHECK(cursor().x == right);
    tell(enter);
    tell("yer 100 100"); // kenardan girilmişse nokta söylenmez
    Sleep(150);
    CHECK(cursor().x != 100);
    tell("cik");
    tell(enter);
    tell("m 100 0");
    tell("b 1 1");
    tell("k 160 42 0 1");
    CHECK(until([] { return down == 1 && (GetAsyncKeyState(VK_SHIFT) & 0x8000); }));
    station.reset();
    CHECK(until([] { return down == 0 && !(GetAsyncKeyState(VK_SHIFT) & 0x8000); }));
    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

// ---------------------------------------------------------------- ana bilgisayar
void local(const fs::path& helm)
{
    std::mutex lock;
    std::vector<std::string> lines;
    std::atomic<int> gone{0};
    const auto count = [&](Act::What what) {
        const std::lock_guard<std::mutex> hold(lock);
        return std::count_if(lines.begin(), lines.end(), [&](const std::string& s) { const auto a = readAct(s); return a && a->what == what; });
    };
    const auto said = [&](const std::string& s) {
        const std::lock_guard<std::mutex> hold(lock);
        return std::find(lines.begin(), lines.end(), s) != lines.end();
    };
    const auto forget = [&] {
        const std::lock_guard<std::mutex> hold(lock);
        lines.clear();
    };
    const auto print = [&](const char* when) {
        const std::lock_guard<std::mutex> hold(lock);
        std::printf("%s:", when);
        for (const std::string& s : lines)
            std::printf(" [%s]", s.c_str());
        std::printf("\n");
        std::fflush(stdout);
    };
    Child c;
    const auto start = [&] {
        forget();
        CHECK(c.start(helm, L"", [&](const std::string& s) { const std::lock_guard<std::mutex> hold(lock); lines.push_back(s); }, [&] { ++gone; }));
        CHECK(until([&] { return said("hazir"); }));
    };
    start();
    const int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    const std::string before = typed();
    const int clicksBefore = clicks;

    lean(1, 300); // ardında kimse yok
    tap('E');
    CHECK(until([&] { return typed() == before + "e"; }));
    print("kimse yokken");
    {
        const std::lock_guard<std::mutex> hold(lock);
        CHECK(lines.size() == 1); // geçmedi, tuşu da söylemedi
    }

    // 0: sağda, 100 piksel aşağıda başlıyor. 7: üstte, sağ yarıda.
    const Box right{w, 100, w + 1920, 100 + h}, up{w / 2, -1080, w / 2 + 1920, 0};
    const auto box = [](const Box& b) { return " " + std::to_string(b.l) + " " + std::to_string(b.t) + " " + std::to_string(b.r) + " " + std::to_string(b.b); };
    c.send("yerler 0" + box(right) + " 7" + box(up));
    Sleep(200);
    lean(-1, 300);
    hand(MOUSEEVENTF_LEFTDOWN);
    lean(1, 300); // sürüklerken
    hand(MOUSEEVENTF_LEFTUP);
    SendMessageW(edit, EM_SETSEL, 1000, 1000); // sürükleme yazıyı seçti: sonraki harf üstüne yazmasın
    lean(1, 3); // köşede
    lean(1, 60); // o yükseklikte öbür ekran yok
    SetCursorPos(w / 4, 5);
    for (int i = 0; i < 20; ++i, Sleep(15))
        hand(MOUSEEVENTF_MOVE, 0, -12); // üstte ama öbürünün solunda
    CHECK(count(Act::Enter) == 0);
    print("gecmemeli");
    SetCursorPos(w / 2, 300);
    Sleep(500);
    lean(1, 300);
    CHECK(until([&] { return count(Act::Enter) == 1; }));
    Sleep(300);
    print("gecis");
    CHECK(said("kim 0") && said("gir 1 " + std::to_string(std::lround(200.0 / (h - 1) * 65535)) + " " + std::to_string(GetDpiForSystem())));
    const Spot parked = cursor();
    const int clicksAway = clicks;
    forget();
    hand(MOUSEEVENTF_MOVE, 9, -4);
    CHECK(until([&] { return count(Act::Move) == 1; }));
    hand(MOUSEEVENTF_LEFTDOWN);
    hand(MOUSEEVENTF_LEFTUP);
    hand(MOUSEEVENTF_WHEEL, 0, 0, -120);
    tap('X');
    CHECK(until([&] { return said("b 1 1") && said("b 1 0") && said("t -120 0") && said("k 88 45 0 1") && said("k 88 45 0 0"); }));
    print("orada");
    Sleep(200); // burada hiçbiri olmadı
    CHECK(cursor().x == parked.x && cursor().y == parked.y && typed() == before + "e" && clicks == clicksAway);

    // Orada basılıp dönünce bırakılan tuş burada görünmez
    press('Y', true);
    c.send("don 16384");
    CHECK(until([&] { return cursor().x == w - 4; }));
    CHECK(std::abs(cursor().y - 100 - 16384 * (h - 1) / 65535) <= 1);
    press('Y', false);
    tap('F');
    CHECK(until([&] { return typed() == before + "ef"; }));

    // Üstten
    forget();
    SetCursorPos(w / 2 + 100, 5);
    for (int i = 0; i < 20; ++i, Sleep(15))
        hand(MOUSEEVENTF_MOVE, 0, -12);
    CHECK(until([&] { return said("kim 7") && count(Act::Enter) == 1; }));
    print("ustten");
    {
        const std::lock_guard<std::mutex> hold(lock);
        for (const std::string& s : lines)
            if (const auto a = readAct(s); a && a->what == Act::Enter)
                CHECK(a->a == -2 && std::abs(a->b - 100.0 / 1919 * 65535) < 40);
    }
    c.send("don 0");
    CHECK(until([&] { return cursor().x == w / 2 && cursor().y == 3; }));

    // Aynı monitör: kısayol götürür, aynısı geri getirir; kenarı yoktur
    const auto shortcut = [] { press(VK_CONTROL, true), press(VK_MENU, true), tap(VK_RETURN), press(VK_MENU, false), press(VK_CONTROL, false); };
    const std::string unshared = typed();
    forget();
    c.send("yerler");
    c.send("ortak 5");
    SetCursorPos(w / 2, 300);
    Sleep(200);
    lean(1, 300); // kenarda kimse yok
    CHECK(count(Act::Enter) == 0);
    SetCursorPos(w / 2, 300);
    shortcut();
    CHECK(until([&] { return said("kim 5") && said("gir 0 32768 " + std::to_string(GetDpiForSystem())); }));
    tap('Q');
    CHECK(until([&] { return said("k 81 16 0 1"); }));
    CHECK(count(Act::Leave) == 0);
    shortcut();
    CHECK(until([&] { return count(Act::Leave) == 1; }));
    print("ayni monitor");
    CHECK(std::abs(cursor().x - w / 2) < 3 && std::abs(cursor().y - 300) < 3 && typed() == unshared); // ne q ne satır sonu burada göründü
    c.send("ortak -1");
    Sleep(100);
    forget();
    press(VK_CONTROL, true), press(VK_MENU, true), press(VK_MENU, false), press(VK_CONTROL, false);
    CHECK(count(Act::Enter) == 0);
    c.send("yerler 0" + box(right) + " 7" + box(up));
    SetForegroundWindow(edit);
    Sleep(100);

    // Acil dönüş
    forget();
    lean(1, 300);
    CHECK(until([&] { return count(Act::Enter) == 1; }));
    press(VK_CONTROL, true), press(VK_MENU, true), tap(VK_ESCAPE), press(VK_MENU, false), press(VK_CONTROL, false);
    CHECK(until([&] { return count(Act::Leave) == 1; }));
    print("acil");
    SetForegroundWindow(edit);
    tap('G');
    CHECK(until([&] { return typed() == before + "efg"; }));

    // Bağlantı koptu
    forget();
    lean(1, 300);
    CHECK(until([&] { return count(Act::Enter) == 1; }));
    c.send("birak");
    CHECK(until([&] { return cursor().x > w - 8 && std::abs(cursor().y - 300) < 3; })); // çıktığı yer
    CHECK(count(Act::Leave) == 0);

    // O bilgisayar listeden çıktı
    forget();
    lean(1, 300);
    CHECK(until([&] { return count(Act::Enter) == 1; }));
    c.send("yerler 7" + box(up));
    CHECK(until([&] { return count(Act::Leave) == 1 && cursor().x > w - 8; }));
    c.send("yerler 0" + box(right));
    Sleep(100);

    // Geçilmişken Gardi kapanır
    forget();
    lean(1, 300);
    CHECK(until([&] { return count(Act::Enter) == 1; }));
    const ULONGLONG t = GetTickCount64();
    c.stop();
    CHECK(GetTickCount64() - t < 2500); // kendisi kapandı, sonlandırılmadı
    tap('H');
    CHECK(until([&] { return typed() == before + "efgh"; }));
    CHECK(gone == 0 && clicks == clicksBefore + 1);
    std::printf("yazi: %s\n", typed().c_str());
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 4)
        return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread(window, ready).detach();
    WaitForSingleObject(ready, 5000);
    Sleep(500);
    std::printf("ekran: %d x %d\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    remote(argv[2], argv[3]);
    local(argv[1]);
    std::fflush(stdout);
    ExitProcess(UINT(finish("fare")));
}
