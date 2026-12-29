// Kumanda: ana bilgisayarın faresini ve klavyesini ekranın kenarından öbür bilgisayara geçirir. Gardi, kullanıcı bunu
// açınca çalıştırır, kapatınca kapatır. Ağa çıkmaz, hiçbir şey kaydetmez: geçilmişken olanları satır satır Gardi'ye söyler
// (Reach.h), geçilmemişken tuşları hiç söylemez.
//
//   Gardi -> buraya   yerler [<numara> <sol> <üst> <sağ> <alt>]...   bağlı bilgisayarların ekranları, bununkinin çevresinde
//                     ortak <numara|-1>         aynı monitörü paylaşan bilgisayar: Ctrl+Alt+Enter ona geçirir ve geri getirir
//                     don <yer>                 öbüründen geri çıktı
//                     birak                     bağlantı koptu: hemen dön
//   buradan -> Gardi  hazir, sonra Reach.h'deki satırlar
//
// Ctrl+Alt+Esc her durumda hemen geri getirir; ekran kilitlenince ve Windows'un izin ekranında da kendiliğinden döner.
#include "Reach.h"

#include <windows.h>
#include <shellapi.h>
#include <shellscalingapi.h>

#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

using namespace gardi;

namespace {

constexpr UINT kLine = WM_APP + 1, kGo = WM_APP + 2, kBack = WM_APP + 3, kSwitch = WM_APP + 4;
constexpr int kCover = 32, kEnter = 0x1C; // tarama kodu

struct Out { // Gardi'ye söylenecekler; hook hiç beklemez
    std::mutex lock;
    std::condition_variable wake;
    std::deque<Act> acts;
    bool hello = true;
} out;

struct App { // hepsi ana iş parçacığında
    DWORD thread = 0;
    HHOOK mouse = nullptr, keys = nullptr;
    HWND cover = nullptr;
    Desk desk;
    std::map<int, Box> others; // numarasıyla
    bool away = false;
    int side = 1, who = 0;
    int shared = -1; // aynı monitördeki
    Spot exit;     // çıktığı yer
    POINT base{};  // geçilmişken imlecin gerçekte durduğu yer
    Push push{40, 80};
    std::set<int> hereButtons, sentButtons;
    std::set<int> hereKeys, sentKeys; // tarama kodu, ekliyse +256
    bool seen = false;                // son bakıştan beri hook fareyi duydu
    POINT last{};
} app;

void say(const Act& a)
{
    const std::lock_guard<std::mutex> hold(out.lock);
    if (a.what == Act::Move && !out.acts.empty() && out.acts.back().what == Act::Move) { // yetişemediyse birleşir
        out.acts.back().a += a.a;
        out.acts.back().b += a.b;
    } else {
        out.acts.push_back(a);
    }
    out.wake.notify_one();
}

BOOL CALLBACK addScreen(HMONITOR, HDC, LPRECT r, LPARAM to)
{
    reinterpret_cast<std::vector<Box>*>(to)->push_back({r->left, r->top, r->right, r->bottom});
    return TRUE;
}
void readDesk()
{
    std::vector<Box> all;
    EnumDisplayMonitors(nullptr, nullptr, addScreen, LPARAM(&all));
    app.desk = Desk(std::move(all));
}

// Oyun, sunum ya da video tam ekranken, ya da bir program imleci içinde tutuyorken kenar kenardır
bool confined()
{
    QUERY_USER_NOTIFICATION_STATE state;
    if (SUCCEEDED(SHQueryUserNotificationState(&state)) && (state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE))
        return true;
    RECT clip;
    const Box& all = app.desk.all();
    return GetClipCursor(&clip) && (clip.left > all.l || clip.top > all.t || clip.right < all.r || clip.bottom < all.b);
}

// ---------------------------------------------------------------- geçiş

void leave(int side, int who, int level)
{
    app.side = side;
    app.who = who;
    app.away = true;
    GetCursorPos(&app.base);
    app.exit = {app.base.x, app.base.y};
    app.sentButtons.clear();
    for (auto it = app.sentKeys.begin(); it != app.sentKeys.end();) // kısayolun hâlâ basılı Enter'ı kalır
        it = *it == kEnter ? std::next(it) : app.sentKeys.erase(it);
    UINT dpi = 96, same = 96;
    GetDpiForMonitor(MonitorFromPoint(app.base, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dpi, &same);
    say({Act::Who, who});
    say({Act::Enter, side, level, int(dpi)});
    PostThreadMessageW(app.thread, kGo, 0, 0); // pencere işi hook'un içinde olmaz
}
void park() // imleç ortada, onu göstermeyen küçük bir pencerenin üstünde bekler
{
    if (!app.away)
        return;
    const POINT mid{GetSystemMetrics(SM_CXSCREEN) / 2, GetSystemMetrics(SM_CYSCREEN) / 2};
    SetWindowPos(app.cover, HWND_TOPMOST, mid.x - kCover / 2, mid.y - kCover / 2, kCover, kCover, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    SetCursorPos(mid.x, mid.y);
    GetCursorPos(&app.base);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED); // başındasın, yalnızca öbüründesin
}
void comeBack(std::optional<int> level, bool tellThem)
{
    if (!app.away)
        return;
    app.away = false;
    if (tellThem)
        say({Act::Leave});
    ShowWindow(app.cover, SW_HIDE);
    readDesk();
    const auto other = app.others.find(app.who);
    const Spot at = level && other != app.others.end() ? app.desk.back(app.side, *level, other->second) : app.desk.nearest(app.exit.x, app.exit.y);
    SetCursorPos(at.x, at.y);
    app.push.reset();
    SetThreadExecutionState(ES_CONTINUOUS);
}

// ---------------------------------------------------------------- hook'lar

// Basıldığı yerde bırakılır: burada basılan burada, oraya gönderilen orada. true: bu bilgisayar görsün
bool passes(std::set<int>& here, std::set<int>& sent, int what, bool down)
{
    if (!down && here.erase(what))
        return true;
    if (!down && sent.erase(what))
        return false; // oradayken basılmış, dönünce bırakılmış: burada hiç basılmadı
    if (down)
        (app.away ? sent : here).insert(what);
    return !app.away;
}

LRESULT CALLBACK onMouse(int code, WPARAM w, LPARAM l)
{
    if (code != HC_ACTION)
        return CallNextHookEx(nullptr, code, w, l);
    const auto& e = *reinterpret_cast<const MSLLHOOKSTRUCT*>(l);
    app.seen = true;
    int button = 0;
    bool down = false;
    switch (w) {
    case WM_MOUSEMOVE:
        if (app.away) {
            const int dx = e.pt.x - app.base.x, dy = e.pt.y - app.base.y;
            if (dx || dy)
                say({Act::Move, dx, dy});
            return 1;
        }
        if (!app.others.empty() && app.hereButtons.empty()) {
            for (const int side : {-1, 1, -2, 2}) {
                const double beyond = app.desk.beyond(side, e.pt.x, e.pt.y);
                if (beyond <= 0 || app.desk.corner(side, e.pt.x, e.pt.y))
                    continue;
                for (const auto& [who, box] : app.others) {
                    const auto level = app.desk.cross(side, e.pt.x, e.pt.y, box);
                    if (!level)
                        continue;
                    if (app.push.add(beyond, int64_t(GetTickCount64())) && !confined()) {
                        leave(side, who, *level);
                        return 1;
                    }
                    break;
                }
            }
        }
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        if (app.away) {
            const int turn = short(HIWORD(e.mouseData));
            say(w == WM_MOUSEWHEEL ? Act{Act::Wheel, turn, 0} : Act{Act::Wheel, 0, turn});
            return 1;
        }
        break;
    case WM_LBUTTONDOWN: down = true; [[fallthrough]];
    case WM_LBUTTONUP: button = 1; break;
    case WM_RBUTTONDOWN: down = true; [[fallthrough]];
    case WM_RBUTTONUP: button = 2; break;
    case WM_MBUTTONDOWN: down = true; [[fallthrough]];
    case WM_MBUTTONUP: button = 3; break;
    case WM_XBUTTONDOWN: down = true; [[fallthrough]];
    case WM_XBUTTONUP: button = HIWORD(e.mouseData) == XBUTTON1 ? 4 : 5; break;
    }
    if (button && !passes(app.hereButtons, app.sentButtons, button, down)) {
        if (app.away)
            say({Act::Button, button, down});
        return 1;
    }
    return CallNextHookEx(nullptr, code, w, l);
}

LRESULT CALLBACK onKey(int code, WPARAM w, LPARAM l)
{
    if (code != HC_ACTION)
        return CallNextHookEx(nullptr, code, w, l);
    const auto& e = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(l);
    const bool down = !(e.flags & LLKHF_UP), extended = (e.flags & LLKHF_EXTENDED) != 0;
    if (e.scanCode > 255) // AltGr'nin yanında Windows'un kendi eklediği Ctrl; öbür bilgisayar da kendi ekler
        return app.away ? 1 : CallNextHookEx(nullptr, code, w, l);
    const int what = int(e.scanCode ? e.scanCode : 512 + e.vkCode) + (extended ? 256 : 0);
    const auto held = [](int scan) { return app.sentKeys.count(scan) || app.sentKeys.count(scan + 256) || app.hereKeys.count(scan) || app.hereKeys.count(scan + 256); };
    if (down && e.vkCode == VK_RETURN && !extended && app.shared >= 0 && held(0x1D) && held(0x38)) {
        if (!app.sentKeys.count(what)) // basılı tutulunca bir kez
            PostThreadMessageW(app.thread, kSwitch, 0, 0);
        app.sentKeys.insert(what); // bırakılması da burada görünmez
        return 1;
    }
    if (passes(app.hereKeys, app.sentKeys, what, down))
        return CallNextHookEx(nullptr, code, w, l);
    if (!app.away)
        return 1;
    if (down && e.vkCode == VK_ESCAPE && held(0x1D) && held(0x38)) {
        PostThreadMessageW(app.thread, kBack, 0, 0);
        return 1;
    }
    say({Act::Key, int(e.vkCode & 0xFF), int(e.scanCode), extended, down});
    return 1;
}

bool hook()
{
    if (app.mouse)
        UnhookWindowsHookEx(app.mouse);
    if (app.keys)
        UnhookWindowsHookEx(app.keys);
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    app.mouse = SetWindowsHookExW(WH_MOUSE_LL, onMouse, inst, 0);
    app.keys = SetWindowsHookExW(WH_KEYBOARD_LL, onKey, inst, 0);
    return app.mouse && app.keys;
}

void CALLBACK onDesktop(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) { comeBack(std::nullopt, true); }

void look() // iki saniyede bir
{
    readDesk();
    POINT now;
    if (GetCursorPos(&now) && (now.x != app.last.x || now.y != app.last.y)) {
        if (!app.seen)
            hook(); // Windows, bir an yavaş kalan hook'u sessizce söker
        app.last = now;
    }
    app.seen = false;
    // Kilit ekranında bırakılan tuşu duymayız: gerçekte basılı olmayan unutulur
    for (auto it = app.hereButtons.begin(); it != app.hereButtons.end();) {
        const int vk[] = {0, VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2};
        it = GetAsyncKeyState(vk[*it]) & 0x8000 ? std::next(it) : app.hereButtons.erase(it);
    }
}

void obey(const std::string& line)
{
    std::istringstream words(line);
    std::string first;
    words >> first;
    if (line == "birak") {
        comeBack(std::nullopt, false);
    } else if (const auto act = readAct(line); act && act->what == Act::Back) {
        comeBack(act->a, false);
    } else if (first == "ortak") {
        int who = -1;
        words >> who;
        app.shared = who;
        if (app.away && app.side == 0 && app.who != who)
            comeBack(std::nullopt, true);
    } else if (first == "yerler") {
        app.others.clear();
        int who = 0;
        for (Box b; words >> who >> b.l >> b.t >> b.r >> b.b;)
            app.others[who] = b;
        if (app.away && app.side != 0 && !app.others.count(app.who))
            comeBack(std::nullopt, true);
    }
}

// ---------------------------------------------------------------- Gardi'yle konuşma

void speak()
{
    const HANDLE to = GetStdHandle(STD_OUTPUT_HANDLE);
    for (;;) {
        std::string text;
        {
            std::unique_lock<std::mutex> hold(out.lock);
            out.wake.wait(hold, [] { return out.hello || !out.acts.empty(); });
            if (std::exchange(out.hello, false))
                text = "hazir\n";
            for (const Act& a : out.acts)
                text += write(a) + '\n';
            out.acts.clear();
        }
        DWORD n = 0;
        if (!WriteFile(to, text.data(), DWORD(text.size()), &n, nullptr)) {
            PostThreadMessageW(app.thread, WM_QUIT, 0, 0);
            return;
        }
    }
}
void listen()
{
    const HANDLE from = GetStdHandle(STD_INPUT_HANDLE);
    std::string buffer;
    char chunk[1024];
    DWORD n = 0;
    while (ReadFile(from, chunk, sizeof chunk, &n, nullptr) && n > 0) {
        buffer.append(chunk, n);
        for (size_t end; (end = buffer.find('\n')) != std::string::npos; buffer.erase(0, end + 1)) {
            std::string line = buffer.substr(0, end);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            auto* s = new std::string(line);
            if (!PostThreadMessageW(app.thread, kLine, 0, LPARAM(s)))
                delete s;
        }
        if (buffer.size() > 1024)
            buffer.clear();
    }
    PostThreadMessageW(app.thread, WM_QUIT, 0, 0); // Gardi kapandı
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    if (GetFileType(GetStdHandle(STD_INPUT_HANDLE)) != FILE_TYPE_PIPE) {
        MessageBoxW(nullptr, L"Bu programı Gardi kendisi çalıştırır; ayrıca açman gerekmez.", L"Gardi Kumanda", MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    MSG m;
    PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // ileti kuyruğu, iş parçacıklarından önce
    app.thread = GetCurrentThreadId();
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS); // hook bütün fareyi bekletir: önce biz

    WNDCLASSW c{};
    c.lpfnWndProc = DefWindowProcW;
    c.hInstance = inst;
    c.lpszClassName = L"GardiKumanda";
    BYTE none[128], zero[128]; // görünmeyen imleç
    memset(none, 0xFF, sizeof none);
    memset(zero, 0, sizeof zero);
    c.hCursor = CreateCursor(inst, 0, 0, 32, 32, none, zero);
    RegisterClassW(&c);
    app.cover = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, c.lpszClassName, L"", WS_POPUP, 0, 0, kCover, kCover, nullptr, nullptr, inst, nullptr);
    SetLayeredWindowAttributes(app.cover, 0, 1, LWA_ALPHA);

    readDesk();
    GetCursorPos(&app.last);
    if (!hook())
        return 2;
    const HWINEVENTHOOK desktop = SetWinEventHook(EVENT_SYSTEM_DESKTOPSWITCH, EVENT_SYSTEM_DESKTOPSWITCH, nullptr, onDesktop, 0, 0, WINEVENT_OUTOFCONTEXT);
    SetTimer(nullptr, 0, 2000, nullptr);
    std::thread(speak).detach(); // süreçle birlikte biterler
    std::thread(listen).detach();

    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.hwnd) {
            DispatchMessageW(&m);
            continue;
        }
        switch (m.message) {
        case kLine: {
            const std::unique_ptr<std::string> line(reinterpret_cast<std::string*>(m.lParam));
            obey(*line);
            break;
        }
        case kGo: park(); break;
        case kBack: comeBack(std::nullopt, true); break;
        case kSwitch: // aynı kısayol götürür ve getirir
            if (app.away)
                comeBack(std::nullopt, true);
            else if (app.shared >= 0)
                leave(0, app.shared, 32768);
            break;
        case WM_TIMER: look(); break;
        }
    }
    comeBack(std::nullopt, false);
    UnhookWindowsHookEx(app.mouse);
    UnhookWindowsHookEx(app.keys);
    if (desktop)
        UnhookWinEvent(desktop);
    ExitProcess(0);
}
