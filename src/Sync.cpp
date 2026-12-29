#include "Sync.h"

#include "Disk.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#endif

namespace gardi {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

enum Op : uint8_t { Open = 1, List = 2, Hashes = 3, Give = 4, Apply = 5, Forget = 6, Changed = 7, Answer = 0x80 };
constexpr size_t kPart = 48 * 1024, kMaxMessage = 128 * 1024 * 1024;
constexpr size_t kBatchFiles = 400;
constexpr uint64_t kBatchBytes = 256ull << 20;
constexpr int kEvery = 10 * 60 * 1000; // haber gelmese de bu kadarda bir bakılır
constexpr int kRounds = 8;             // art arda en çok bu kadar tur, sonra biraz ara
constexpr char kIncoming[] = ".gardi-gelen";

bool sayParts(const SyncWire& wire, const Key& peer, uint8_t op, const PairId& id, uint32_t question, const Bytes& body)
{
    size_t at = 0;
    do {
        const size_t n = std::min(kPart, body.size() - at);
        const bool last = at + n == body.size();
        if (!wire.say(peer, Writer().raw(id).u8(op).u32(question).u8(last).raw(body.data() + at, n).out))
            return false;
        at += n;
    } while (at < body.size());
    return true;
}

void put(Writer& w, const Node& n) { w.u8(n.dir).u64(n.size).i64(n.changed); }
Node node(Reader& r)
{
    Node n;
    n.dir = r.u8() != 0;
    n.size = r.u64();
    n.changed = r.i64();
    return n;
}

Bytes readAll(const fs::path& p)
{
    std::error_code e;
    const uint64_t n = fs::file_size(longPath(p), e);
    if (e || n > kMaxMessage)
        return {};
    Bytes b(static_cast<size_t>(n));
    const File f(p, false);
    if (!f || std::fread(b.data(), 1, b.size(), f.f) != b.size())
        return {};
    return b;
}
bool writeAll(const fs::path& p, const Bytes& b) // yarım kalırsa eskisi durur
{
    fs::path temp = p;
    temp += ".yeni";
    {
        File f(temp, true);
        if (!f || std::fwrite(b.data(), 1, b.size(), f.f) != b.size() || !f.close())
            return false;
    }
#ifdef _WIN32
    return MoveFileExW(longPath(temp).c_str(), longPath(p).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code e;
    fs::rename(temp, p, e);
    return !e;
#endif
}

// Gelenlerin biriktiği yer; eski bir turdan kalan parçalar silinir
fs::path makeIncoming(const fs::path& folder)
{
    const fs::path at = folder / kIncoming;
    std::error_code e;
    if (fs::symlink_status(longPath(at), e).type() == fs::file_type::directory)
        fs::remove_all(longPath(at), e);
    if (!fs::create_directory(longPath(at), e))
        return {};
    hide(at);
    return at;
}
void dropIncoming(const fs::path& at)
{
    std::error_code e;
    if (!at.empty() && at.filename() == kIncoming)
        fs::remove_all(longPath(at), e);
}

fs::path basePath(const fs::path& data, const PairId& id) { return data / ("esit-" + hex(id) + ".bilinen"); }
Base loadBase(const fs::path& p, const PairId& token)
{
    const Bytes b = readAll(p);
    Reader r(b);
    Base base;
    if (r.u8() != 1 || r.fixed<16>() != token)
        return {};
    for (uint32_t n = r.u32(); n > 0 && r.ok; --n) {
        const std::string path = r.text();
        Known k;
        k.mine = node(r);
        k.theirs = node(r);
        base[path] = k;
    }
    return r.ok ? base : Base{};
}
bool saveBase(const fs::path& p, const PairId& token, const Base& base)
{
    Writer w;
    w.u8(1).raw(token).u32(uint32_t(base.size()));
    for (const auto& [path, k] : base) {
        w.text(path);
        put(w, k.mine);
        put(w, k.theirs);
    }
    return writeAll(p, w.out);
}

bool inside(const fs::path& a, const fs::path& b) // a, b'nin kendisi ya da içi
{
    const auto parts = [](const fs::path& p) {
        std::error_code e;
        const fs::path real = fs::weakly_canonical(p, e);
        std::vector<std::string> all;
        for (const fs::path& x : e ? p.lexically_normal() : real)
            if (const std::string s = utf8(x); !s.empty() && s != ".")
                all.push_back(s);
        return all;
    };
    const auto x = parts(a), y = parts(b);
    return !y.empty() && x.size() >= y.size() && std::equal(y.begin(), y.end(), x.begin(), sameText);
}

} // namespace

std::string folderProblem(const fs::path& folder, const std::vector<fs::path>& others)
{
    std::error_code e;
    if (folder.empty() || !fs::is_directory(longPath(folder), e) || e)
        return "Bu klasörü bulamıyorum";
    if (!folder.is_absolute() || folder.lexically_normal().relative_path().empty())
        return "Bütün bir diski eşitleyemem, içinden bir klasör seç";
#ifdef _WIN32
    for (const wchar_t* name : {L"USERPROFILE", L"SystemRoot", L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramData", L"APPDATA", L"LOCALAPPDATA"}) {
        wchar_t v[MAX_PATH];
        const DWORD n = GetEnvironmentVariableW(name, v, MAX_PATH);
        if (n == 0 || n >= MAX_PATH)
            continue;
        if (inside(v, folder))
            return "Bu klasörün içinde Windows'un ya da programların dosyaları var, daha küçük bir klasör seç";
        if (wcscmp(name, L"USERPROFILE") != 0 && inside(folder, v))
            return "Burası Windows'un ya da programların yeri, eşitlemeyelim";
    }
#else
    if (const char* home = std::getenv("HOME"); home && *home && inside(home, folder))
        return "Bu klasörün içinde programların dosyaları var, daha küçük bir klasör seç";
#endif
    for (const fs::path& o : others)
        if (inside(folder, o) || inside(o, folder))
            return "Bu klasör, eşitlenen başka bir klasörle iç içe";
    return {};
}

// ---------------------------------------------------------------- haber

#ifdef _WIN32
Watch::Watch(const fs::path& folder, std::function<void()> changed)
{
    const HANDLE h = FindFirstChangeNotificationW(longPath(folder).c_str(), TRUE,
                                                  FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
    if (h == INVALID_HANDLE_VALUE)
        return;
    m_change = h;
    m_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_thread = std::thread([this, changed = std::move(changed)] {
        const HANDLE both[] = {HANDLE(m_stop), HANDLE(m_change)};
        while (WaitForMultipleObjects(2, both, FALSE, INFINITE) == WAIT_OBJECT_0 + 1) {
            changed();
            if (!FindNextChangeNotification(HANDLE(m_change)) || WaitForSingleObject(HANDLE(m_stop), 200) == WAIT_OBJECT_0)
                break;
        }
    });
}
Watch::~Watch()
{
    if (m_stop)
        SetEvent(HANDLE(m_stop));
    if (m_thread.joinable())
        m_thread.join();
    if (m_change)
        FindCloseChangeNotification(HANDLE(m_change));
    if (m_stop)
        CloseHandle(HANDLE(m_stop));
}
#else
Watch::Watch(const fs::path&, std::function<void()>) { }
Watch::~Watch() = default;
#endif

// ---------------------------------------------------------------- SyncMaster

SyncMaster::SyncMaster(const fs::path& data, std::string ownName, SyncWire wire, Tell tell)
    : m_data(data)
    , m_name(std::move(ownName))
    , m_wire(std::move(wire))
    , m_tell(std::move(tell))
{
    const Bytes b = readAll(m_data / "esitleme");
    Reader r(b);
    if (r.u8() == 1)
        for (uint16_t n = r.u16(); n > 0 && r.ok; --n) {
            SyncPair p;
            p.id = r.fixed<16>();
            p.peer = r.fixed<32>();
            p.name = r.text();
            p.folder = pathOf(r.text());
            p.flow = Flow(std::min<int>(r.u8(), 2));
            if (r.ok)
                m_pairs.push_back(p);
        }
    m_thread = std::thread([this] { run(); });
}

void SyncMaster::stop()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_stop = m_broken = true;
        m_wake.notify_all();
    }
    if (m_thread.joinable())
        m_thread.join();
}

void SyncMaster::save() const // m_lock altında
{
    Writer w;
    w.u8(1).u16(uint16_t(m_pairs.size()));
    for (const SyncPair& p : m_pairs)
        w.raw(p.id).raw(p.peer).text(p.name).text(utf8(p.folder)).u8(uint8_t(p.flow));
    writeAll(m_data / "esitleme", w.out);
}

std::vector<SyncPair> SyncMaster::pairs() const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    return m_pairs;
}
SyncState SyncMaster::state(const PairId& id) const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    const auto it = m_states.find(id);
    return it == m_states.end() ? SyncState{} : it->second;
}

void SyncMaster::due(const PairId& id, int ms) // m_lock altında; daha erken bir iş varsa o kalır
{
    const auto at = Clock::now() + milliseconds(ms);
    const auto it = m_due.find(id);
    if (it == m_due.end() || at < it->second)
        m_due[id] = at;
    m_wake.notify_all();
}

PairId SyncMaster::add(const Key& peer, const std::string& name, const fs::path& folder, Flow flow)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    SyncPair p;
    p.id = randomArray<16>();
    p.peer = peer;
    p.name = name;
    p.folder = folder;
    p.flow = flow;
    m_pairs.push_back(p);
    save();
    due(p.id, 0);
    return p.id;
}

void SyncMaster::setFlow(const PairId& id, Flow flow)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    for (SyncPair& p : m_pairs)
        if (p.id == id)
            p.flow = flow;
    save();
    due(id, 0);
}

void SyncMaster::remove(const PairId& id)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    if (m_doing == id)
        m_broken = true;
    std::optional<Key> peer;
    for (const SyncPair& p : m_pairs)
        if (p.id == id)
            peer = p.peer;
    m_pairs.erase(std::remove_if(m_pairs.begin(), m_pairs.end(), [&](const SyncPair& p) { return p.id == id; }), m_pairs.end());
    m_states.erase(id);
    m_due.erase(id);
    if (peer && m_links.count(*peer))
        m_prune.insert(*peer);
    save();
    std::error_code e;
    fs::remove(basePath(m_data, id), e);
    m_wake.notify_all();
}

void SyncMaster::forget(const Key& peer)
{
    for (const SyncPair& p : pairs())
        if (p.peer == peer)
            remove(p.id);
}

void SyncMaster::syncNow(const PairId& id)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    due(id, 0);
}
void SyncMaster::confirm(const PairId& id)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_confirmed.insert(id);
    due(id, 0);
}

void SyncMaster::reunite(const PairId& id)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_reunite.insert(id);
    due(id, 0);
}

void SyncMaster::linked(const Key& peer, const std::string& name)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_links[peer] = name;
    for (const SyncPair& p : m_pairs)
        if (p.peer == peer)
            due(p.id, 500);
}

void SyncMaster::unlinked(const Key& peer)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_links.erase(peer);
    if (m_with == peer)
        m_broken = true;
    m_wake.notify_all();
}

void SyncMaster::heard(const Key& peer, const Bytes& message)
{
    Reader r(message);
    const PairId id = r.fixed<16>();
    const uint8_t op = r.u8();
    const uint32_t question = r.u32();
    const bool last = r.u8() != 0;
    if (!r.ok)
        return;
    const std::lock_guard<std::mutex> hold(m_lock);
    if (op == Changed) {
        if (std::any_of(m_pairs.begin(), m_pairs.end(), [&](const SyncPair& p) { return p.id == id && p.peer == peer; }))
            due(id, 100);
        return;
    }
    if (!(op & Answer) || m_with != peer || question != m_question || m_answer || m_parts.size() + r.left() > kMaxMessage)
        return;
    m_parts.insert(m_parts.end(), r.data(), r.data() + r.left());
    if (last) {
        m_answer = std::exchange(m_parts, {});
        m_wake.notify_all();
    }
}

void SyncMaster::finished(const Progress& p, const Outcome& o)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    if (m_top.empty() || p.name != m_top)
        return;
    m_moved = o;
    m_places = o.places;
    m_wake.notify_all();
}

fs::path SyncMaster::folder() const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    return m_top.empty() ? fs::path() : m_incoming; // yalnızca istediğimiz sırada
}

void SyncMaster::report(const PairId& id, const SyncState& s)
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (std::none_of(m_pairs.begin(), m_pairs.end(), [&](const SyncPair& p) { return p.id == id; }))
            return;
        m_states[id] = s;
    }
    if (m_tell)
        m_tell(id, s);
}

Bytes SyncMaster::living(const Key& peer) const // o bilgisayarla süren bütün eşitlemeler: öbür yan, burada kaldırılmış olanı unutsun
{
    Writer ids;
    uint16_t n = 0;
    for (const SyncPair& p : pairs())
        if (p.peer == peer)
            ids.raw(p.id), ++n;
    return Writer().u16(n).raw(ids.out).out;
}

std::optional<Bytes> SyncMaster::ask(const Key& peer, uint8_t op, const PairId& id, const Bytes& body)
{
    uint32_t question;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (m_broken)
            return std::nullopt;
        question = ++m_question;
        m_parts.clear();
        m_answer.reset();
    }
    if (!sayParts(m_wire, peer, op, id, question, body))
        return std::nullopt;
    std::unique_lock<std::mutex> hold(m_lock);
    m_wake.wait(hold, [&] { return m_broken || m_answer; });
    return m_broken ? std::nullopt : std::exchange(m_answer, std::nullopt);
}

void SyncMaster::watchAll() // m_thread'den
{
    const auto all = pairs();
    for (auto it = m_watches.begin(); it != m_watches.end();)
        it = std::any_of(all.begin(), all.end(), [&](const SyncPair& p) { return p.id == it->first; }) ? std::next(it) : m_watches.erase(it);
    for (const SyncPair& p : all) {
        auto& w = m_watches[p.id];
        if (!w || !w->on())
            w = std::make_unique<Watch>(p.folder, [this, id = p.id] {
                const std::lock_guard<std::mutex> hold(m_lock);
                m_due[id] = Clock::now() + milliseconds(m_settle); // her yeni değişiklikte biraz daha bekler: kaydetme bitsin
                m_wake.notify_all();
            });
    }
}

void SyncMaster::run()
{
    std::map<PairId, int> rounds;
    for (;;) {
        std::optional<SyncPair> pair;
        bool confirmed = false;
        watchAll();
        {
            std::unique_lock<std::mutex> hold(m_lock);
            const size_t known = m_pairs.size();
            while (!m_stop && !pair && m_prune.empty()) {
                auto next = Clock::now() + std::chrono::hours(1);
                for (const SyncPair& p : m_pairs) {
                    const auto it = m_due.find(p.id);
                    if (it == m_due.end() || !m_links.count(p.peer))
                        continue;
                    if (it->second <= Clock::now()) {
                        pair = p;
                        break;
                    }
                    next = std::min(next, it->second);
                }
                if (pair)
                    break;
                if (m_pairs.size() != known) // yeni bir klasör: önce izlemeye alınsın
                    break;
                m_wake.wait_until(hold, next);
            }
            if (m_stop)
                break;
            if (!m_prune.empty()) {
                const Key peer = *m_prune.begin();
                m_prune.erase(m_prune.begin());
                hold.unlock();
                sayParts(m_wire, peer, Forget, PairId{}, 0, living(peer));
                continue;
            }
            if (!pair)
                continue;
            m_due.erase(pair->id);
            confirmed = m_confirmed.erase(pair->id) > 0;
            m_with = pair->peer;
            m_doing = pair->id;
            m_broken = false;
            std::error_code e;
            if (m_reunite.erase(pair->id))
                fs::remove(basePath(m_data, pair->id), e);
        }
        const bool again = pass(*pair, confirmed);
        const std::lock_guard<std::mutex> hold(m_lock);
        m_with.reset();
        m_doing.reset();
        m_top.clear();
        const SyncState& s = m_states[pair->id];
        if (std::none_of(m_pairs.begin(), m_pairs.end(), [&](const SyncPair& p) { return p.id == pair->id; }))
            continue;
        if (again && ++rounds[pair->id] < kRounds) {
            due(pair->id, 100);
        } else {
            rounds[pair->id] = 0;
            due(pair->id, s.phase == SyncState::Held ? kEvery : again || s.phase == SyncState::Failed || s.skipped ? m_retry : kEvery);
        }
    }
    m_watches.clear();
}

bool SyncMaster::pass(const SyncPair& pair, bool confirmed)
{
    SyncState s = state(pair.id);
    const std::string there = s.there;
    s = {};
    s.there = there;
    const auto fail = [&](const std::string& why) {
        s.phase = SyncState::Failed;
        s.trouble = why;
        report(pair.id, s);
        return false;
    };
    const auto lost = [&] { // bağlantı gitti: kaldığı yerden, bağlanınca
        s.phase = SyncState::Waiting;
        report(pair.id, s);
        return false;
    };
    s.phase = SyncState::Looking;
    report(pair.id, s);

    const Scan mine = scanTree(pair.folder);
    if (!mine.ok)
        return fail("Buradaki klasörü açamıyorum");
    const auto opened = ask(pair.peer, Open, pair.id, Writer().text(pair.name).raw(living(pair.peer)).out);
    if (!opened)
        return lost();
    Reader o(*opened);
    const bool open = o.u8() != 0;
    const PairId token = o.fixed<16>();
    s.there = o.text();
    if (!o.ok || !open)
        return fail("Öbür bilgisayar klasörü hazırlayamadı");

    const auto listed = ask(pair.peer, List, pair.id, {});
    if (!listed)
        return lost();
    Scan theirs;
    Reader l(*listed);
    theirs.ok = l.u8() != 0;
    for (uint32_t n = l.u32(); n > 0 && l.ok; --n) {
        const std::string path = l.text();
        const Node x = node(l);
        if (safePath(path))
            theirs.tree[path] = x;
        else
            theirs.unknown.push_back(path);
    }
    for (uint32_t n = l.u32(); n > 0 && l.ok; --n)
        theirs.unknown.push_back(l.text());
    if (!l.ok || !theirs.ok)
        return fail("Öbür bilgisayardaki klasörü açamıyorum");

    const fs::path file = basePath(m_data, pair.id);
    const Base base = loadBase(file, token);
    Plan plan = planSync(base, mine, theirs, pair.flow);
    if (!plan.compare.empty()) {
        Writer w;
        w.u32(uint32_t(plan.compare.size()));
        for (const std::string& p : plan.compare)
            w.text(p);
        const auto hashed = ask(pair.peer, Hashes, pair.id, w.out);
        if (!hashed)
            return lost();
        Reader r(*hashed);
        const std::set<std::string> asked(plan.compare.begin(), plan.compare.end());
        std::set<std::string> equal;
        for (const std::string& p : plan.compare) {
            const bool ok = r.u8() != 0;
            const Key k = r.fixed<32>();
            if (const auto h = ok ? hashFile(pair.folder / pathOf(p)) : std::nullopt; h && r.ok && *h == k)
                equal.insert(p);
        }
        if (!r.ok)
            return fail("Öbür bilgisayarın cevabını anlamadım");
        plan = planSync(base, mine, theirs, pair.flow, equal, asked);
    }

    const auto count = [](const Base& b) { return int(std::count_if(b.begin(), b.end(), [](const auto& x) { return !x.second.mine.dir; })); };
    s.conflicts = plan.conflicts;
    if (plan.empty()) {
        if (!saveBase(file, token, plan.settled))
            return fail("Ne yaptığımı kaydedemedim, disk dolu olabilir");
        s.phase = SyncState::Done;
        s.files = count(plan.settled);
        report(pair.id, s);
        return false;
    }
    if (!confirmed && drastic(plan, base)) {
        s.phase = SyncState::Held;
        s.removes = plan.removes;
        report(pair.id, s);
        return false;
    }

    s.phase = SyncState::Moving;
    s.total = int(plan.give.size() + plan.bring.size());
    report(pair.id, s);
    std::vector<Keeper::Result> here(plan.mine.size()), away(plan.theirs.size());
    Keeper keeper(pair.folder, m_name);
    Keeper::sweep(pair.folder);
    const auto moves = [](const Step& x) { return x.what == Step::Put || x.what == Step::PutKeep; };
    const auto keep = [&] { return saveBase(file, token, conclude(base, plan, mine, theirs, here, away)); };
    // which: plan.theirs'teki sıraları
    const auto applyThere = [&](const std::vector<size_t>& which, const std::string& top) {
        if (which.empty() && plan.give.empty())
            return true; // yoksa boş da olsa gider: gelecekleri yeri hazırlatır
        Writer w;
        w.text(top).u32(uint32_t(which.size()));
        for (const size_t i : which) {
            const Step& x = plan.theirs[i];
            w.u8(x.what).text(x.path).u8(x.expected.has_value());
            put(w, x.expected.value_or(Node{}));
        }
        const auto done = ask(pair.peer, Apply, pair.id, w.out);
        if (!done)
            return false;
        Reader r(*done);
        for (const size_t i : which) {
            Keeper::Result x;
            x.ok = r.u8() != 0;
            const bool has = r.u8() != 0;
            const Node n = node(r);
            if (has)
                x.now = n;
            if (r.ok)
                away[i] = x;
        }
        return true;
    };
    const auto waitMoved = [&]() -> std::optional<Outcome> {
        std::unique_lock<std::mutex> hold(m_lock);
        m_wake.wait(hold, [&] { return m_broken || m_moved; });
        return m_broken ? std::nullopt : m_moved;
    };
    const auto expectMove = [&] {
        const std::string top = "g-" + hex(randomArray<8>());
        const std::lock_guard<std::mutex> hold(m_lock);
        m_top = top;
        m_moved.reset();
        m_places.clear();
        return top;
    };
    // Sıradaki parçanın sonu
    const auto batch = [&](const std::vector<Step>& steps, const Tree& source, size_t from) {
        uint64_t bytes = 0;
        size_t i = from;
        for (; i < steps.size() && i - from < kBatchFiles && bytes < kBatchBytes; ++i)
            if (const auto it = source.find(steps[i].path); it != source.end())
                bytes += it->second.size;
        return i;
    };

    // Önce silmeler ve klasörler, sonra dosyalar
    std::vector<size_t> first;
    size_t atThere = 0, atHere = 0;
    for (; atThere < plan.theirs.size() && !moves(plan.theirs[atThere]); ++atThere)
        first.push_back(atThere);
    if (!applyThere(first, {}))
        return keep(), lost();
    for (; atHere < plan.mine.size() && !moves(plan.mine[atHere]); ++atHere)
        here[atHere] = keeper.apply(plan.mine[atHere]);
    if (!keep())
        return fail("Ne yaptığımı kaydedemedim, disk dolu olabilir");

    std::string trouble;
    const auto judge = [&](const Outcome& x, bool toHere) {
        if (x.how == Outcome::NoSpace)
            trouble = toHere ? "Bu bilgisayarda yer yok" : "Öbür bilgisayarda yer yok";
        else if (x.how == Outcome::Refused)
            trouble = "Öbür bilgisayar dosyaları almadı";
        return trouble.empty();
    };
    while (atThere < plan.theirs.size() && trouble.empty()) {
        const size_t end = batch(plan.theirs, mine.tree, atThere);
        std::vector<size_t> which;
        std::vector<std::string> paths;
        for (; atThere < end; ++atThere) {
            which.push_back(atThere);
            paths.push_back(plan.theirs[atThere].path);
        }
        const std::string top = expectMove();
        const auto id = m_wire.send(pair.peer, pair.folder, paths, top);
        const auto moved = id ? waitMoved() : std::nullopt;
        if (!moved) {
            if (id)
                m_wire.cancel(*id);
            return lost();
        }
        if (!judge(*moved, false))
            break;
        if (!applyThere(which, top))
            return keep(), lost();
        s.moved += int(which.size());
        if (!keep())
            return fail("Ne yaptığımı kaydedemedim, disk dolu olabilir");
        report(pair.id, s);
    }
    if (atHere < plan.mine.size() && trouble.empty()) {
        const fs::path incoming = makeIncoming(pair.folder);
        if (incoming.empty())
            return fail("Buradaki klasöre yazamıyorum");
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            m_incoming = incoming;
        }
        while (atHere < plan.mine.size() && trouble.empty()) {
            const size_t from = atHere, end = batch(plan.mine, theirs.tree, atHere);
            const std::string top = expectMove();
            Writer w;
            w.text(top).u32(uint32_t(end - from));
            for (size_t i = from; i < end; ++i)
                w.text(plan.mine[i].path);
            const auto given = ask(pair.peer, Give, pair.id, w.out);
            const bool comes = given && !given->empty() && (*given)[0] != 0;
            const auto moved = comes ? waitMoved() : std::nullopt;
            if (!given || (comes && !moved))
                return dropIncoming(incoming), lost();
            atHere = end;
            if (!comes)
                continue;
            if (!judge(*moved, true))
                break;
            fs::path place;
            {
                const std::lock_guard<std::mutex> hold(m_lock);
                if (!m_places.empty())
                    place = m_places[0];
            }
            for (size_t i = from; i < end && !place.empty(); ++i)
                here[i] = keeper.apply(plan.mine[i], place / pathOf(plan.mine[i].path));
            s.moved += int(end - from);
            if (!keep())
                return dropIncoming(incoming), fail("Ne yaptığımı kaydedemedim, disk dolu olabilir");
            report(pair.id, s);
        }
        dropIncoming(incoming);
    }
    if (!trouble.empty())
        return fail(trouble);

    int did = 0;
    const auto tally = [&](const std::vector<Step>& steps, const std::vector<Keeper::Result>& results, int& files) {
        for (size_t i = 0; i < steps.size(); ++i) {
            did += results[i].ok;
            if (moves(steps[i]))
                files += results[i].ok, s.skipped += !results[i].ok;
            else if (steps[i].what == Step::Remove)
                s.removed += results[i].ok, s.skipped += !results[i].ok;
        }
    };
    tally(plan.mine, here, s.brought);
    tally(plan.theirs, away, s.gave);
    s.files = count(conclude(base, plan, mine, theirs, here, away));
    s.phase = SyncState::Done;
    report(pair.id, s);
    return did > 0; // çakışma adıyla kalanlar da gitsin
}

// ---------------------------------------------------------------- SyncHost

SyncHost::SyncHost(const fs::path& data, std::string ownName, SyncWire wire, std::function<fs::path(const std::string&)> place, std::function<void()> changed)
    : m_data(data)
    , m_name(std::move(ownName))
    , m_wire(std::move(wire))
    , m_place(std::move(place))
    , m_changed(std::move(changed))
{
    const Bytes b = readAll(m_data / "esitlenen");
    Reader r(b);
    if (r.u8() == 1)
        for (uint16_t n = r.u16(); n > 0 && r.ok; --n) {
            Entry e;
            e.about.id = r.fixed<16>();
            e.about.peer = r.fixed<32>();
            e.about.name = r.text();
            e.about.folder = pathOf(r.text());
            e.token = r.fixed<16>();
            if (r.ok)
                m_entries.push_back(std::move(e));
        }
    m_thread = std::thread([this] { run(); });
}

void SyncHost::stop()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_stop = true;
        m_wake.notify_all();
    }
    if (m_thread.joinable())
        m_thread.join();
}

void SyncHost::save() const // m_lock altında
{
    Writer w;
    w.u8(1).u16(uint16_t(m_entries.size()));
    for (const Entry& e : m_entries)
        w.raw(e.about.id).raw(e.about.peer).text(e.about.name).text(utf8(e.about.folder)).raw(e.token);
    writeAll(m_data / "esitlenen", w.out);
}

std::vector<SyncHost::Shared> SyncHost::shared() const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    std::vector<Shared> all;
    for (const Entry& e : m_entries)
        all.push_back(e.about);
    return all;
}

std::string SyncHost::setFolder(const PairId& id, const fs::path& folder)
{
    std::unique_ptr<Watch> old; // kilidin dışında kapanmalı: haberi kilidi bekliyor olabilir
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        std::vector<fs::path> others;
        for (const Entry& e : m_entries)
            if (e.about.id != id)
                others.push_back(e.about.folder);
        if (const std::string why = folderProblem(folder, others); !why.empty())
            return why;
        for (Entry& e : m_entries)
            if (e.about.id == id && e.about.folder != folder) {
                e.about.folder = folder;
                e.token = randomArray<16>();
                old = std::move(e.watch);
                *e.dirty = true;
            }
        save();
        m_wake.notify_all();
    }
    if (m_changed)
        m_changed();
    return {};
}

void SyncHost::unlinked(const Key& peer)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_parts.erase(peer);
    m_asks.erase(std::remove_if(m_asks.begin(), m_asks.end(), [&](const Ask& a) { return a.peer == peer; }), m_asks.end());
    if (m_linked == peer)
        m_incoming.clear();
}

void SyncHost::heard(const Key& peer, const Bytes& message)
{
    Reader r(message);
    Ask a;
    a.peer = peer;
    a.id = r.fixed<16>();
    a.op = r.u8();
    a.question = r.u32();
    const bool last = r.u8() != 0;
    if (!r.ok || (a.op & Answer))
        return;
    const std::lock_guard<std::mutex> hold(m_lock);
    Bytes& parts = m_parts[peer];
    if (parts.size() + r.left() > kMaxMessage || m_asks.size() > 64) {
        parts.clear();
        return;
    }
    parts.insert(parts.end(), r.data(), r.data() + r.left());
    if (!last)
        return;
    a.body = std::exchange(parts, {});
    m_asks.push_back(std::move(a));
    m_wake.notify_all();
}

void SyncHost::finished(const Progress& p, const Outcome& o)
{
    if (!p.incoming)
        return;
    const std::lock_guard<std::mutex> hold(m_lock);
    if (!o.places.empty())
        m_arrived[p.name] = o.places[0];
}

fs::path SyncHost::folder() const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    return m_incoming;
}

void SyncHost::watch(Entry& e) // m_lock altında
{
    if (!e.watch || !e.watch->on())
        e.watch = std::make_unique<Watch>(e.about.folder, [this, dirty = e.dirty] {
            *dirty = true; // kilit yok: bizi kapatan kilidi tutuyor olabilir
            m_wake.notify_all();
        });
}

void SyncHost::run()
{
    std::map<PairId, Clock::time_point> due;
    for (;;) {
        std::optional<Ask> ask;
        std::vector<std::pair<Key, PairId>> tell;
        {
            std::unique_lock<std::mutex> hold(m_lock);
            for (Entry& e : m_entries)
                watch(e);
            m_wake.wait_for(hold, milliseconds(500), [&] {
                return m_stop || !m_asks.empty() || std::any_of(m_entries.begin(), m_entries.end(), [](const Entry& e) { return bool(*e.dirty); });
            });
            if (m_stop)
                break;
            for (Entry& e : m_entries) {
                if (e.dirty->exchange(false))
                    due[e.about.id] = Clock::now() + milliseconds(m_settle);
                if (const auto it = due.find(e.about.id); it != due.end() && it->second <= Clock::now()) {
                    due.erase(it);
                    tell.push_back({e.about.peer, e.about.id});
                }
            }
            if (!m_asks.empty()) {
                ask = std::move(m_asks.front());
                m_asks.pop_front();
            }
        }
        for (const auto& [peer, id] : tell)
            sayParts(m_wire, peer, Changed, id, 0, {});
        if (ask && ask->op == Forget)
            answer(*ask);
        else if (ask)
            sayParts(m_wire, ask->peer, ask->op | Answer, ask->id, ask->question, answer(*ask));
    }
    std::vector<Entry> gone;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        gone.swap(m_entries);
    }
}

void SyncHost::prune(const Key& peer, Reader& r) // ana bilgisayarda kaldırılmış olanlar; dosyalar kalır
{
    std::set<PairId> living;
    for (uint16_t n = r.u16(); n > 0 && r.ok; --n)
        living.insert(r.fixed<16>());
    if (!r.ok)
        return;
    std::vector<Entry> gone; // kilidin dışında kapanır
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        for (auto it = m_entries.begin(); it != m_entries.end();)
            if (it->about.peer == peer && !living.count(it->about.id)) {
                gone.push_back(std::move(*it));
                it = m_entries.erase(it);
            } else {
                ++it;
            }
        if (gone.empty())
            return;
        save();
    }
    gone.clear();
    if (m_changed)
        m_changed();
}

Bytes SyncHost::answer(const Ask& ask)
{
    Reader r(ask.body);
    fs::path folder;
    PairId token{};
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        for (const Entry& e : m_entries)
            if (e.about.id == ask.id && e.about.peer == ask.peer) {
                folder = e.about.folder;
                token = e.token;
            }
        m_linked = ask.peer;
    }
    if (ask.op == Open) {
        const std::string name = r.text();
        prune(ask.peer, r);
        if (folder.empty() && r.ok) {
            fs::path place = m_place(name);
            std::error_code e;
            fs::create_directories(longPath(place), e);
            std::vector<fs::path> others;
            for (const Shared& s : shared())
                others.push_back(s.folder);
            const fs::path wish = place;
            for (int n = 2; n < 100 && !folderProblem(place, others).empty(); ++n) {
                place = wish.parent_path() / pathOf(numbered(utf8(wish.filename()), n, true));
                fs::create_directories(longPath(place), e);
            }
            if (!folderProblem(place, others).empty())
                return Writer().u8(0).raw(token).text({}).out;
            Entry fresh;
            fresh.about = {ask.id, ask.peer, name, place};
            fresh.token = token = randomArray<16>();
            folder = place;
            {
                const std::lock_guard<std::mutex> hold(m_lock);
                m_entries.push_back(std::move(fresh));
                save();
            }
            if (m_changed)
                m_changed();
        }
        return Writer().u8(!folder.empty()).raw(token).text(utf8(folder)).out;
    }
    if (ask.op == Forget) {
        prune(ask.peer, r);
        return {};
    }
    if (folder.empty()) // böyle bir eşitleme yok
        return Writer().u8(0).u32(0).u32(0).out;

    if (ask.op == List) {
        const Scan s = scanTree(folder);
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            m_arrived.clear();
            m_incoming.clear();
        }
        dropIncoming(folder / kIncoming); // önceki turdan kalan
        Keeper::sweep(folder);
        Writer w;
        w.u8(s.ok).u32(uint32_t(s.tree.size()));
        for (const auto& [path, n] : s.tree) {
            w.text(path);
            put(w, n);
        }
        w.u32(uint32_t(s.unknown.size()));
        for (const std::string& u : s.unknown)
            w.text(u);
        return std::move(w.out);
    }
    if (ask.op == Hashes) {
        Writer w;
        const Keeper k(folder, m_name);
        for (uint32_t n = r.u32(); n > 0 && r.ok; --n) {
            const std::string path = r.text();
            const auto now = safePath(path) ? k.look(path) : std::nullopt;
            const auto h = now && !now->dir && now->changed != INT64_MIN ? hashFile(folder / pathOf(path)) : std::nullopt;
            w.u8(h.has_value()).raw(h.value_or(Key{}));
        }
        return std::move(w.out);
    }
    if (ask.op == Give) {
        const std::string top = r.text();
        std::vector<std::string> paths;
        for (uint32_t n = r.u32(); n > 0 && r.ok; --n)
            if (const std::string p = r.text(); safePath(p))
                paths.push_back(p);
        const auto id = r.ok && safePath(top) ? m_wire.send(ask.peer, folder, paths, top) : std::nullopt;
        return Writer().u8(id.has_value()).out;
    }
    if (ask.op == Apply) {
        const std::string top = r.text();
        fs::path place;
        if (!top.empty()) {
            const std::lock_guard<std::mutex> hold(m_lock);
            if (const auto it = m_arrived.find(top); it != m_arrived.end()) {
                place = it->second;
                m_arrived.erase(it);
            }
        } else { // sıra dosyalara geliyor: gelecekleri yer hazır olsun
            const fs::path at = makeIncoming(folder);
            const std::lock_guard<std::mutex> hold(m_lock);
            m_incoming = at;
        }
        Keeper keeper(folder, m_name);
        Writer w;
        for (uint32_t n = r.u32(); n > 0 && r.ok; --n) {
            Step s;
            s.what = Step::Do(r.u8());
            s.path = r.text();
            const bool has = r.u8() != 0;
            const Node x = node(r);
            if (has)
                s.expected = x;
            if (!r.ok)
                break;
            const bool moves = s.what == Step::Put || s.what == Step::PutKeep;
            const Keeper::Result done = s.what > Step::Aside || (moves && place.empty()) ? Keeper::Result{} : keeper.apply(s, moves ? place / pathOf(s.path) : fs::path());
            w.u8(done.ok).u8(done.now.has_value());
            put(w, done.now.value_or(Node{}));
        }
        std::error_code e;
        if (!place.empty())
            fs::remove_all(longPath(place), e);
        return std::move(w.out);
    }
    return {};
}

} // namespace gardi
