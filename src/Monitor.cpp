#include "Monitor.h"

#include "Files.h"

#include <windows.h>
#include <highlevelmonitorconfigurationapi.h>
#include <lowlevelmonitorconfigurationapi.h>
#include <physicalmonitorenumerationapi.h>

#include <functional>
#include <map>

namespace gardi::monitor {
namespace {

constexpr BYTE kInput = 0x60;

std::string narrow(const wchar_t* s) { return utf8(fs::path(s)); }

// Windows'un ekran adından ("\\.\DISPLAY1") monitörün kendi adına
std::map<std::wstring, std::string> friendlyNames()
{
    std::map<std::wstring, std::string> out;
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS)
        return out;
    std::vector<DISPLAYCONFIG_PATH_INFO> p(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> m(modes);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, p.data(), &modes, m.data(), nullptr) != ERROR_SUCCESS)
        return out;
    for (UINT32 i = 0; i < paths; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof source, p[i].sourceInfo.adapterId, p[i].sourceInfo.id};
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof target, p[i].targetInfo.adapterId, p[i].targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS && DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS)
            out[source.viewGdiDeviceName] = narrow(target.monitorFriendlyDeviceName);
    }
    return out;
}

struct Visit {
    std::function<bool(HANDLE, const Info&)> each; // true: bu kadar yeter
    std::map<std::wstring, std::string> names;
    bool enough = false;
};

BOOL CALLBACK onScreen(HMONITOR h, HDC, LPRECT, LPARAM to)
{
    Visit& v = *reinterpret_cast<Visit*>(to);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof mi;
    DWORD n = 0;
    if (!GetMonitorInfoW(h, &mi) || !GetNumberOfPhysicalMonitorsFromHMONITOR(h, &n) || n == 0)
        return TRUE;
    std::vector<PHYSICAL_MONITOR> all(n);
    if (!GetPhysicalMonitorsFromHMONITOR(h, n, all.data()))
        return TRUE;
    for (DWORD i = 0; i < n && !v.enough; ++i) {
        Info info;
        DISPLAY_DEVICEW d{};
        d.cb = sizeof d;
        if (EnumDisplayDevicesW(mi.szDevice, i, &d, EDD_GET_DEVICE_INTERFACE_NAME))
            info.id = narrow(d.DeviceID);
        // generic_wstring ters bölüyü düz çevirir: marka aramasını etkilemez
        info.brand = readBrand(info.id).value_or(Brand{});
        const auto name = v.names.find(mi.szDevice);
        info.name = name != v.names.end() && !name->second.empty() ? name->second : "Monitör";
        v.enough = v.each(all[i].hPhysicalMonitor, info);
    }
    DestroyPhysicalMonitors(n, all.data());
    return !v.enough;
}

void visit(std::function<bool(HANDLE, const Info&)> each)
{
    Visit v{std::move(each), friendlyNames()};
    EnumDisplayMonitors(nullptr, nullptr, onScreen, LPARAM(&v));
}

std::optional<int> ask(HANDLE h)
{
    for (int i = 0; i < 3; ++i) { // ilk soruya cevap vermeyen monitör çok
        DWORD now = 0, most = 0;
        MC_VCP_CODE_TYPE type;
        if (GetVCPFeatureAndVCPFeatureReply(h, kInput, &type, &now, &most))
            return int(now & 0xFF); // üst baytı bazıları çöple doldurur
        Sleep(60);
    }
    return std::nullopt;
}
bool tell(HANDLE h, int input)
{
    for (int i = 0; i < 3; ++i) {
        if (SetVCPFeature(h, kInput, DWORD(input)))
            return true;
        Sleep(80);
    }
    return false;
}

} // namespace

std::vector<Info> list(bool inputs)
{
    std::vector<Info> out;
    visit([&](HANDLE h, const Info& about) {
        Info info = about;
        info.now = ask(h);
        DWORD n = 0;
        if (inputs && GetCapabilitiesStringLength(h, &n) && n > 0 && n < 65536) {
            std::string s(n, 0);
            if (CapabilitiesRequestAndCapabilitiesReply(h, s.data(), n))
                info.inputs = readInputs(s);
        }
        if (info.now || !info.inputs.empty())
            out.push_back(info);
        return false;
    });
    return out;
}

bool show(const std::string& id, int input)
{
    bool ok = false;
    visit([&](HANDLE h, const Info& info) { return info.id == id && (ok = tell(h, input), true); });
    return ok;
}

bool showOn(const Brand& brand, int input)
{
    const auto all = list(false);
    std::vector<std::string> fit;
    for (const Info& i : all)
        if (i.brand == brand)
            fit.push_back(i.id);
    if (fit.empty() && all.size() == 1) // girişine göre başka bir model numarası söyleyen monitörler var
        fit.push_back(all[0].id);
    bool ok = false;
    for (const std::string& id : fit)
        ok = show(id, input) || ok;
    return ok;
}

} // namespace gardi::monitor
