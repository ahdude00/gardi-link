#include "Hands.h"

#include <shellscalingapi.h>

#include <algorithm>
#include <cmath>
#include <utility>

using namespace gardi;

namespace {

BOOL CALLBACK addScreen(HMONITOR, HDC, LPRECT r, LPARAM to)
{
    reinterpret_cast<std::vector<Box>*>(to)->push_back({r->left, r->top, r->right, r->bottom});
    return TRUE;
}
Desk desk()
{
    std::vector<Box> all;
    EnumDisplayMonitors(nullptr, nullptr, addScreen, LPARAM(&all));
    return Desk(std::move(all));
}

void send(INPUT in) { SendInput(1, &in, sizeof in); }
void mouse(DWORD flags, DWORD data = 0, LONG x = 0, LONG y = 0)
{
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = flags;
    in.mi.mouseData = data;
    in.mi.dx = x;
    in.mi.dy = y;
    send(in);
}

bool setMouseKeys(DWORD flags, DWORD* old)
{
    MOUSEKEYS k{sizeof k};
    if (!SystemParametersInfoW(SPI_GETMOUSEKEYS, sizeof k, &k, 0))
        return false;
    if (old)
        *old = k.dwFlags;
    k.dwFlags = flags;
    return SystemParametersInfoW(SPI_SETMOUSEKEYS, sizeof k, &k, 0) != 0; // kaydedilmez, oturum kapanınca unutulur
}

} // namespace

void Hands::act(const Key& from, const std::string& line, const std::function<void(const std::string&)>& reply)
{
    const auto a = readAct(line);
    if (!a)
        return;
    const std::lock_guard<std::mutex> hold(m_lock);
    if (a->what == Act::Enter || a->what == Act::Window) {
        letGo();
        m_from = from;
        return enter(*a);
    }
    if (m_from != from) // geri döndükten sonra yolda kalanlar
        return;
    switch (a->what) {
    case Act::Move:
        if (move(*a)) {
            const Act back{Act::Back, m_desk.level(m_side, m_put)};
            letGo();
            m_from.reset();
            reply(write(back));
        }
        break;
    case Act::At:
        if (!m_window || m_desk.empty())
            break;
        m_x = a->a; // ana ekranın sol üstü Windows'un sıfır noktasıdır
        m_y = a->b;
        put();
        break;
    case Act::Button: button(a->a, a->b != 0); break;
    case Act::Wheel:
        if (a->a)
            mouse(MOUSEEVENTF_WHEEL, DWORD(a->a));
        if (a->b)
            mouse(MOUSEEVENTF_HWHEEL, DWORD(a->b));
        break;
    case Act::Key: key(a->a, a->b, a->c != 0, a->d != 0); break;
    case Act::Leave:
        letGo();
        m_from.reset();
        break;
    default: break;
    }
}

void Hands::drop(const Key& from)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    if (m_from != from)
        return;
    letGo();
    m_from.reset();
}

void Hands::release()
{
    const std::lock_guard<std::mutex> hold(m_lock);
    letGo();
    m_from.reset();
}

std::string Hands::screen()
{
    const Desk d = desk();
    UINT dpi = 96, same = 96;
    GetDpiForMonitor(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), MDT_EFFECTIVE_DPI, &dpi, &same);
    return write({Act::Screen, d.all().r - d.all().l, d.all().b - d.all().t, int(dpi)});
}

void Hands::enter(const Act& a)
{
    m_desk = desk();
    m_window = a.what == Act::Window;
    m_side = -a.a; // onun sağından çıkan buraya soldan girer
    m_dpi = m_window ? 96 : a.c;
    Spot at = m_desk.entrance(m_side, a.b);
    if (POINT now; m_window && GetCursorPos(&now))
        at = {now.x, now.y};
    m_x = at.x;
    m_y = at.y;
    m_since = int64_t(GetTickCount64());
    m_push.reset();
    if (DWORD old = 0; !GetSystemMetrics(SM_MOUSEPRESENT) && setMouseKeys(MKF_AVAILABLE | MKF_MOUSEKEYSON | MKF_REPLACENUMBERS, &old))
        m_mouseKeys = old;
    SetThreadExecutionState(ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED); // ekranı kapanmışsa açılsın
    if (!m_window)
        put();
}

void Hands::put()
{
    m_put = m_desk.nearest(m_x, m_y);
    const Box& all = m_desk.all();
    const double w = std::max(1, all.r - all.l), h = std::max(1, all.b - all.t);
    // Windows 65536'ya bölüp aşağı yuvarlar: pikselin ortası hedeflenir
    mouse(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, 0, LONG((m_put.x - all.l + .5) * 65536 / w), LONG((m_put.y - all.t + .5) * 65536 / h));
    m_putAt = int64_t(GetTickCount64());
}

bool Hands::move(const Act& a)
{
    if (m_desk.empty())
        return false;
    const int64_t now = int64_t(GetTickCount64());
    POINT real;
    if (now - m_putAt > 100 && GetCursorPos(&real) && (std::abs(real.x - m_put.x) > 2 || std::abs(real.y - m_put.y) > 2)) {
        m_desk = desk(); // buradaki fare oynatıldı ya da ekran değişti
        m_x = real.x;
        m_y = real.y;
    }
    UINT dpi = 96, same = 96;
    GetDpiForMonitor(MonitorFromPoint({m_put.x, m_put.y}, MONITOR_DEFAULTTONEAREST), MDT_EFFECTIVE_DPI, &dpi, &same);
    const double k = std::clamp(dpi / m_dpi, .25, 4.0); // iki ekranda da el aynı hızda gider
    const double x = m_x + a.a * k, y = m_y + a.b * k;
    const double out = m_side ? m_desk.beyond(m_side, x, y) : 0;
    const Spot in = m_desk.nearest(x, y);
    m_x = std::abs(x - in.x) < 1 ? x : in.x; // küsuratı kalsın, dışarısı kalmasın
    m_y = std::abs(y - in.y) < 1 ? y : in.y;
    put();
    return out > 0 && m_buttons.empty() && now - m_since > 200 && m_push.add(out, now);
}

void Hands::button(int which, bool down)
{
    if (down)
        m_buttons.insert(which);
    else if (!m_buttons.erase(which))
        return; // basıldığını görmedik
    if (GetSystemMetrics(SM_SWAPBUTTON) && which <= 2)
        which = 3 - which;
    switch (which) {
    case 1: mouse(down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP); break;
    case 2: mouse(down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP); break;
    case 3: mouse(down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP); break;
    default: mouse(down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP, which == 4 ? XBUTTON1 : XBUTTON2); break;
    }
}

void Hands::key(int vk, int scan, bool extended, bool down)
{
    if (vk == VK_RSHIFT) // Windows ekli sağ Shift'i sahte sayar
        extended = false;
    if (down)
        m_keys.insert({vk, scan, extended});
    else if (!m_keys.erase({vk, scan, extended}))
        return;
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = WORD(vk);
    in.ki.wScan = WORD(scan);
    in.ki.dwFlags = (extended ? KEYEVENTF_EXTENDEDKEY : 0) | (down ? 0 : KEYEVENTF_KEYUP);
    // Tuşun yeri gider, harfini bu bilgisayarın klavye düzeni verir. Yeri belirsiz olanlar adıyla gider.
    if (scan && vk != VK_PAUSE && vk != VK_CANCEL && vk != VK_NUMLOCK && vk != VK_SNAPSHOT) {
        in.ki.wVk = 0;
        in.ki.dwFlags |= KEYEVENTF_SCANCODE;
    }
    send(in);
}

void Hands::letGo()
{
    for (const int b : std::set<int>(m_buttons))
        button(b, false);
    for (const auto& k : std::set<std::array<int, 3>>(m_keys))
        key(k[0], k[1], k[2] != 0, false);
    if (const auto old = std::exchange(m_mouseKeys, std::nullopt))
        setMouseKeys(*old, nullptr);
}
