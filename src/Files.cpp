#include "Files.h"

#include "monocypher.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace gardi {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kMaxEntries = 500000;
constexpr size_t kMaxPath = 4096;
constexpr int kMaxDepth = 64;
constexpr size_t kAhead = 16;      // küçük dosyalarda gidiş gelişi beklememek için önden istenen
constexpr int kMaxJobs = 4;        // bir bağlantıdan aynı anda
constexpr auto kTellEvery = std::chrono::milliseconds(100);
const char kFolder[] = ".gardi-"; // ara klasörün adı: .gardi-<taşıma>
const char kList[] = "liste";
const char kInside[] = "icerik"; // gelenler listeyle ve yarımlarla aynı ada düşmesin

enum class End : uint8_t { Ok = 0, Unreadable = 1, Changed = 2 };

struct Hash {
    crypto_blake2b_ctx ctx;
    Hash() { crypto_blake2b_init(&ctx, 32); }
    void add(const uint8_t* p, size_t n) { crypto_blake2b_update(&ctx, p, n); }
    Key done()
    {
        Key k;
        crypto_blake2b_final(&ctx, k.data());
        return k;
    }
};

struct File { // stdio, geniş yol adlarıyla
    std::FILE* f = nullptr;
    File() = default;
    File(const fs::path& p, bool write, bool keep = false)
    {
#ifdef _WIN32
        // Okurken başkasını engellemez: açık bir belge de gönderilebilsin
        const HANDLE h = CreateFileW(longPath(p).c_str(), write ? GENERIC_WRITE : GENERIC_READ, write ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                     write ? (keep ? OPEN_EXISTING : CREATE_ALWAYS) : OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h == INVALID_HANDLE_VALUE)
            return;
        const int fd = _open_osfhandle(intptr_t(h), write ? 0 : _O_RDONLY);
        f = fd < 0 ? nullptr : _fdopen(fd, write ? "wb" : "rb");
        if (fd < 0)
            CloseHandle(h);
        else if (!f)
            _close(fd);
        if (f && keep)
            _fseeki64(f, 0, SEEK_END);
#else
        f = std::fopen(p.c_str(), write ? (keep ? "ab" : "wb") : "rb");
#endif
    }
    File(File&& o) noexcept : f(std::exchange(o.f, nullptr)) {}
    File& operator=(File&& o) noexcept
    {
        std::swap(f, o.f);
        return *this;
    }
    ~File() { close(); }
    bool close()
    {
        const bool ok = !f || std::fclose(f) == 0;
        f = nullptr;
        return ok;
    }
    explicit operator bool() const { return f != nullptr; }
};

int64_t millis(fs::file_time_type t)
{
    // C++17'de file_time_type'ın başlangıcı belli değildir: şimdiki ana uzaklığıyla çevrilir
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch() + (t - fs::file_time_type::clock::now())).count();
}
fs::file_time_type fileTime(int64_t ms)
{
    using namespace std::chrono;
    return fs::file_time_type::clock::now() + duration_cast<fs::file_time_type::duration>(milliseconds(ms) - system_clock::now().time_since_epoch());
}
// millis() her çağrıda birkaç mikrosaniye oynar
bool sameTime(int64_t a, int64_t b) { return a - b <= 2 && b - a <= 2; }

// Hedefte aynı adda bir şey varsa olmaz; üstüne yazmaz
bool moveTo(const fs::path& from, const fs::path& to)
{
#ifdef _WIN32
    return MoveFileExW(longPath(from).c_str(), longPath(to).c_str(), 0) != 0;
#else
#ifdef RENAME_NOREPLACE
    if (::renameat2(AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0)
        return true;
    if (errno != EINVAL && errno != ENOSYS)
        return false;
#endif
    std::error_code e;
    if (fs::symlink_status(to, e).type() != fs::file_type::not_found)
        return false;
    fs::rename(from, to, e);
    return !e;
#endif
}

void hide(const fs::path& p)
{
#ifdef _WIN32
    SetFileAttributesW(longPath(p).c_str(), FILE_ATTRIBUTE_HIDDEN);
#else
    (void)p;
#endif
}

// "rapor.pdf" -> "rapor (2).pdf"; klasörde noktaya bakılmaz
std::string numbered(const std::string& name, int n, bool dir)
{
    if (n < 2)
        return name;
    size_t dot = dir ? std::string::npos : name.rfind('.');
    if (dot == std::string::npos || dot == 0)
        dot = name.size();
    if (dot > 4 && dot < name.size() && name.compare(dot - 4, 4, ".tar") == 0)
        dot -= 4;
    return name.substr(0, dot) + " (" + std::to_string(n) + ")" + name.substr(dot);
}

void describe(Progress& p, const std::vector<Entry>& entries)
{
    p.items = 0;
    p.files = 0;
    p.bytes = 0;
    for (const Entry& e : entries) {
        if (e.path.find('/') == std::string::npos && ++p.items == 1)
            p.name = e.path;
        if (!e.dir) {
            ++p.files;
            p.bytes += e.size;
        }
    }
}

void write(Writer& w, const Entry& e) { w.u8(e.dir).u64(e.size).i64(e.changed).text(e.path); }
Entry readEntry(Reader& r)
{
    Entry e;
    e.dir = r.u8() != 0;
    e.size = r.u64();
    e.changed = r.i64();
    e.path = r.text();
    return e;
}

bool validUtf8(const std::string& s)
{
    for (size_t i = 0; i < s.size();) {
        const uint8_t c = uint8_t(s[i]);
        const int more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : -1;
        if (more < 0 || i + size_t(more) >= s.size() + (more == 0))
            return false;
        for (int k = 1; k <= more; ++k)
            if ((uint8_t(s[i + size_t(k)]) & 0xc0) != 0x80)
                return false;
        if (more > 1) { // fazla uzun yazılmış, vekil ya da sınır dışı
            const uint8_t d = uint8_t(s[i + 1]);
            if ((c == 0xe0 && d < 0xa0) || (c == 0xed && d >= 0xa0) || (c == 0xf0 && d < 0x90) || (c == 0xf4 && d >= 0x90))
                return false;
        }
        i += size_t(more) + 1;
    }
    return true;
}

} // namespace

fs::path pathOf(const std::string& s) { return fs::u8path(s); }
std::string utf8(const fs::path& p)
{
#ifdef _WIN32
    // u8string() bozuk UTF-16 adda istisna atar; böyle bir ad gönderilemez, boş döner
    const std::wstring w = p.generic_wstring();
    const int n = w.empty() ? 0 : WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    if (n > 0)
        WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
#else
    return p.string();
#endif
}

fs::path longPath(const fs::path& p)
{
#ifdef _WIN32
    std::error_code e;
    std::wstring s = (p.is_absolute() ? p : fs::absolute(p, e)).lexically_normal().make_preferred().wstring();
    if (s.rfind(L"\\\\?\\", 0) == 0)
        return s;
    if (s.rfind(L"\\\\", 0) == 0)
        return L"\\\\?\\UNC" + s.substr(1);
    return L"\\\\?\\" + s;
#else
    return p;
#endif
}

bool safePath(const std::string& path)
{
    if (path.empty() || path.size() > kMaxPath || !validUtf8(path))
        return false;
    int depth = 0;
    for (size_t at = 0; at <= path.size();) {
        const size_t slash = std::min(path.find('/', at), path.size());
        const std::string part = path.substr(at, slash - at);
        at = slash + 1;
        if (part.empty() || part.size() > 255 || ++depth > kMaxDepth || part.back() == '.' || part.back() == ' ') // "." ve ".." da
            return false;
        for (const char c : part)
            if (uint8_t(c) < 0x20 || std::strchr("<>:\"|?*\\", c))
                return false;
        // Windows bu adları uzantısı ne olursa olsun aygıt sayar
        std::string stem = part.substr(0, part.find('.'));
        while (!stem.empty() && stem.back() == ' ')
            stem.pop_back();
        for (char& c : stem)
            c = c >= 'a' && c <= 'z' ? char(c - 32) : c;
        const bool port = stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) && stem[3] >= '0' && stem[3] <= '9';
        if (port || stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$")
            return false;
    }
    return true;
}

// ---------------------------------------------------------------- Outgoing

Outgoing::Outgoing(const Key& to, const std::vector<fs::path>& items, Cargo cargo)
{
    m_progress.peer = to;
    m_progress.id = randomArray<16>();
    m_progress.cargo = cargo;
    std::vector<std::string> used;
    for (fs::path item : items) {
        if (!item.has_filename()) // "C:/klasor/"
            item = item.parent_path();
        const std::string own = utf8(item.filename());
        if (own.empty()) // sürücünün kendisi
            continue;
        std::string name = own;
        std::error_code e;
        const bool dir = fs::is_directory(longPath(item), e);
        for (int n = 2; std::find(used.begin(), used.end(), name) != used.end(); ++n)
            name = numbered(own, n, dir);
        used.push_back(name);
        scan(item, name, 0);
    }
    describe(m_progress, m_entries);
}

void Outgoing::scan(const fs::path& at, const std::string& name, int depth)
{
    std::error_code e;
    const fs::path real = longPath(at);
    const fs::file_status s = fs::symlink_status(real, e);
    const bool file = s.type() == fs::file_type::regular, dir = s.type() == fs::file_type::directory;
    if (e || (!file && !dir) || !safePath(name) || depth >= kMaxDepth || m_entries.size() >= kMaxEntries) {
        m_unreadable.push_back(name);
        return;
    }
    Entry entry;
    entry.path = name;
    entry.dir = dir;
    if (file)
        entry.size = fs::file_size(real, e);
    if (!e)
        entry.changed = millis(fs::last_write_time(real, e));
    if (e) {
        m_unreadable.push_back(name);
        return;
    }
    m_entries.push_back(entry);
    m_sources.push_back(at);
    if (!dir)
        return;
    fs::directory_iterator it(real, e);
    std::vector<fs::path> inside;
    for (; !e && it != fs::directory_iterator(); it.increment(e))
        inside.push_back(it->path().filename());
    if (e)
        m_unreadable.push_back(name);
    std::sort(inside.begin(), inside.end());
    for (const fs::path& p : inside) {
        const std::string child = utf8(p);
        scan(at / p, name + '/' + child, depth + 1);
    }
}

bool Outgoing::sendOffer(Channel& channel)
{
    // Liste tek mesaja sığmayabilir: son parçada bittiği söylenir
    size_t i = 0;
    do {
        Writer body;
        uint16_t count = 0;
        const size_t first = i;
        for (; i < m_entries.size() && count < 0xffff && body.out.size() < 50 * 1024; ++i, ++count)
            write(body, m_entries[i]);
        const Bytes message = Writer().raw(m_progress.id).u8(uint8_t(m_progress.cargo)).u32(uint32_t(first)).u8(i == m_entries.size()).u16(count).raw(body.out).out;
        if (!channel.sendBulk(Msg::Offer, message))
            return false;
    } while (i < m_entries.size());
    return true;
}

void Outgoing::prepare()
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_wanted.clear();
    m_gone = false;
}

std::optional<Outcome> Outgoing::run(Channel& channel, const std::function<void(const Progress&)>& tell)
{
    if (!sendOffer(channel))
        return std::nullopt;
    for (bool first = true;; first = false) {
        Wanted next{};
        {
            std::unique_lock<std::mutex> hold(m_lock);
            m_wake.wait(hold, [&] { return m_cancel || m_gone || m_outcome || !m_wanted.empty(); });
            if (m_outcome)
                return m_outcome;
            if (m_cancel) {
                hold.unlock();
                channel.send(Msg::Cancel, Writer().raw(m_progress.id).u8(uint8_t(Outcome::Cancelled)).out);
                Outcome o;
                o.how = Outcome::Cancelled;
                return o;
            }
            if (m_gone)
                return std::nullopt;
            next = m_wanted.front();
            m_wanted.pop_front();
        }
        if (first)
            m_progress.done = std::min(next.done, m_progress.bytes);
        if (!serve(channel, next.index, next.from, tell))
            return std::nullopt;
    }
}

bool Outgoing::serve(Channel& channel, uint32_t index, uint64_t from, const std::function<void(const Progress&)>& tell)
{
    const auto end = [&](End how, const Key& hash = {}) {
        return channel.sendBulk(Msg::FileEnd, Writer().raw(m_progress.id).u32(index).u8(uint8_t(how)).raw(hash).out);
    };
    if (index >= m_entries.size() || m_entries[index].dir)
        return end(End::Unreadable);
    const Entry& e = m_entries[index];
    const fs::path source = longPath(m_sources[index]);
    const auto same = [&] {
        std::error_code err;
        return fs::file_size(source, err) == e.size && !err && sameTime(millis(fs::last_write_time(source, err)), e.changed) && !err;
    };
    if (!same())
        return end(End::Changed);
    const File file(m_sources[index], false);
    if (!file)
        return end(End::Unreadable);
    Hash hash;
    Bytes chunk(kChunk);
    uint64_t at = 0;
    auto told = Clock::now();
    while (at < e.size) {
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            if (m_cancel || m_outcome || m_gone)
                return true; // run() nedenine bakar
        }
        // Karşıda olan kısım yalnızca özete girer, gönderilmez
        size_t n = size_t(std::min<uint64_t>(chunk.size(), e.size - at));
        if (at < from)
            n = size_t(std::min<uint64_t>(n, from - at));
        if (std::fread(chunk.data(), 1, n, file.f) != n)
            return end(End::Changed);
        hash.add(chunk.data(), n);
        if (at >= from && !channel.sendBulk(Msg::Data, Writer().raw(m_progress.id).u32(index).raw(chunk.data(), n).out))
            return false;
        at += n;
        m_progress.done += n;
        if (Clock::now() - told > kTellEvery) {
            told = Clock::now();
            tell(m_progress);
        }
    }
    if (!same())
        return end(End::Changed);
    tell(m_progress);
    return end(End::Ok, hash.done());
}

void Outgoing::onMessage(Msg type, Reader& r)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    if (type == Msg::Want) {
        const uint32_t index = r.u32();
        const uint64_t from = r.u64();
        const uint64_t done = r.u64();
        if (r.ok && m_wanted.size() < 4 * kAhead)
            m_wanted.push_back({index, from, done});
    } else if (type == Msg::Done || type == Msg::Cancel) {
        Outcome o;
        o.how = Outcome::How(std::min<int>(r.u8(), Outcome::Failed));
        if (type == Msg::Done) {
            o.saved = r.u32();
            o.missedCount = r.u32();
            for (uint16_t n = r.u16(); n > 0 && r.ok; --n)
                o.missed.push_back(r.text());
        }
        if (r.ok)
            m_outcome = o;
    }
    m_wake.notify_all();
}

void Outgoing::cancel()
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_cancel = true;
    m_wake.notify_all();
}

void Outgoing::disconnected()
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_gone = true;
    m_wake.notify_all();
}

// ---------------------------------------------------------------- Incoming

struct Incoming::Job {
    TransferId id{};
    std::vector<Entry> entries;
    fs::path folder, staging;
    Progress progress;
    bool listed = false, resumed = false;
    std::set<std::string> dirs; // listede geçen klasörler

    uint32_t next = 0;              // sıradaki istenecek
    std::deque<uint32_t> asked;     // istendi, gelecek; gelişi bu sırada
    File file;                       // asked.front() için
    Hash hash;
    uint64_t at = 0;                 // o dosyada
    std::vector<uint8_t> retried;
    std::map<uint32_t, bool> settled; // yalnızca başarısızlar false olarak durur
    uint32_t saved = 0;
    Clock::time_point told{};

    fs::path place(uint32_t i) const { return longPath(staging / pathOf(entries[i].path)); }
    fs::path part(uint32_t i) const { return longPath(staging.parent_path() / ("parca-" + std::to_string(i))); }
};

Incoming::Incoming(Channel& channel, std::function<fs::path(Cargo)> folder, Events events)
    : m_channel(channel)
    , m_folder(std::move(folder))
    , m_events(std::move(events))
{
}
Incoming::~Incoming() = default;

bool Incoming::onMessage(Msg type, Reader& r)
{
    poll();
    if (type == Msg::Offer)
        return onOffer(r);
    const TransferId id = r.fixed<16>();
    if (!r.ok)
        return false;
    const auto it = m_jobs.find(id);
    if (it == m_jobs.end() || !it->second->listed)
        return true; // vazgeçilmiş bir taşımanın yoldaki parçaları
    Job& job = *it->second;
    if (type == Msg::Data)
        onData(job, r);
    else if (type == Msg::FileEnd)
        onEnd(job, r);
    else if (type == Msg::Cancel) {
        Outcome o;
        o.how = Outcome::Cancelled;
        end(job, o, false);
    }
    return r.ok;
}

bool Incoming::onOffer(Reader& r)
{
    const TransferId id = r.fixed<16>();
    const Cargo cargo = Cargo(r.u8());
    const uint32_t first = r.u32();
    const bool last = r.u8() != 0;
    const uint16_t count = r.u16();
    if (!r.ok)
        return false;
    auto it = m_jobs.find(id);
    if (first == 0) {
        if (it != m_jobs.end())
            m_jobs.erase(it);
        auto job = std::make_unique<Job>();
        job->id = id;
        job->folder = int(m_jobs.size()) < kMaxJobs ? m_folder(cargo) : fs::path();
        job->progress.id = id;
        job->progress.peer = m_channel.peer();
        job->progress.incoming = true;
        job->progress.cargo = cargo;
        it = m_jobs.emplace(id, std::move(job)).first;
    } else if (it == m_jobs.end() || it->second->listed || it->second->entries.size() != first) {
        return it == m_jobs.end(); // az önce reddedilmiş olabilir
    }
    Job& job = *it->second;
    if (job.folder.empty()) {
        Outcome o;
        o.how = Outcome::Refused;
        end(job, o, true);
        return true;
    }
    for (uint16_t i = 0; i < count; ++i) {
        Entry e = readEntry(r);
        // Bizim gönderenimiz böyle bir yol göndermez: listenin tamamı geri çevrilir
        if (!r.ok || !safePath(e.path) || job.entries.size() >= kMaxEntries || !declared(job, e))
            return false;
        job.entries.push_back(std::move(e));
    }
    if (last) {
        job.listed = true;
        begin(job);
    }
    return true;
}

// İçinde durduğu klasör daha önce söylenmiş olmalı; yoksa sonunda yerine konmadan kalırdı
bool Incoming::declared(Job& job, const Entry& e)
{
    const size_t slash = e.path.rfind('/');
    if (slash != std::string::npos && !job.dirs.count(e.path.substr(0, slash)))
        return false;
    if (e.dir)
        job.dirs.insert(e.path);
    return true;
}

void Incoming::begin(Job& job)
{
    job.dirs.clear();
    describe(job.progress, job.entries);
    job.retried.assign(job.entries.size(), 0);
    job.staging = job.folder / (kFolder + hex(job.id));
    const auto fail = [&](Outcome::How how) {
        Outcome o;
        o.how = how;
        end(job, o, true);
    };

    // Aynı taşımanın yarısı duruyorsa ve listesi aynıysa sürdürülür
    Writer w;
    for (const Entry& e : job.entries)
        write(w, e);
    const Bytes& list = w.out;
    const fs::path listPath = longPath(job.staging / kList);
    std::error_code e;
    bool resumes = false;
    if (fs::file_size(listPath, e) == list.size() && !e) {
        Bytes old(list.size());
        const File f(listPath, false);
        resumes = f && std::fread(old.data(), 1, old.size(), f.f) == old.size() && old == list;
    }
    if (!resumes) {
        fs::remove_all(longPath(job.staging), e);
        fs::create_directories(longPath(job.staging / kInside), e);
        File f(listPath, true);
        if (!f || std::fwrite(list.data(), 1, list.size(), f.f) != list.size() || !f.close())
            return fail(Outcome::Failed);
        hide(job.staging);
    }
    job.resumed = resumes;
    job.staging /= kInside;

    for (uint32_t i = 0; i < job.entries.size(); ++i) {
        if (job.entries[i].dir)
            fs::create_directories(job.place(i), e);
    }
    uint64_t have = 0;
    for (uint32_t i = 0; resumes && i < job.entries.size(); ++i)
        if (const uint64_t n = job.entries[i].dir ? 0 : fs::file_size(job.place(i), e); !e && !job.entries[i].dir)
            have += n;
    const fs::space_info space = fs::space(longPath(job.folder), e);
    if (!e && job.progress.bytes > have && space.available < job.progress.bytes - have + (64u << 20)) {
        fs::remove_all(longPath(job.staging.parent_path()), e);
        return fail(Outcome::NoSpace);
    }
    m_events.progress(job.progress);
    ask(job);
}

// Eksik dosyaları sırayla, birkaç tane önden ister. Yerinde duran dosyanın özeti tutmuştur: yeniden istenmez.
void Incoming::ask(Job& job)
{
    while (job.asked.size() < kAhead && job.next < job.entries.size()) {
        const uint32_t i = job.next++;
        const Entry& e = job.entries[i];
        if (e.dir)
            continue;
        std::error_code err;
        if (fs::exists(job.place(i), err)) {
            job.progress.done += e.size;
            if (job.resumed)
                ++job.saved;
            else // listede iki kez, ya da Windows'un aynı saydığı iki ad: "a.txt" ve "A.txt"
                job.settled[i] = false;
            continue;
        }
        uint64_t from = fs::file_size(job.part(i), err);
        if (err || from > e.size)
            from = 0;
        job.asked.push_back(i);
        m_channel.send(Msg::Want, Writer().raw(job.id).u32(i).u64(from).u64(job.progress.done).out);
    }
    if (job.asked.empty())
        conclude(job);
}

namespace {
// Yarım dosyayı kaldığı yerden açar; önceki kısmı özete katar
bool reopen(const fs::path& part, uint64_t size, File& file, Hash& hash, uint64_t& at)
{
    hash = Hash();
    at = 0;
    std::error_code e;
    const uint64_t have = fs::file_size(part, e);
    if (!e && have > 0 && have <= size) {
        const File old(part, false);
        Bytes chunk(256 * 1024);
        while (old && at < have) {
            const size_t n = std::fread(chunk.data(), 1, size_t(std::min<uint64_t>(chunk.size(), have - at)), old.f);
            if (n == 0)
                return false;
            hash.add(chunk.data(), n);
            at += n;
        }
    }
    file = File(part, true, at > 0);
    return bool(file);
}
} // namespace

void Incoming::onData(Job& job, Reader& r)
{
    const uint32_t index = r.u32();
    if (!r.ok || job.asked.empty() || job.asked.front() != index)
        return; // vazgeçilen dosyanın kalanı
    const Entry& e = job.entries[index];
    if (!job.file) {
        if (job.retried[index] == 2)
            return;
        if (!reopen(job.part(index), e.size, job.file, job.hash, job.at)) {
            job.retried[index] = 2; // yazılamıyor: gerisi gelsin, sonunda başarısız sayılır
            return;
        }
    }
    const size_t n = r.left();
    if (job.at + n > e.size || std::fwrite(r.data(), 1, n, job.file.f) != n) {
        job.file.close();
        job.retried[index] = 2;
        return;
    }
    job.hash.add(r.data(), n);
    job.at += n;
    if (Clock::now() - job.told > kTellEvery) {
        job.told = Clock::now();
        Progress p = job.progress;
        p.done += job.at;
        m_events.progress(p);
    }
}

void Incoming::onEnd(Job& job, Reader& r)
{
    const uint32_t index = r.u32();
    const End how = End(r.u8());
    const Key theirs = r.fixed<32>();
    if (!r.ok || job.asked.empty() || job.asked.front() != index)
        return;
    const Entry& e = job.entries[index];
    bool ok = how == End::Ok && job.retried[index] != 2;
    if (ok && !job.file) // boş dosya ya da tamamı zaten inmiş yarım
        ok = reopen(job.part(index), e.size, job.file, job.hash, job.at);
    ok = ok && job.at == e.size;
    const bool closed = job.file.close();
    const bool right = ok && closed && equal(job.hash.done(), theirs);
    std::error_code err;
    if (right) {
        fs::last_write_time(job.part(index), fileTime(e.changed), err);
        ok = moveTo(job.part(index), job.place(index));
    } else {
        fs::remove(job.part(index), err);
        if (ok && closed && job.retried[index] == 0) { // içerik tutmadı (yarımı eskiydi): bir kez baştan istenir
            job.retried[index] = 1;
            job.asked.pop_front();
            job.asked.push_back(index);
            m_channel.send(Msg::Want, Writer().raw(job.id).u32(index).u64(0).u64(job.progress.done).out);
            return;
        }
        ok = false;
    }
    settle(job, index, ok);
}

void Incoming::settle(Job& job, uint32_t index, bool ok)
{
    job.asked.pop_front();
    job.at = 0;
    job.progress.done += job.entries[index].size;
    if (ok)
        ++job.saved;
    else
        job.settled[index] = false;
    ask(job); // hepsi bittiyse conclude() çağrılır ve job yıkılır
}

// En üstteki öğeleri hedefe koyar: aynı adda bir şey varsa yanına numaralı
void Incoming::conclude(Job& job)
{
    Outcome o;
    o.saved = job.saved;
    for (const auto& [index, ok] : job.settled) {
        ++o.missedCount;
        if (o.missed.size() < Outcome::kMissed)
            o.missed.push_back(job.entries[index].path);
    }
    std::error_code e;
    for (const Entry& entry : job.entries) {
        if (entry.path.find('/') != std::string::npos)
            continue;
        const fs::path from = longPath(job.staging / pathOf(entry.path));
        if (!fs::exists(from, e))
            continue;
        bool placed = false;
        for (int n = 1; n < 1000 && !placed; ++n) {
            const fs::path to = job.folder / pathOf(numbered(entry.path, n, entry.dir));
            placed = moveTo(from, to);
            if (placed)
                o.places.push_back(to);
            else if (!fs::exists(longPath(to), e))
                break; // dolu ad değil, başka bir engel
        }
        if (!placed) { // ara klasör silinmez, dosyalar orada durur
            o.how = Outcome::Failed;
            return end(job, o, true);
        }
    }
    fs::remove_all(longPath(job.staging.parent_path()), e);
    o.how = o.missedCount == 0 ? Outcome::Ok : o.saved > 0 ? Outcome::Partial : Outcome::Failed;
    end(job, o, true);
}

void Incoming::end(Job& job, Outcome o, bool tellPeer)
{
    if (tellPeer) {
        Writer w;
        w.raw(job.id).u8(uint8_t(o.how)).u32(o.saved).u32(o.missedCount).u16(uint16_t(o.missed.size()));
        for (const std::string& s : o.missed)
            w.text(s.substr(0, 1000));
        m_channel.send(Msg::Done, w.out);
    }
    if (o.how == Outcome::Cancelled && !job.staging.empty()) {
        job.file.close();
        std::error_code e;
        fs::remove_all(longPath(job.staging.filename() == kInside ? job.staging.parent_path() : job.staging), e);
    }
    const Progress p = job.progress;
    m_jobs.erase(job.id);
    m_events.finished(p, o);
}

void Incoming::cancel(const TransferId& id)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_cancels.push_back(id);
}

void Incoming::poll()
{
    std::vector<TransferId> all;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        all.swap(m_cancels);
    }
    for (const TransferId& id : all) {
        const auto it = m_jobs.find(id);
        if (it == m_jobs.end())
            continue;
        Outcome o;
        o.how = Outcome::Cancelled;
        end(*it->second, o, true);
    }
}

void Incoming::sweep(const fs::path& folder)
{
    std::error_code e;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(longPath(folder), e); !e && it != fs::directory_iterator(); it.increment(e)) {
        const std::string name = utf8(it->path().filename());
        std::error_code f;
        if (name.size() != sizeof kFolder - 1 + 32 || name.compare(0, sizeof kFolder - 1, kFolder) != 0
            || name.find_first_not_of("0123456789abcdef", sizeof kFolder - 1) != std::string::npos || it->symlink_status(f).type() != fs::file_type::directory)
            continue;
        const auto when = fs::last_write_time(it->path() / kList, f); // listemiz yoksa bizim değildir
        if (!f && fs::file_time_type::clock::now() - when > std::chrono::hours(24 * 7))
            old.push_back(it->path());
    }
    for (const fs::path& p : old)
        fs::remove_all(p, e);
}

} // namespace gardi
