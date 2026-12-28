#include "Store.h"

#include "Files.h"

#include <algorithm>
#include <fstream>
#include <iterator>

#ifdef _WIN32
#include <windows.h>
#include <dpapi.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace gardi {
namespace {

constexpr char kMagic[] = "GRDK";
constexpr uint8_t kVersion = 1;

#ifdef _WIN32
std::optional<Bytes> protect(const Bytes& in, bool on)
{
    DATA_BLOB from{DWORD(in.size()), const_cast<BYTE*>(in.data())}, to{};
    const BOOL ok = on ? CryptProtectData(&from, L"Gardi", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &to)
                       : CryptUnprotectData(&from, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &to);
    if (!ok)
        return std::nullopt;
    Bytes out(to.pbData, to.pbData + to.cbData);
    SecureZeroMemory(to.pbData, to.cbData);
    LocalFree(to.pbData);
    return out;
}
#else
std::optional<Bytes> protect(const Bytes& in, bool) { return in; } // dosya yalnızca kullanıcısına açık
#endif

// Önce yanına yazılır, diske işlenince tek hamlede yerine geçer
bool writeWhole(const fs::path& path, const Bytes& data)
{
    fs::path temp = path;
    temp += ".yeni";
#ifdef _WIN32
    const HANDLE h = CreateFileW(longPath(temp).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    DWORD n = 0;
    const bool ok = WriteFile(h, data.data(), DWORD(data.size()), &n, nullptr) && n == data.size() && FlushFileBuffers(h);
    CloseHandle(h);
    return ok && MoveFileExW(longPath(temp).c_str(), longPath(path).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    const int f = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (f < 0)
        return false;
    const bool ok = ::write(f, data.data(), data.size()) == ssize_t(data.size()) && ::fsync(f) == 0;
    ::close(f);
    return ok && ::rename(temp.c_str(), path.c_str()) == 0;
#endif
}

} // namespace

Store::Store(const fs::path& file)
    : m_file(file)
{
    std::error_code e;
    fs::create_directories(longPath(file.parent_path()), e);
    if (load()) {
        m_ok = true;
    } else {
        if (fs::exists(longPath(file), e)) { // okuyamadığımız bir dosya: silinmez
            m_broken = true;
            fs::path aside = file;
            aside += ".bozuk";
            for (int n = 2; fs::exists(longPath(aside), e); ++n) {
                aside = file;
                aside += ".bozuk" + std::to_string(n);
            }
            fs::rename(longPath(file), longPath(aside), e);
            if (e) { // kenara da konamadı: üstüne yazmaktansa bu seferlik bellekte kal
                m_secret = randomArray<32>();
                m_public = publicKey(m_secret);
                return;
            }
        }
        m_peers.clear();
        m_secret = randomArray<32>();
        m_ok = save({});
    }
    m_public = publicKey(m_secret);
}

bool Store::load()
{
    std::ifstream in(longPath(m_file), std::ios::binary);
    if (!in)
        return false;
    const Bytes sealed((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto plain = protect(sealed, false);
    if (!plain)
        return false;
    Reader r(*plain);
    const auto magic = r.fixed<4>();
    if (!r.ok || std::memcmp(magic.data(), kMagic, 4) != 0 || r.u8() != kVersion)
        return false;
    m_secret = r.fixed<32>();
    for (uint16_t n = r.u16(); n > 0 && r.ok; --n) {
        Peer p;
        p.key = r.fixed<32>();
        p.finder = r.fixed<32>();
        p.name = r.text();
        p.address = r.text();
        p.allowed = r.u32();
        m_peers.push_back(p);
    }
    wipe(plain->data(), plain->size());
    return r.ok;
}

bool Store::save(const std::vector<Peer>& peers) const
{
    Writer w;
    w.raw(reinterpret_cast<const uint8_t*>(kMagic), 4).u8(kVersion).raw(m_secret).u16(uint16_t(peers.size()));
    for (const Peer& p : peers)
        w.raw(p.key).raw(p.finder).text(p.name).text(p.address).u32(p.allowed);
    const auto sealed = protect(w.out, true);
    wipe(w.out.data(), w.out.size());
    return sealed && writeWhole(m_file, *sealed);
}

std::vector<Peer> Store::peers() const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    return m_peers;
}

std::optional<Peer> Store::find(const Key& key) const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    for (const Peer& p : m_peers)
        if (p.key == key)
            return p;
    return std::nullopt;
}

bool Store::put(const Peer& peer)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    std::vector<Peer> next = m_peers;
    const auto it = std::find_if(next.begin(), next.end(), [&](const Peer& p) { return p.key == peer.key; });
    if (it != next.end())
        *it = peer;
    else
        next.push_back(peer);
    if (!m_ok || !save(next))
        return false;
    m_peers = std::move(next);
    return true;
}

bool Store::remove(const Key& key)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    std::vector<Peer> next = m_peers;
    next.erase(std::remove_if(next.begin(), next.end(), [&](const Peer& p) { return p.key == key; }), next.end());
    if (next.size() == m_peers.size())
        return true;
    if (!m_ok || !save(next))
        return false;
    m_peers = std::move(next);
    return true;
}

} // namespace gardi
