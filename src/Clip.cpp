#include "Clip.h"

#include <windows.h>

namespace gardi {
namespace {

UINT named(const wchar_t* name) { return RegisterClipboardFormatW(name); }
UINT formatOf(ClipPart::Kind k)
{
    static const UINT html = named(L"HTML Format"), rtf = named(L"Rich Text Format"), png = named(L"PNG");
    switch (k) {
    case ClipPart::Text: return CF_UNICODETEXT;
    case ClipPart::Html: return html;
    case ClipPart::Rtf: return rtf;
    case ClipPart::Dib: return CF_DIB;
    case ClipPart::Png: return png;
    }
    return 0;
}

struct Opened { // başka bir program tutuyor olabilir: kısa süre dener
    explicit Opened(HWND owner)
    {
        for (int i = 0; i < 25 && !(ok = OpenClipboard(owner) != 0); ++i)
            Sleep(20);
    }
    ~Opened()
    {
        if (ok)
            CloseClipboard();
    }
    bool ok = false;
};

std::optional<Bytes> dataOf(UINT format, size_t most)
{
    if (!format || !IsClipboardFormatAvailable(format))
        return std::nullopt;
    const HANDLE h = GetClipboardData(format);
    const size_t n = h ? GlobalSize(h) : 0;
    if (n == 0 || n > most)
        return std::nullopt;
    const auto* p = static_cast<const uint8_t*>(GlobalLock(h));
    if (!p)
        return std::nullopt;
    Bytes b(p, p + n);
    GlobalUnlock(h);
    return b;
}

// Parola yöneticileri ve gizli sekmeler böyle işaretler; Windows'un pano geçmişi de buna uyar
bool secret()
{
    static const UINT never[] = {named(L"ExcludeClipboardContentFromMonitorProcessing"), named(L"Clipboard Viewer Ignore")};
    static const UINT unless[] = {named(L"CanIncludeInClipboardHistory"), named(L"CanUploadToCloudClipboard")};
    for (const UINT f : never)
        if (IsClipboardFormatAvailable(f))
            return true;
    for (const UINT f : unless)
        if (const auto b = dataOf(f, 64); b && b->size() >= 4 && Reader(*b).u32() == 0)
            return true;
    return false;
}

} // namespace

Clip::Clip()
{
    m_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_thread = std::thread([this] { run(); });
}

Clip::~Clip()
{
    stop();
    CloseHandle(HANDLE(m_wake));
}

void Clip::stop()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_stop = true;
        SetEvent(HANDLE(m_wake));
    }
    if (m_thread.joinable())
        m_thread.join();
}

void Clip::post(std::function<void()> f)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    if (m_stop)
        return;
    m_tasks.push_back(std::move(f));
    SetEvent(HANDLE(m_wake));
}

void Clip::run()
{
    m_window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    while (!m_stop) {
        std::function<void()> f;
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            if (!m_tasks.empty()) {
                f = std::move(m_tasks.front());
                m_tasks.pop_front();
            }
        }
        if (f)
            f();
        else // pano boşaltılınca sahibine söylenir: penceremiz hemen cevap versin, kopyalayan beklemesin
            MsgWaitForMultipleObjects(1, reinterpret_cast<HANDLE*>(&m_wake), FALSE, INFINITE, QS_ALLINPUT);
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);)
            DispatchMessageW(&m);
    }
    m_tasks.clear();
    if (m_window)
        DestroyWindow(HWND(m_window)); // koyduklarımız panoda kalır
}

void Clip::offer(const Key& to, Send send)
{
    post([this, to, send = std::move(send)] {
        const auto known = m_known.find(to);
        if (known != m_known.end() && known->second == GetClipboardSequenceNumber())
            return;
        uint32_t number = 0;
        const auto all = read(&number);
        if (!number)
            return; // açılamadı: bir dahaki geçişte
        if (!all || send(*all, m_stop))
            m_known[to] = number;
    });
}

void Clip::expect(const Key& from)
{
    const uint32_t now = GetClipboardSequenceNumber(); // şimdi: sıradaki işler bitene kadar değişmiş olabilir
    post([this, from, now] { m_expected[from] = now; });
}

void Clip::take(const Key& from, Bytes all)
{
    post([this, from, all = std::move(all)] {
        const auto it = m_expected.find(from);
        if (it == m_expected.end())
            return;
        const uint32_t before = it->second;
        m_expected.erase(it);
        const auto parts = unpackClip(all);
        if (!parts || before != GetClipboardSequenceNumber())
            return;
        if (write(*parts))
            m_known[from] = GetClipboardSequenceNumber(); // ona geri gitmesin
    });
}

void Clip::forget(const Key& who)
{
    post([this, who] {
        m_known.erase(who);
        m_expected.erase(who);
    });
}

std::optional<Bytes> Clip::read(uint32_t* number)
{
    const Opened open{HWND(m_window)};
    if (!open.ok)
        return std::nullopt;
    *number = GetClipboardSequenceNumber();
    if (secret())
        return std::nullopt;
    std::vector<ClipPart> parts;
    size_t left = kMaxClip - 64;
    const auto add = [&](ClipPart::Kind k) {
        auto b = dataOf(formatOf(k), left);
        if (!b)
            return false;
        if (k == ClipPart::Text) { // ayrılan yer metinden uzun olabilir
            size_t n = 0;
            while (n + 1 < b->size() && ((*b)[n] || (*b)[n + 1]))
                n += 2;
            b->resize(n);
        }
        if (b->empty() || (k == ClipPart::Dib && !soundDib(*b)))
            return false;
        left -= b->size();
        parts.push_back({k, std::move(*b)});
        return true;
    };
    if (add(ClipPart::Text)) { // Excel gibi programlar yazının yanında resmini de koyar: gerekmez
        add(ClipPart::Html);
        add(ClipPart::Rtf);
    } else {
        add(ClipPart::Dib);
        add(ClipPart::Png);
    }
    if (parts.empty())
        return std::nullopt;
    return packClip(parts);
}

bool Clip::write(const std::vector<ClipPart>& parts)
{
    const Opened open{HWND(m_window)};
    if (!open.ok || !EmptyClipboard())
        return false;
    bool any = false;
    for (const ClipPart& p : parts) {
        const HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, p.data.size() + 2); // sonunda sıfır
        void* to = h ? GlobalLock(h) : nullptr;
        if (!to) {
            if (h)
                GlobalFree(h);
            continue;
        }
        memcpy(to, p.data.data(), p.data.size());
        GlobalUnlock(h);
        if (SetClipboardData(formatOf(p.kind), h))
            any = true;
        else
            GlobalFree(h);
    }
    return any;
}

} // namespace gardi
