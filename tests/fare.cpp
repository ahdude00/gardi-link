// Yalnızca Windows, gerçek bir masaüstünde: fareyi ve klavyeyi oynatır. İki ucu ayrı ayrı dener, çünkü aynı bilgisayarda
// Kumanda, Karşılayıcı'nın yaptığını da duyar.
//   test_fare <GardiKumanda.exe> <Karsilayici.exe> <boş klasör>
#include "Child.h"
#include "Reach.h"
#include "Station.h"
#include "Test.h"

#include <windows.h>
#include <shellscalingapi.h>
#include <windowsx.h>

#include <algorithm>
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
        CHECK(replies.empty());
    }
    tell("b 1 0");
    tell("m -200 0");
    CHECK(until([&] {
        const std::lock_guard<std::mutex> hold(lock);
        return replies.size() == 1 && readAct(replies[0]) && readAct(replies[0])->what == Act::Back;
    }));
    tell("m 300 0"); // yolda kalan
    Sleep(200);
    CHECK(cursor().x == 0);

    // Tuş ve düğme basılıyken bağlantı gider: ikisi de bırakılır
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

    c.send("yan 0 1");
    Sleep(200);
    lean(-1, 300);
    hand(MOUSEEVENTF_LEFTDOWN);
    lean(1, 300); // sürüklerken
    hand(MOUSEEVENTF_LEFTUP);
    SendMessageW(edit, EM_SETSEL, 1000, 1000); // sürükleme yazıyı seçti: sonraki harf üstüne yazmasın
    lean(1, 3); // köşede
    CHECK(count(Act::Enter) == 0);
    print("gecmemeli");
    SetCursorPos(w / 2, 300);
    Sleep(500);
    lean(1, 300);
    CHECK(until([&] { return count(Act::Enter) == 1; }));
    Sleep(300);
    print("gecis");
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
    CHECK(std::abs(cursor().y - 16384 * (h - 1) / 65535) <= 1);
    press('Y', false);
    tap('F');
    CHECK(until([&] { return typed() == before + "ef"; }));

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
    CHECK(until([&] { return cursor().x == w - 4; }));
    CHECK(count(Act::Leave) == 0);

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
