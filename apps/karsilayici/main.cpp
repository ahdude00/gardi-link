// Karşılayıcı: öbür bilgisayarda bir kez açılan küçük program. Kabloyu bekler, kodla eşleşir, gönderilen dosyaları alır;
// penceresine, "Gönder > Gardi"ye ya da Misafir Gardi'nin üstüne bırakılanı ana bilgisayara yollar. Ana bilgisayarın eşitlediği
// klasörlerin buradaki yerini tutar (SyncHost).
//
// İlk açılışta kendini kullanıcının klasörüne kopyalar, yönetici onayıyla güvenlik duvarına yalnızca bu program, bu kapı ve
// yalnızca aynı ağdaki bilgisayarlar için bir izin ekler, Windows ile başlar. "Kaldır" hepsini geri alır.
//
// Eşleştiği bilgisayardaki Gardi, kendi programını da yollar; Karşılayıcı onu açar ve ikisinin arasında haber taşır
// (Child). Fare ve klavye oradan buraya geçerse onları da burada o kullanır (Hands), oradan bu ekrana bakılırsa görüntüyü o
// yollar (ScreenHost).
//
//   --sessiz              penceresiz başlar (Windows açılırken)
//   --guncelle            Misafir Gardi'nin paketinden çıkan yeni sürüm: çalışanın yerine geçer
//   --yenileme            az önce yenilenemedi: bu açılışta yeniden denenmesin
//   --gonder <yol>...     çalışan Karşılayıcı'ya verir (Gönder menüsü)
//   --izin | --izin-sil   yönetici olarak: güvenlik duvarı kuralı
//   --deneme <klasör>     hiçbir şey kurmadan o klasörle çalışır; kodu <klasör>\kod.txt'ye yazar (derleme sunucusu)
#include "Child.h"
#include "Clip.h"
#include "Hands.h"
#include "Monitor.h"
#include "Screen.h"
#include "Sync.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <fstream>
#include <future>
#include <utility>

using namespace gardi;

namespace {

constexpr wchar_t kClass[] = L"GardiKarsilayici", kTitle[] = L"Gardi Karşılayıcı";
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", kRunName[] = L"GardiKarsilayici";
constexpr wchar_t kOwnKey[] = L"Software\\myGuard\\GardiKarsilayici";
constexpr UINT kUpdate = WM_APP + 1, kTray = WM_APP + 2, kShow = WM_APP + 3, kTask = WM_APP + 4;
constexpr ULONG_PTR kSend = 0x47524449; // WM_COPYDATA: UTF-16 yollar, her birinin sonunda sıfır
enum Id { Main = 100, Folder, Remove, Open, Quit, Incoming_, Synced = 1000 }; // Synced: her klasör için iki satır, aç ve değiştir

std::wstring wide(const std::string& s) { return pathOf(s).wstring(); }

fs::path known(const KNOWNFOLDERID& id)
{
    PWSTR p = nullptr;
    fs::path out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)))
        out = p;
    CoTaskMemFree(p);
    return out;
}
fs::path self()
{
    std::wstring s(32768, 0);
    s.resize(GetModuleFileNameW(nullptr, s.data(), DWORD(s.size())));
    return s;
}
fs::path place() { return known(FOLDERID_LocalAppData) / "Programs" / "GardiKarsilayici" / "Karsilayici.exe"; }

std::string computer()
{
    wchar_t name[256];
    DWORD n = 256;
    return GetComputerNameExW(ComputerNameDnsHostname, name, &n) ? utf8(fs::path(name)) : "Bilgisayar";
}

// ---------------------------------------------------------------- kurulum

// Yalnızca System32'deki netsh; komut satırını biz kurarız, dışarıdan bir şey girmez
bool netsh(const std::wstring& arguments)
{
    wchar_t dir[MAX_PATH];
    if (!GetSystemDirectoryW(dir, MAX_PATH))
        return false;
    const std::wstring exe = std::wstring(dir) + L"\\netsh.exe";
    std::wstring line = L"\"" + exe + L"\" advfirewall firewall " + arguments;
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    WaitForSingleObject(pi.hProcess, 30000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == 0;
}

int firewall(bool on)
{
    const std::wstring name = L"name=\"Gardi Karşılayıcı\"";
    netsh(L"delete rule " + name); // yoksa hata verir, önemi yok
    if (!on)
        return 0;
    const std::wstring common = L"add rule " + name + L" dir=in action=allow profile=any remoteip=localsubnet program=\"" + self().wstring() + L"\" localport=" + std::to_wstring(kPort) + L" protocol=";
    return netsh(common + L"TCP") && netsh(common + L"UDP") ? 0 : 1;
}

bool elevated(const fs::path& exe, const wchar_t* argument, HWND owner)
{
    SHELLEXECUTEINFOW i{sizeof i};
    i.fMask = SEE_MASK_NOCLOSEPROCESS;
    i.hwnd = owner;
    i.lpVerb = L"runas";
    const std::wstring file = exe.wstring();
    i.lpFile = file.c_str();
    i.lpParameters = argument;
    if (!ShellExecuteExW(&i) || !i.hProcess)
        return false; // "Hayır" dendi
    WaitForSingleObject(i.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(i.hProcess, &code);
    CloseHandle(i.hProcess);
    return code == 0;
}

uint64_t versionOf(const fs::path& exe)
{
    DWORD unused = 0;
    const DWORD n = GetFileVersionInfoSizeW(exe.c_str(), &unused);
    std::vector<BYTE> data(n);
    VS_FIXEDFILEINFO* info = nullptr;
    UINT size = 0;
    if (!n || !GetFileVersionInfoW(exe.c_str(), 0, n, data.data()) || !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &size) || !info)
        return 0;
    return uint64_t(info->dwFileVersionMS) << 32 | info->dwFileVersionLS;
}

// Çalışan Karşılayıcı'yı kapatır; kapandıysa ya da zaten yoksa true
bool closeOther()
{
    const HWND other = FindWindowW(kClass, nullptr);
    if (!other)
        return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(other, &pid);
    // Penceresi hemen kapanır ama bağlantıya güle güle deyip dosyasını bırakması birkaç saniye sürebilir: süreç beklenir
    const HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    PostMessageW(other, WM_COMMAND, Quit, 0);
    if (process) {
        WaitForSingleObject(process, 30000);
        CloseHandle(process);
    }
    for (int i = 0; i < 100 && FindWindowW(kClass, nullptr); ++i)
        Sleep(100);
    return !FindWindowW(kClass, nullptr);
}

bool installed()
{
    DWORD v = 0, n = sizeof v;
    std::error_code e;
    return RegGetValueW(HKEY_CURRENT_USER, kOwnKey, L"Izin", RRF_RT_REG_DWORD, nullptr, &v, &n) == ERROR_SUCCESS && v == 1 && fs::exists(place(), e);
}

void startWithWindows(bool on)
{
    if (on) {
        const std::wstring v = L"\"" + place().wstring() + L"\" --sessiz";
        RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunName, REG_SZ, v.c_str(), DWORD((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kRunName);
    }
}

// Dosyaya sağ tıklayınca "Gönder" altında görünen kısayol
fs::path sendTo() { return known(FOLDERID_SendTo) / L"Gardi (ana bilgisayara).lnk"; }
void offerInExplorer(bool on)
{
    std::error_code e;
    if (!on) {
        fs::remove(sendTo(), e);
        return;
    }
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    IShellLinkW* link = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        link->SetPath(place().c_str());
        link->SetArguments(L"--gonder");
        link->SetDescription(L"Gardi'yle ana bilgisayara gönderir");
        IPersistFile* file = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&file)))) {
            file->Save(sendTo().c_str(), TRUE);
            file->Release();
        }
        link->Release();
    }
    if (com)
        CoUninitialize();
}

// Gönder menüsünden: yolları çalışan kopyaya verir, o yoksa açar
int handToRunning(const std::vector<std::wstring>& paths)
{
    std::wstring all;
    for (const std::wstring& p : paths) {
        std::error_code e;
        const fs::path at = fs::absolute(p, e);
        if (!e && fs::exists(at, e))
            (all += at.wstring()) += L'\0';
    }
    HWND to = FindWindowW(kClass, nullptr);
    if (!to && installed())
        ShellExecuteW(nullptr, L"open", place().c_str(), L"--sessiz", nullptr, SW_SHOWNORMAL);
    for (int i = 0; i < 100 && !to; ++i) {
        Sleep(100);
        to = FindWindowW(kClass, nullptr);
    }
    COPYDATASTRUCT data{kSend, DWORD(all.size() * sizeof(wchar_t)), all.data()};
    DWORD_PTR taken = 0;
    if (all.empty() || !to || !SendMessageTimeoutW(to, WM_COPYDATA, 0, LPARAM(&data), SMTO_ABORTIFHUNG, 10000, &taken) || !taken) {
        MessageBoxW(nullptr, L"Gönderemedim. Karşılayıcı açık ve bir bilgisayarla eşleşmiş olmalı.", kTitle, MB_OK | MB_ICONINFORMATION);
        return 1;
    }
    return 0;
}

// Yerine kopyalar, izni alır, oradan başlatır
bool install(HWND owner)
{
    std::error_code e;
    const fs::path to = place();
    if (!fs::equivalent(self(), to, e)) {
        fs::create_directories(to.parent_path(), e);
        bool copied = false; // güvenlik programı dosyaya bakıyor olabilir
        for (int i = 0; i < 150 && !copied; ++i) {
            copied = CopyFileW(self().c_str(), to.c_str(), FALSE) != 0;
            if (!copied)
                Sleep(100);
        }
        if (!copied)
            return false;
    }
    if (!installed() && !elevated(to, L"--izin", owner)) // kural yola göredir, güncellemede durur
        return false;
    const DWORD one = 1;
    RegSetKeyValueW(HKEY_CURRENT_USER, kOwnKey, L"Izin", REG_DWORD, &one, sizeof one);
    startWithWindows(true);
    offerInExplorer(true);
    return true;
}

// ---------------------------------------------------------------- pencere

struct App {
    HWND window = nullptr, big = nullptr, small_ = nullptr, main = nullptr, folder = nullptr, remove = nullptr;
    HFONT fontBig = nullptr, fontSmall = nullptr;
    NOTIFYICONDATAW tray{sizeof tray};
    bool trial = false, silent = false;
    fs::path data, incoming;
    std::unique_ptr<Station> station;

    std::mutex lock; // aşağıdakiler Station'ın iş parçacıklarından da yazılır
    std::string code;
    std::wstring news;
    std::deque<std::function<void()>> tasks; // pencerenin iş parçacığında yapılacaklar

    Child guest;
    Hands hands;
    std::unique_ptr<Clip> clip;
    std::unique_ptr<SyncHost> sync;
    std::unique_ptr<ScreenHost> screen;
    std::optional<Key> watcher; // bu ekrana şu an bakan; lock altında
    std::atomic<Station*> wired{nullptr}; // station kurulup bitince; eşitleme bunu bekler
    std::optional<std::pair<Key, Act>> monitor; // o bilgisayarla aynı monitördeyiz, geri vereceğimiz giriş; lock altında
    Key guestOf{};          // misafirin konuştuğu bilgisayar
    bool guestHere = false; // o bilgisayar bağlı
    ULONGLONG guestSince = 0;
    std::vector<std::future<void>> sends; // taranmakta olan gönderiler; Station bunlardan sonra kapanır
} app;

void onUi(std::function<void()> f)
{
    {
        const std::lock_guard<std::mutex> hold(app.lock);
        app.tasks.push_back(std::move(f));
    }
    PostMessageW(app.window, kTask, 0, 0);
}
void refresh() { PostMessageW(app.window, kUpdate, 0, 0); }
void tellNews(const std::wstring& s)
{
    {
        const std::lock_guard<std::mutex> hold(app.lock);
        app.news = s;
    }
    refresh();
}

// ---------------------------------------------------------------- aynı monitör

// Ana bilgisayar dönüyor ya da kablo çıktı: monitör ona geri verilir. Onun kendi isteğini monitör duymayabilir, çünkü şu an
// bizi gösteriyor.
void giveMonitorBack(const Key& to)
{
    Act a;
    {
        const std::lock_guard<std::mutex> hold(app.lock);
        if (!app.monitor || app.monitor->first != to)
            return;
        a = app.monitor->second;
        app.monitor.reset();
    }
    onUi([a] { // DDC yavaştır: pencereyi de fareyi de bekletmesin
        app.sends.push_back(std::async(std::launch::async, [a] { monitor::showOn({a.b, a.c}, a.a); }));
    });
}

// ---------------------------------------------------------------- ana bilgisayara gönderme

std::string quoted(const std::string& s)
{
    std::string out = "\"";
    for (const char c : s) {
        char code[8];
        if (c == '"' || c == '\\')
            (out += '\\') += c;
        else if (uint8_t(c) < 0x20) {
            std::snprintf(code, sizeof code, "\\u%04x", unsigned(uint8_t(c)));
            out += code;
        } else
            out += c;
    }
    return out + '"';
}

// Pencere kapalıyken bildirim olarak da gösterir; pencerenin iş parçacığından
void announce(const std::wstring& s)
{
    tellNews(s);
    if (IsWindowVisible(app.window) || app.trial)
        return;
    NOTIFYICONDATAW n = app.tray;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_USER | NIIF_NOSOUND;
    n.hBalloonIcon = app.tray.hIcon;
    wcsncpy_s(n.szInfoTitle, L"Gardi", _TRUNCATE);
    wcsncpy_s(n.szInfo, s.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

// to boşsa misafirin geldiği, o da yoksa bağlı ya da eşleşilmiş ilk bilgisayar. false: gönderilecek kimse yok
bool sendItems(std::vector<fs::path> items, std::optional<Key> to, bool fromGuest)
{
    if (!app.station || items.empty())
        return false;
    const auto links = app.station->links();
    if (!to) {
        const auto peers = app.station->store().peers();
        if (peers.empty()) {
            announce(L"Önce ana bilgisayardaki Gardi'yle eşleşmeliyim.");
            return false;
        }
        to = app.guestHere ? app.guestOf : links.empty() ? peers.front().key : links.front().key;
    }
    app.sends.erase(std::remove_if(app.sends.begin(), app.sends.end(), [](std::future<void>& f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }), app.sends.end());
    app.sends.push_back(std::async(std::launch::async, [items = std::move(items), to = *to, fromGuest] { // büyük klasörü taramak sürebilir
        std::vector<std::string> skipped;
        const bool ok = app.station->send(to, items, Cargo::Files, &skipped).has_value();
        const std::string first = utf8(items[0].filename().empty() ? items[0].root_name() : items[0].filename());
        onUi([ok, first, more = items.size() - 1, skipped = skipped.size(), to, fromGuest] {
            if (fromGuest) // Gardi elinde paketle yola çıkar; ad boşsa götürecek bir şey yok
                app.guest.send("{\"op\":\"yolda\",\"ad\":" + quoted(ok ? first : "") + ",\"cok\":" + std::to_string(more) + "}");
            if (!ok)
                return announce(L"“" + wide(first) + L"” içinde gönderebileceğim bir şey yok.");
            const auto links = app.station->links();
            if (std::none_of(links.begin(), links.end(), [&](const Linked& l) { return l.key == to; }))
                announce(L"Aldım. Kablo takılınca “" + wide(first) + L"” gider.");
            else if (skipped)
                tellNews(std::to_wstring(skipped) + L" öğe okunamadığı için gitmiyor.");
        });
    }));
    return true;
}

void sent(const Progress& p, const Outcome& o) // Station'ın iş parçacığından
{
    const std::wstring name = L"“" + wide(p.name) + L"”" + (p.items > 1 ? L" ve " + std::to_wstring(p.items - 1) + L" öğe daha" : L"");
    std::wstring s;
    switch (o.how) {
    case Outcome::Ok: s = name + L" ana bilgisayarda."; break;
    case Outcome::Partial: s = name + L" gitti, " + std::to_wstring(o.missedCount) + L" dosya gidemedi."; break;
    case Outcome::Cancelled: s = name + L": vazgeçildi."; break;
    case Outcome::NoSpace: s = L"Ana bilgisayarda " + name + L" için yer yok."; break;
    case Outcome::Refused: s = L"Ana bilgisayar " + name + L" paketini almadı."; break;
    case Outcome::Failed: s = name + L" gönderilemedi."; break;
    }
    onUi([s] { announce(s); });
}

void closeStation()
{
    if (app.sync)
        app.sync->stop();
    if (app.screen)
        app.screen->stop();
    app.wired = nullptr;
    if (app.clip)
        app.clip->stop();
    app.sends.clear(); // tarama biter
    app.station.reset();
}

// ---------------------------------------------------------------- Misafir Gardi

fs::path guests() { return app.data / "misafir"; }
fs::path current() // kurulu olan; yoksa boş
{
    std::ifstream f(guests() / "simdiki.txt");
    std::string name;
    std::getline(f, name);
    std::error_code e;
    return !name.empty() && fs::exists(guests() / pathOf(name) / "Gardi.exe", e) ? guests() / pathOf(name) : fs::path();
}
// "surum-" ve 16 onaltılık hane: paketin içeriğinin özeti
bool isPackage(const std::string& name)
{
    return name.size() == 22 && name.compare(0, 6, "surum-") == 0 && name.find_first_not_of("0123456789abcdef", 6) == std::string::npos;
}

void openGuest()
{
    const fs::path dir = current();
    if (!app.guestHere || dir.empty() || app.guest.running())
        return;
    app.guestSince = GetTickCount64();
    const Key peer = app.guestOf;
    const bool ok = app.guest.start(dir / "Gardi.exe", L"--misafir", [peer, items = std::make_shared<std::vector<fs::path>>()](const std::string& line) {
                                        // "!" ile başlayan bizedir: üstüne bırakılanlar tek tek, sonra "!gonder"
                                        if (line.rfind("!yol ", 0) == 0)
                                            items->push_back(pathOf(line.substr(5)));
                                        else if (line == "!gonder")
                                            onUi([peer, all = std::exchange(*items, {})] { sendItems(all, peer, true); });
                                        else if (line[0] != '!')
                                            app.station->note(peer, "gardi", bytesOf(line));
                                    },
                                    [] {
                                        onUi([] {
                                            app.guest.stop();
                                            if (GetTickCount64() - app.guestSince > 60000)
                                                openGuest(); // çalışırken kapandı: yeniden
                                            else
                                                tellNews(L"Gardi burada açılamadı; dosyalar yine gelir.");
                                        });
                                    });
    if (!ok)
        return tellNews(L"Gardi burada açılamadı; dosyalar yine gelir.");
    app.guest.send("{\"op\":\"yapabilir\",\"gotur\":true}"); // eski Karşılayıcı bunu demez: misafir üstüne bırakılanı almaz
}

// Paketteki Karşılayıcı daha yeniyse o bizi kapatır, yerimize geçer
bool renew()
{
    const fs::path dir = current(), newer = dir / "Karsilayici.exe";
    if (app.trial || dir.empty() || versionOf(newer) <= versionOf(self()))
        return false;
    return INT_PTR(ShellExecuteW(nullptr, L"open", newer.c_str(), L"--guncelle", nullptr, SW_SHOWNORMAL)) > 32;
}

// Eşleştiğimiz bilgisayar programını yolladı: yerine konur, eskisinin yerine açılır
void takePackage(const fs::path& from)
{
    const std::string name = utf8(from.filename());
    std::error_code e;
    if (!isPackage(name) || !fs::exists(from / "Gardi.exe", e)) {
        fs::remove_all(from, e);
        return;
    }
    app.guest.stop();
    const fs::path to = guests() / pathOf(name);
    fs::create_directories(guests(), e);
    fs::remove_all(to, e);
    fs::rename(from, to, e);
    if (e)
        return tellNews(L"Gardi'yi yerine koyamadım.");
    std::ofstream(guests() / "simdiki.txt", std::ios::trunc) << name;
    for (fs::directory_iterator it(guests(), e); !e && it != fs::directory_iterator(); it.increment(e)) {
        std::error_code gone;
        if (isPackage(utf8(it->path().filename())) && it->path() != to)
            fs::remove_all(it->path(), gone);
    }
    app.station->setPackage(name.substr(6));
    if (!renew())
        openGuest();
}

// ---------------------------------------------------------------- klasör eşitleme

void startSync()
{
    const auto station = [] {
        while (!app.wired)
            Sleep(2);
        return app.wired.load();
    };
    SyncWire wire{[=](const Key& k, const Bytes& b) { return station()->sync(k, b); },
                  [=](const Key& k, const fs::path& root, const std::vector<std::string>& paths, const std::string& top) { return station()->sendInside(k, root, paths, top); },
                  [=](const TransferId& id) { station()->cancel(id); }};
    app.sync = std::make_unique<SyncHost>(app.data, computer(), std::move(wire),
                                          [](const std::string& name) {
                                              const bool plain = safePath(name) && name.find('/') == std::string::npos;
                                              return (app.trial ? app.data / "esitlenen klasorler" : known(FOLDERID_Documents) / "Gardi") / pathOf(plain ? name : "Klasör");
                                          },
                                          [] { refresh(); });
}

// ---------------------------------------------------------------- ekrana bakan

std::wstring nameOf(const Key& k)
{
    const auto p = app.station ? app.station->store().find(k) : std::nullopt;
    return p ? wide(p->name) : L"Ana bilgisayar";
}

void startScreen()
{
    app.screen = std::make_unique<ScreenHost>(windowsScreen(),
                                              [](const Key& k, const Bytes& b) {
                                                  Station* s = app.wired;
                                                  return s && s->screen(k, b);
                                              },
                                              [](const std::optional<Key>& who) {
                                                  {
                                                      const std::lock_guard<std::mutex> hold(app.lock);
                                                      app.watcher = who;
                                                  }
                                                  onUi([who] { // buradaki de bilsin
                                                      if (who)
                                                          announce(nameOf(*who) + L" bu ekranı görüyor.");
                                                      else
                                                          tellNews(L"");
                                                  });
                                              });
}

void chooseFolder(const SyncHost::Shared& s)
{
    IFileOpenDialog* d = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d))))
        return;
    d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    d->SetTitle((L"\"" + wide(s.name) + L"\" burada hangi klasörle eşitlensin?").c_str());
    IShellItem* item = nullptr;
    if (d->Show(app.window) == S_OK && SUCCEEDED(d->GetResult(&item))) {
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            const std::string why = app.sync->setFolder(s.id, path);
            CoTaskMemFree(path);
            if (!why.empty())
                MessageBoxW(app.window, (wide(why) + L".").c_str(), kTitle, MB_OK | MB_ICONINFORMATION);
        }
        item->Release();
    }
    d->Release();
}

void addSynced(HMENU menu) // her eşitlenen klasör için bir alt menü
{
    const auto all = app.sync ? app.sync->shared() : std::vector<SyncHost::Shared>();
    for (size_t i = 0; i < all.size() && i < 50; ++i) {
        const HMENU sub = CreatePopupMenu();
        AppendMenuW(sub, MF_STRING, Synced + UINT(i) * 2, L"Aç");
        AppendMenuW(sub, MF_STRING, Synced + UINT(i) * 2 + 1, L"Buradaki yerini değiştir…");
        AppendMenuW(menu, MF_POPUP, UINT_PTR(sub), (L"Eşitlenen: " + wide(all[i].name)).c_str());
    }
}

void startStation()
{
    Station::Options o;
    o.data = app.data;
    o.name = computer();
    o.version = GARDI_LINK_SURUM;
    o.listen = true;
    if (const fs::path dir = current(); !dir.empty())
        o.package = utf8(dir.filename()).substr(6);
    o.folder = [](Cargo c) {
        std::error_code e;
        if (c == Cargo::Package) {
            fs::create_directories(app.data / "paket", e);
            return app.data / "paket";
        }
        if (c == Cargo::Sync)
            return app.sync->folder();
        fs::create_directories(app.incoming, e);
        return app.incoming;
    };
    Station::Events e;
    e.code = [](const std::string& c) {
        {
            const std::lock_guard<std::mutex> hold(app.lock);
            app.code = c;
        }
        if (app.trial) {
            const fs::path at = app.data / "kod.txt", temp = app.data / "kod.yeni";
            std::ofstream(temp) << c;
            MoveFileExW(temp.c_str(), at.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        refresh();
    };
    e.paired = [](const std::optional<Peer>& p, Failure f) { tellNews(p ? wide(p->name) + L" ile eşleştik." : wide(text(f)) + L"."); };
    e.linked = [](const Linked& l) {
        refresh();
        onUi([key = l.key] {
            app.station->input(key, Hands::screen());
            if (app.guestHere && app.guestOf != key)
                return; // misafir başka bir bilgisayarın yanında
            app.guestOf = key;
            app.guestHere = true;
            openGuest();
        });
    };
    e.unlinked = [](const Key& key, Failure) {
        app.hands.drop(key);
        giveMonitorBack(key);
        app.sync->unlinked(key);
        app.screen->unlinked(key);
        refresh();
        onUi([key] {
            if (app.guestOf != key)
                return;
            app.guestHere = false;
            app.guest.stop();
            for (const Linked& l : app.station->links()) { // başka bir bilgisayar da bağlıysa ona açılır
                app.guestOf = l.key;
                app.guestHere = true;
                openGuest();
                break;
            }
        });
    };
    e.note = [](const Key& key, const std::string& title, const Bytes& body) {
        if (title == "gardi")
            onUi([key, line = std::string(body.begin(), body.end())] {
                if (app.guestHere && app.guestOf == key)
                    app.guest.send(line);
            });
    };
    e.clip = [](const Key& key, Bytes all) { app.clip->take(key, std::move(all)); };
    e.input = [](const Key& key, const std::string& line) {
        if (const auto a = readAct(line); a && (a->what == Act::Enter || a->what == Act::Window)) {
            app.clip->expect(key); // faresiyle geldi: kopyaladığı da gelebilir
        } else if (a && a->what == Act::Clip) {
            app.clip->offer(key, [key](const Bytes& all, const std::atomic<bool>& cancel) {
                Station* s = app.station.get(); // clip, station'dan önce durdurulur
                return s && s->clip(key, all, cancel);
            });
            return;
        }
        if (const auto a = readAct(line); a && a->what == Act::Monitor) {
            const std::lock_guard<std::mutex> hold(app.lock);
            app.monitor = std::make_pair(key, *a);
            return;
        } else if (a && a->what == Act::Leave) {
            giveMonitorBack(key);
        }
        app.hands.act(key, line, [&key](const std::string& reply) {
            if (Station* s = app.station.get()) // kapanırken gelmiş olabilir
                s->input(key, reply);
        });
    };
    e.screen = [](const Key& key, const Bytes& b) { app.screen->heard(key, b); };
    e.sync = [](const Key& key, const Bytes& b) { app.sync->heard(key, b); };
    e.progress = [](const Progress& p) {
        if (p.cargo == Cargo::Sync)
            return;
        if (p.cargo == Cargo::Package)
            return tellNews(L"Gardi buraya taşınıyor…");
        const int percent = p.bytes ? int(p.done * 100 / p.bytes) : 0;
        tellNews((p.incoming ? L"Geliyor: " : L"Gidiyor: ") + wide(p.name) + L"  %" + std::to_wstring(percent));
    };
    e.finished = [](const Progress& p, const Outcome& o) {
        if (p.cargo == Cargo::Sync)
            return app.sync->finished(p, o);
        if (p.cargo == Cargo::Package) {
            if (o.how == Outcome::Ok && o.places.size() == 1) {
                tellNews(L"");
                onUi([at = o.places[0]] { takePackage(at); });
            } else {
                tellNews(L"Gardi buraya taşınamadı.");
                onUi([places = o.places] {
                    std::error_code e;
                    for (const fs::path& at : places)
                        fs::remove_all(at, e);
                });
            }
            return;
        }
        if (!p.incoming)
            return sent(p, o);
        onUi([key = p.peer, line = "{\"op\":\"paket\",\"sonuc\":" + std::to_string(int(o.how)) + ",\"eksik\":" + std::to_string(o.missedCount) + ",\"ad\":" + quoted(p.name)
                               + ",\"yer\":" + quoted(o.places.empty() ? "" : utf8(o.places[0])) + "}"] {
                if (app.guestHere && app.guestOf == key)
                    app.guest.send(line);
            });
        switch (o.how) {
        case Outcome::Ok: tellNews(wide(p.name) + (p.items > 1 ? L" ve öbürleri geldi." : L" geldi.")); break;
        case Outcome::Partial: tellNews(wide(p.name) + L" geldi, " + std::to_wstring(o.missedCount) + L" dosya alınamadı."); break;
        case Outcome::Cancelled: tellNews(wide(p.name) + L": vazgeçildi."); break;
        case Outcome::NoSpace: tellNews(L"Diskte " + wide(p.name) + L" için yer yok."); break;
        default: tellNews(wide(p.name) + L" alınamadı."); break;
        }
    };
    app.clip = std::make_unique<Clip>();
    startSync();
    startScreen();
    app.station = std::make_unique<Station>(std::move(o), std::move(e));
    app.wired = app.station.get();
    if (app.station->listening() && app.station->store().peers().empty())
        app.station->openPairing();
}

void update()
{
    std::wstring big, small_, button, tip = kTitle;
    std::string code;
    std::wstring news;
    std::optional<Key> watcher;
    {
        const std::lock_guard<std::mutex> hold(app.lock);
        watcher = app.watcher;
        code = app.code;
        news = app.news;
    }
    bool folder = false;
    if (!app.station) {
        big = L"Merhaba!";
        small_ = L"Bu bilgisayarı ana bilgisayardaki Gardi'ye bağlayacağım. Windows bir kez izin isteyecek: yalnızca kablonun ve aynı ağın ucundaki bilgisayarlar bana ulaşabilsin diye.";
        button = L"Başla";
    } else if (!app.station->listening()) {
        big = L"Dinleyemiyorum";
        small_ = L"Kapım (47610) başka bir programda. Onu kapatıp beni yeniden aç.";
    } else if (!code.empty()) {
        big = wide(code.substr(0, 3) + " " + code.substr(3));
        small_ = L"Ana bilgisayarda bu kodu yaz. Eşleşince oradaki Gardi bu bilgisayarda da çalışabilecek, fareyi, klavyeyi ve panoyu kullanabilecek, ekranı görebilecek. Kod beş dakika geçerli." + (news.empty() ? L"" : L"\n\n" + news);
        button = L"Vazgeç";
    } else {
        folder = true;
        const auto links = app.station->links();
        const bool any = !app.station->store().peers().empty();
        big = links.empty() ? (any ? L"Kabloyu bekliyorum" : L"Eşleşme kapandı") : L"Bağlı";
        std::wstring names;
        for (const Linked& l : links)
            names += (names.empty() ? L"" : L", ") + wide(l.name);
        small_ = links.empty() ? (any ? L"Takınca kendiliğinden bağlanacağım. Bu pencereyi kapatabilirsin." : L"Yeni bir kod için düğmeye bas.") : names + L"\nOraya göndermek istediğin dosyayı buraya bırak.";
        if (!news.empty())
            small_ += L"\n\n" + news;
        button = L"Bilgisayar ekle";
        tip = std::wstring(kTitle) + L": " + (watcher ? nameOf(*watcher) + L" bu ekranı görüyor" : big);
    }
    SetWindowTextW(app.big, big.c_str());
    SetWindowTextW(app.small_, small_.c_str());
    SetWindowTextW(app.main, button.c_str());
    ShowWindow(app.main, button.empty() ? SW_HIDE : SW_SHOW);
    ShowWindow(app.folder, folder ? SW_SHOW : SW_HIDE);
    ShowWindow(app.remove, app.station && !app.trial ? SW_SHOW : SW_HIDE);
    wcsncpy_s(app.tray.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &app.tray);
}

void layout()
{
    const int dpi = int(GetDpiForWindow(app.window));
    const auto px = [dpi](int v) { return MulDiv(v, dpi, 96); };
    if (app.fontBig)
        DeleteObject(app.fontBig);
    if (app.fontSmall)
        DeleteObject(app.fontSmall);
    const auto font = [&](int size, int weight) {
        return CreateFontW(-px(size), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    };
    app.fontBig = font(36, FW_SEMIBOLD);
    app.fontSmall = font(15, FW_NORMAL);
    RECT r;
    GetClientRect(app.window, &r);
    const int m = px(24), w = r.right - 2 * m, h = px(34), y = r.bottom - m - h;
    SetWindowPos(app.big, nullptr, m, px(22), w, px(52), SWP_NOZORDER);
    SetWindowPos(app.small_, nullptr, m, px(84), w, y - px(96), SWP_NOZORDER);
    SetWindowPos(app.main, nullptr, m, y, px(140), h, SWP_NOZORDER);
    SetWindowPos(app.folder, nullptr, m + px(150), y, px(130), h, SWP_NOZORDER);
    SetWindowPos(app.remove, nullptr, r.right - m - px(90), y, px(90), h, SWP_NOZORDER);
    SendMessageW(app.big, WM_SETFONT, WPARAM(app.fontBig), TRUE);
    for (HWND c : {app.small_, app.main, app.folder, app.remove})
        SendMessageW(c, WM_SETFONT, WPARAM(app.fontSmall), TRUE);
}

void show()
{
    ShowWindow(app.window, SW_SHOWNORMAL);
    SetForegroundWindow(app.window);
}

void removeAll()
{
    if (MessageBoxW(app.window, L"Karşılayıcı kaldırılsın mı? Eşleştiğin bilgisayarları unuturum; gelen dosyaların yerinde kalır.", kTitle, MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    app.guest.stop();
    closeStation();
    startWithWindows(false);
    offerInExplorer(false);
    const bool gone = elevated(self(), L"--izin-sil", app.window);
    RegDeleteTreeW(HKEY_CURRENT_USER, kOwnKey);
    std::error_code e;
    fs::remove(app.data / "baglanti.gizli", e);
    fs::remove(app.data / "esitlenen", e); // eşitlenen klasörlerin kendisi kalır
    fs::remove_all(guests(), e);
    fs::remove_all(app.data / "paket", e);
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\myGuard\\Gardi Misafir"); // misafirin kendi ayarları
    fs::remove(app.data, e); // başka bir şey varsa kalır
    MessageBoxW(app.window, (std::wstring(gone ? L"" : L"Güvenlik duvarı iznini silemedim; Windows Güvenliği'nde adı \"Gardi Karşılayıcı\".\n\n") + L"Kaldırdım. Kalan tek dosyayı silebilirsin:\n" + self().wstring()).c_str(),
                kTitle, MB_OK);
    DestroyWindow(app.window);
}

LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    static const UINT taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    switch (m) {
    case WM_CREATE: {
        app.window = w;
        const HINSTANCE inst = GetModuleHandleW(nullptr);
        const auto child = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
            return CreateWindowExW(0, cls, text, WS_CHILD | style, 0, 0, 0, 0, w, HMENU(INT_PTR(id)), inst, nullptr);
        };
        app.big = child(L"STATIC", L"", WS_VISIBLE | SS_NOPREFIX, 0);
        app.small_ = child(L"STATIC", L"", WS_VISIBLE | SS_NOPREFIX, 0);
        app.main = child(L"BUTTON", L"", WS_TABSTOP, Main);
        app.folder = child(L"BUTTON", L"Klasörler", WS_TABSTOP, Folder);
        app.remove = child(L"BUTTON", L"Kaldır", WS_TABSTOP, Remove);
        app.tray.hWnd = w;
        app.tray.uID = 1;
        app.tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        app.tray.uCallbackMessage = kTray;
        app.tray.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        wcsncpy_s(app.tray.szTip, kTitle, _TRUNCATE);
        Shell_NotifyIconW(NIM_ADD, &app.tray);
        layout();
        DragAcceptFiles(w, TRUE);
        return 0;
    }
    case WM_DROPFILES: {
        const HDROP drop = HDROP(wp);
        std::vector<fs::path> items;
        for (UINT i = 0, n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0); i < n; ++i) {
            std::wstring s(DragQueryFileW(drop, i, nullptr, 0) + 1, 0);
            s.resize(DragQueryFileW(drop, i, s.data(), UINT(s.size())));
            items.push_back(s);
        }
        DragFinish(drop);
        sendItems(std::move(items), std::nullopt, false);
        return 0;
    }
    case WM_COPYDATA: {
        const auto* d = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (!d || d->dwData != kSend || !d->lpData || d->cbData % sizeof(wchar_t))
            return FALSE;
        const std::wstring all(static_cast<const wchar_t*>(d->lpData), d->cbData / sizeof(wchar_t));
        std::vector<fs::path> items;
        for (size_t at = 0, end; (end = all.find(L'\0', at)) != std::wstring::npos; at = end + 1)
            if (end > at)
                items.push_back(all.substr(at, end - at));
        return sendItems(std::move(items), std::nullopt, false);
    }
    case WM_DISPLAYCHANGE:
        if (app.station)
            for (const Linked& l : app.station->links())
                app.station->input(l.key, Hands::screen());
        break;
    case WM_DPICHANGED: {
        const RECT* r = reinterpret_cast<const RECT*>(lp);
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        SetBkColor(HDC(wp), GetSysColor(COLOR_WINDOW));
        return LRESULT(GetSysColorBrush(COLOR_WINDOW));
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case Main:
            if (!app.station) {
                EnableWindow(app.main, FALSE);
                if (install(w)) {
                    // Kural yerindeki kopya içindir: gerisini o sürdürür
                    std::error_code e;
                    if (fs::equivalent(self(), place(), e)) {
                        startStation();
                    } else {
                        ReleaseMutex(HANDLE(GetPropW(w, L"tek")));
                        CloseHandle(HANDLE(RemovePropW(w, L"tek")));
                        ShellExecuteW(nullptr, L"open", place().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                        DestroyWindow(w);
                        return 0;
                    }
                } else {
                    MessageBoxW(w, L"İzin olmadan öbür bilgisayar bana ulaşamaz. Hazır olunca yeniden \"Başla\" de.", kTitle, MB_OK | MB_ICONINFORMATION);
                }
                EnableWindow(app.main, TRUE);
            } else {
                bool open;
                {
                    const std::lock_guard<std::mutex> hold(app.lock);
                    open = !app.code.empty();
                    app.news.clear();
                }
                open ? app.station->closePairing() : app.station->openPairing();
            }
            update();
            break;
        case Folder: {
            if (const HMENU menu = CreatePopupMenu(); app.sync && !app.sync->shared().empty()) { // düğmenin altında: gelenler ve eşitlenenler
                AppendMenuW(menu, MF_STRING, Incoming_, L"Gelen dosyalar");
                addSynced(menu);
                RECT r;
                GetWindowRect(app.folder, &r);
                TrackPopupMenu(menu, 0, r.left, r.bottom, 0, w, nullptr);
                DestroyMenu(menu);
                break;
            }
            [[fallthrough]];
        }
        case Incoming_: {
            std::error_code e;
            fs::create_directories(app.incoming, e);
            ShellExecuteW(w, L"open", app.incoming.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case Remove: removeAll(); break;
        case Open: show(); break;
        case Quit: DestroyWindow(w); break;
        default:
            if (const auto all = app.sync ? app.sync->shared() : std::vector<SyncHost::Shared>(); LOWORD(wp) >= Synced && size_t(LOWORD(wp) - Synced) / 2 < all.size()) {
                const SyncHost::Shared& s = all[size_t(LOWORD(wp) - Synced) / 2];
                if ((LOWORD(wp) - Synced) % 2)
                    chooseFolder(s);
                else
                    ShellExecuteW(w, L"open", s.folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            break;
        }
        return 0;
    case kUpdate: update(); return 0;
    case kShow: show(); return 0;
    case kTask: {
        std::deque<std::function<void()>> all;
        {
            const std::lock_guard<std::mutex> hold(app.lock);
            all.swap(app.tasks);
        }
        for (const auto& f : all)
            f();
        return 0;
    }
    case kTray:
        if (LOWORD(lp) == WM_LBUTTONUP) {
            show();
        } else if (LOWORD(lp) == WM_RBUTTONUP) {
            const HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, Open, L"Aç");
            addSynced(menu);
            AppendMenuW(menu, MF_STRING, Quit, L"Kapat");
            POINT p;
            GetCursorPos(&p);
            SetForegroundWindow(w);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, p.x, p.y, 0, w, nullptr);
            DestroyMenu(menu);
        }
        return 0;
    case WM_CLOSE: // beklemeyi sürdürür; kapatmak bildirim alanındaki simgeden
        if (app.station)
            ShowWindow(w, SW_HIDE);
        else
            DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &app.tray);
        PostQuitMessage(0);
        return 0;
    }
    if (m == taskbar) // Explorer yeniden başladı
        Shell_NotifyIconW(NIM_ADD, &app.tray);
    return DefWindowProcW(w, m, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    int n = 0;
    wchar_t** v = CommandLineToArgvW(GetCommandLineW(), &n);
    const std::wstring first = n > 1 ? v[1] : L"", second = n > 2 ? v[2] : L"";
    std::vector<std::wstring> rest;
    for (int i = 2; i < n; ++i)
        rest.push_back(v[i]);
    LocalFree(v);
    if (first == L"--izin")
        return firewall(true);
    if (first == L"--izin-sil")
        return firewall(false);
    if (first == L"--gonder")
        return handToRunning(rest);
    app.silent = first == L"--sessiz";
    app.trial = first == L"--deneme" && !second.empty();

    if (first == L"--guncelle") {
        if (!installed())
            return 1;
        const bool done = closeOther() && install(nullptr);
        // Olmadıysa eskisi geri açılır: burada kimse dinlemez kalmasın
        ShellExecuteW(nullptr, L"open", place().c_str(), done ? L"--sessiz" : L"--sessiz --yenileme", nullptr, SW_SHOWNORMAL);
        return done ? 0 : 1;
    }

    HANDLE single = nullptr;
    if (!app.trial) {
        // Elle açılan daha yeni bir sürüm, çalışan eskinin yerine geçer
        std::error_code same;
        if (installed() && !fs::equivalent(self(), place(), same) && versionOf(self()) > versionOf(place()) && closeOther() && install(nullptr)) {
            ShellExecuteW(nullptr, L"open", place().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        single = CreateMutexW(nullptr, TRUE, L"Local\\GardiKarsilayici");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            if (const HWND other = FindWindowW(kClass, nullptr)) {
                DWORD pid = 0;
                GetWindowThreadProcessId(other, &pid);
                AllowSetForegroundWindow(pid);
                PostMessageW(other, kShow, 0, 0);
            }
            return 0;
        }
    }
    (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    app.data = app.trial ? fs::path(second) : known(FOLDERID_LocalAppData) / "myGuard" / "GardiKarsilayici";
    app.incoming = app.trial ? app.data / "gelen" : known(FOLDERID_Downloads) / "Gardi";
    std::error_code e;
    fs::create_directories(app.data, e);

    WNDCLASSEXW c{sizeof c};
    c.lpfnWndProc = proc;
    c.hInstance = inst;
    c.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    c.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    c.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    c.lpszClassName = kClass;
    RegisterClassExW(&c);
    const UINT dpi = GetDpiForSystem();
    const HWND w = CreateWindowExW(0, kClass, kTitle, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT,
                                   MulDiv(480, dpi, 96), MulDiv(320, dpi, 96), nullptr, nullptr, inst, nullptr);
    if (!w)
        return 1;
    SetPropW(w, L"tek", single);
    // Kural yalnızca yerindeki kopya için geçerli; başka bir yerden açılan önce onu günceller ("Başla")
    if (app.trial || (installed() && fs::equivalent(self(), place(), e)))
        startStation();
    if (app.station && !app.trial)
        offerInExplorer(true); // eskisinin üstüne gelmiş olabilir
    if (app.station && second != L"--yenileme")
        renew(); // geçen sefer yarıda kaldıysa
    update();
    if (!app.silent)
        show();
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(w, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    app.guest.stop();
    closeStation();
    CoUninitialize();
    return 0;
}
