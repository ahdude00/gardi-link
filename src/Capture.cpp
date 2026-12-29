// Ekranı almak: Windows'un Desktop Duplication'ı yalnızca değişeni verir. Vermediği yerde (döndürülmüş ekran, bazı ekran
// kartları) ekran olağan yoldan kopyalanır, daha yavaş ama hep çalışır. Yalnızca ana ekran.
#include "Screen.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>

namespace gardi {
namespace {

using Clock = std::chrono::steady_clock;
using Microsoft::WRL::ComPtr;

Box around(Box a, const Box& b)
{
    if (a.l >= a.r || a.t >= a.b)
        return b;
    return {std::min(a.l, b.l), std::min(a.t, b.t), std::max(a.r, b.r), std::max(a.b, b.b)};
}

// İmlecin resmi bir siyah bir beyaz zemine çizilir; aradaki fark saydamlığı verir. Eski, zemini ters çeviren imleçler
// (metin imleci) siyah, çevresi beyaz çizilir: ters çevirme taşınamaz.
std::optional<Look> lookOf(HCURSOR cursor)
{
    ICONINFO info{};
    if (!cursor || !GetIconInfo(cursor, &info))
        return std::nullopt;
    BITMAP b{};
    GetObjectW(info.hbmMask, sizeof b, &b);
    Look out;
    out.w = std::clamp(int(b.bmWidth), 1, 256);
    out.h = std::clamp(int(info.hbmColor ? b.bmHeight : b.bmHeight / 2), 1, 256);
    out.hotX = std::clamp(int(info.xHotspot), 0, out.w - 1);
    out.hotY = std::clamp(int(info.yHotspot), 0, out.h - 1);
    DeleteObject(info.hbmMask);
    if (info.hbmColor)
        DeleteObject(info.hbmColor);

    const size_t n = size_t(out.w) * size_t(out.h);
    std::vector<uint32_t> on[2];
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), out.w, -out.h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    const HDC dc = CreateCompatibleDC(nullptr);
    for (int i = 0; i < 2; ++i) {
        void* bits = nullptr;
        const HBITMAP map = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!map)
            break;
        const HGDIOBJ old = SelectObject(dc, map);
        std::fill_n(static_cast<uint32_t*>(bits), n, i ? 0x00FFFFFFu : 0u);
        DrawIconEx(dc, 0, 0, cursor, out.w, out.h, 0, nullptr, DI_NORMAL);
        GdiFlush();
        on[i].assign(static_cast<uint32_t*>(bits), static_cast<uint32_t*>(bits) + n);
        SelectObject(dc, old);
        DeleteObject(map);
    }
    DeleteDC(dc);
    if (on[0].size() != n || on[1].size() != n)
        return std::nullopt;

    out.px.assign(n * 4, 0);
    std::vector<bool> inverse(n);
    bool any = false;
    for (size_t i = 0; i < n; ++i) {
        const int black = int(on[0][i] >> 8 & 0xFF), white = int(on[1][i] >> 8 & 0xFF);
        if (black > white + 8) {
            inverse[i] = any = true;
            out.px[4 * i + 3] = 255;
            continue;
        }
        const int alpha = std::clamp(255 - (white - black), 0, 255);
        for (int c = 0; c < 3; ++c)
            out.px[4 * i + size_t(c)] = uint8_t(std::min(int(on[0][i] >> (8 * c) & 0xFF), alpha));
        out.px[4 * i + 3] = uint8_t(alpha);
    }
    for (int y = 0; any && y < out.h; ++y)
        for (int x = 0; x < out.w; ++x) {
            const size_t i = size_t(y) * size_t(out.w) + size_t(x);
            if (out.px[4 * i + 3])
                continue;
            for (const auto& [dx, dy] : {std::pair(-1, 0), std::pair(1, 0), std::pair(0, -1), std::pair(0, 1)}) {
                const int u = x + dx, v = y + dy;
                if (u >= 0 && v >= 0 && u < out.w && v < out.h && inverse[size_t(v) * size_t(out.w) + size_t(u)]) {
                    std::fill_n(out.px.begin() + std::ptrdiff_t(4 * i), 4, uint8_t(255));
                    break;
                }
            }
        }
    return out;
}

class WindowsScreen : public ScreenSource {
public:
    WindowsScreen()
    {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED); // bakılırken ekran kapanmasın
    }
    ~WindowsScreen() override
    {
        close();
        closePlain();
        SetThreadExecutionState(ES_CONTINUOUS);
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
    }

    ScreenState next(int ms, Box& changed) override
    {
        // İzin ekranı ve kilit ekranı ayrı bir masaüstüdür, bize açılmaz
        const HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
        if (!desk) {
            close();
            return ScreenState::Protected;
        }
        CloseDesktop(desk);
        const POINT zero{0, 0};
        MONITORINFO mi{};
        mi.cbSize = sizeof mi;
        if (!GetMonitorInfoW(MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY), &mi))
            return ScreenState::NoDisplay;
        const Size size{mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top};
        if (size.w < 2 || size.h < 2)
            return ScreenState::NoDisplay;
        if (size.w != m_picture.w || size.h != m_picture.h) {
            close();
            closePlain();
            m_picture.resize(size.w, size.h);
            m_whole = true;
        }
        if (!m_duplicate && Clock::now() >= m_retry && !open(size))
            m_retry = Clock::now() + std::chrono::seconds(m_plainOnly ? 3600 : 2);
        if (m_duplicate && duplicated(ms, changed))
            return ScreenState::Showing;
        if (m_duplicate)
            return ScreenState::Showing; // değişen yok
        return plain(size, ms, changed) ? ScreenState::Showing : ScreenState::NoDisplay;
    }

    const Picture& picture() const override { return m_picture; }

    Pointer pointer(std::optional<Look>& look) override
    {
        CURSORINFO c{};
        c.cbSize = sizeof c;
        if (!GetCursorInfo(&c))
            return m_pointer;
        m_pointer.shown = c.flags == CURSOR_SHOWING && c.hCursor;
        m_pointer.x = c.ptScreenPos.x;
        m_pointer.y = c.ptScreenPos.y;
        if (m_pointer.shown && c.hCursor != m_cursor) {
            m_cursor = c.hCursor;
            look = lookOf(c.hCursor);
        }
        return m_pointer;
    }

private:
    bool open(Size size)
    {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            return false;
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) == S_OK; ++i) {
            ComPtr<IDXGIOutput> output;
            for (UINT k = 0; adapter->EnumOutputs(k, output.ReleaseAndGetAddressOf()) == S_OK; ++k) {
                DXGI_OUTPUT_DESC d{};
                if (FAILED(output->GetDesc(&d)) || !d.AttachedToDesktop || d.DesktopCoordinates.left != 0 || d.DesktopCoordinates.top != 0)
                    continue;
                if (d.Rotation != DXGI_MODE_ROTATION_IDENTITY && d.Rotation != DXGI_MODE_ROTATION_UNSPECIFIED) {
                    m_plainOnly = true;
                    return false;
                }
                ComPtr<IDXGIOutput1> one;
                if (FAILED(output.As(&one)) || FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &m_device, nullptr, &m_context)))
                    return close(), false;
                const HRESULT hr = one->DuplicateOutput(m_device.Get(), &m_duplicate);
                if (FAILED(hr)) {
                    m_plainOnly = hr == DXGI_ERROR_UNSUPPORTED;
                    return close(), false;
                }
                DXGI_OUTDUPL_DESC got{};
                m_duplicate->GetDesc(&got);
                D3D11_TEXTURE2D_DESC t{};
                t.Width = got.ModeDesc.Width;
                t.Height = got.ModeDesc.Height;
                t.MipLevels = t.ArraySize = t.SampleDesc.Count = 1;
                t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                t.Usage = D3D11_USAGE_STAGING;
                t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (int(t.Width) != size.w || int(t.Height) != size.h || FAILED(m_device->CreateTexture2D(&t, nullptr, &m_staging)))
                    return close(), false;
                m_whole = true;
                closePlain();
                return true;
            }
        }
        return false;
    }
    void close()
    {
        if (m_duplicate && m_held)
            m_duplicate->ReleaseFrame();
        m_held = false;
        m_duplicate.Reset();
        m_staging.Reset();
        m_context.Reset();
        m_device.Reset();
    }

    bool duplicated(int ms, Box& changed)
    {
        if (m_held) // beklemeden hemen önce bırakılır: aradaki değişiklikler birikir
            m_duplicate->ReleaseFrame();
        m_held = false;
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        const HRESULT hr = m_duplicate->AcquireNextFrame(UINT(ms), &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT)
            return false;
        if (FAILED(hr)) { // ekranın düzeni değişti: hemen yeniden açılır
            close();
            m_retry = {};
            return false;
        }
        m_held = true;
        const Box all{0, 0, m_picture.w, m_picture.h};
        Box part{};
        if (m_whole)
            part = all;
        else if (info.LastPresentTime.QuadPart != 0)
            part = dirty(info.TotalMetadataBufferSize);
        else
            return false; // yalnızca imleç
        part = {std::max(part.l, 0), std::max(part.t, 0), std::min(part.r, all.r), std::min(part.b, all.b)};
        ComPtr<ID3D11Texture2D> texture;
        if (part.l >= part.r || part.t >= part.b || FAILED(resource.As(&texture)))
            return false;
        const D3D11_BOX box{UINT(part.l), UINT(part.t), 0, UINT(part.r), UINT(part.b), 1};
        m_context->CopySubresourceRegion(m_staging.Get(), 0, box.left, box.top, 0, texture.Get(), 0, &box);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(m_context->Map(m_staging.Get(), 0, D3D11_MAP_READ, 0, &map))) {
            close();
            m_retry = {};
            return false;
        }
        const size_t n = size_t(part.r - part.l) * 4, stride = size_t(m_picture.w) * 4;
        for (int y = part.t; y < part.b; ++y)
            std::memcpy(m_picture.px.data() + size_t(y) * stride + size_t(part.l) * 4, static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch + size_t(part.l) * 4, n);
        m_context->Unmap(m_staging.Get(), 0);
        if (info.LastPresentTime.QuadPart != 0) // ilk verdiği boş olabilir: gerçeği gelene kadar hep bütünü alınır
            m_whole = false;
        changed = part;
        return true;
    }
    Box dirty(UINT size)
    {
        const Box all{0, 0, m_picture.w, m_picture.h};
        if (size == 0)
            return all;
        m_meta.resize(size);
        Box out{};
        UINT used = 0;
        if (FAILED(m_duplicate->GetFrameMoveRects(size, reinterpret_cast<DXGI_OUTDUPL_MOVE_RECT*>(m_meta.data()), &used)))
            return all;
        for (UINT i = 0; i < used / sizeof(DXGI_OUTDUPL_MOVE_RECT); ++i) {
            const RECT& r = reinterpret_cast<const DXGI_OUTDUPL_MOVE_RECT*>(m_meta.data())[i].DestinationRect;
            out = around(out, {r.left, r.top, r.right, r.bottom});
        }
        if (FAILED(m_duplicate->GetFrameDirtyRects(size, reinterpret_cast<RECT*>(m_meta.data()), &used)))
            return all;
        for (UINT i = 0; i < used / sizeof(RECT); ++i) {
            const RECT& r = reinterpret_cast<const RECT*>(m_meta.data())[i];
            out = around(out, {r.left, r.top, r.right, r.bottom});
        }
        return out;
    }

    // Olağan kopyalama; değişen satırlar eskisiyle karşılaştırılarak bulunur
    bool plain(Size size, int ms, Box& changed)
    {
        const auto wait = m_plainAt + std::chrono::milliseconds(33) - Clock::now();
        if (const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(wait).count(); left > 0) {
            Sleep(DWORD(std::min<int64_t>(left, ms)));
            if (left > ms)
                return true;
        }
        m_plainAt = Clock::now();
        if (!m_dc) {
            BITMAPINFO bi{};
            bi.bmiHeader = {sizeof(BITMAPINFOHEADER), size.w, -size.h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
            m_dc = CreateCompatibleDC(nullptr);
            m_map = CreateDIBSection(m_dc, &bi, DIB_RGB_COLORS, &m_bits, nullptr, 0);
            if (!m_map) {
                closePlain();
                return false;
            }
            m_old = SelectObject(m_dc, m_map);
            m_whole = true;
        }
        const HDC screen = GetDC(nullptr);
        const bool ok = BitBlt(m_dc, 0, 0, size.w, size.h, screen, 0, 0, SRCCOPY | CAPTUREBLT) != 0;
        ReleaseDC(nullptr, screen);
        if (!ok)
            return true; // masaüstü değişirken olur
        GdiFlush();
        const size_t stride = size_t(size.w) * 4;
        int first = size.h, last = -1;
        for (int y = 0; y < size.h; ++y) {
            const uint8_t* now = static_cast<const uint8_t*>(m_bits) + size_t(y) * stride;
            uint8_t* before = m_picture.px.data() + size_t(y) * stride;
            if (m_whole || std::memcmp(now, before, stride) != 0) {
                std::memcpy(before, now, stride);
                first = std::min(first, y);
                last = y;
            }
        }
        m_whole = false;
        if (last >= first)
            changed = {0, first, size.w, last + 1};
        return true;
    }
    void closePlain()
    {
        if (m_dc) {
            if (m_old)
                SelectObject(m_dc, m_old);
            DeleteDC(m_dc);
        }
        if (m_map)
            DeleteObject(m_map);
        m_dc = nullptr;
        m_map = nullptr;
        m_old = nullptr;
        m_bits = nullptr;
    }

    Picture m_picture;
    bool m_whole = true, m_held = false, m_plainOnly = false;
    Clock::time_point m_retry{}, m_plainAt{};
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<ID3D11Texture2D> m_staging;
    ComPtr<IDXGIOutputDuplication> m_duplicate;
    std::vector<uint8_t> m_meta;
    HDC m_dc = nullptr;
    HBITMAP m_map = nullptr;
    HGDIOBJ m_old = nullptr;
    void* m_bits = nullptr;
    Pointer m_pointer;
    HCURSOR m_cursor = nullptr;
};

} // namespace

ScreenParts windowsScreen()
{
    return {[] { return std::make_unique<WindowsScreen>(); }, windowsEncoder};
}

} // namespace gardi
