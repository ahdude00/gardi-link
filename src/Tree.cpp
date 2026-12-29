#include "Tree.h"

#include "Disk.h"

#include <algorithm>
#include <ctime>

#ifdef _WIN32
#include <windows.h>
#endif

namespace gardi {
namespace {

constexpr size_t kMost = 200000; // bir klasörde bundan çok öğe eşitlenmez
constexpr int kDeep = 60;

std::string parentOf(const std::string& path)
{
    const size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}
std::string nameOf(const std::string& path) { return path.substr(path.rfind('/') + 1); }
std::string join(const std::string& folder, const std::string& name) { return folder.empty() ? name : folder + '/' + name; }

std::string folded(const std::string& s)
{
#ifdef _WIN32
    std::wstring w = pathOf(s).wstring();
    CharUpperBuffW(w.data(), DWORD(w.size()));
    return utf8(w);
#else
    std::string out = s;
    for (char& c : out)
        c = c >= 'a' && c <= 'z' ? char(c - 32) : c;
    return out;
#endif
}

std::string today(int daysAgo = 0)
{
    const std::time_t t = std::time(nullptr) - std::time_t(daysAgo) * 86400;
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &t);
#else
    localtime_r(&t, &parts);
#endif
    char s[16];
    std::strftime(s, sizeof s, "%Y-%m-%d", &parts);
    return s;
}

// Yalnızca bulutta duran dosya: okumak indirirdi
bool elsewhere(const fs::path& p)
{
#ifdef _WIN32
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & (FILE_ATTRIBUTE_OFFLINE | 0x00040000 /* RECALL_ON_OPEN */ | 0x00400000 /* RECALL_ON_DATA_ACCESS */));
#else
    (void)p;
    return false;
#endif
}

void scanInto(Scan& s, const fs::path& at, const std::string& path, int depth)
{
    std::error_code e;
    fs::directory_iterator it(longPath(at), e);
    std::vector<fs::path> inside;
    for (; !e && it != fs::directory_iterator(); it.increment(e))
        inside.push_back(it->path().filename());
    if (e) { // yarısı okunmuş bir klasörde eksikler silinmiş sanılmamalı
        if (path.empty())
            s.ok = false;
        else
            s.unknown.push_back(path);
        return;
    }
    for (const fs::path& name : inside) {
        const std::string own = utf8(name);
        if (own.empty()) { // adı yazılamıyor: neyin eksik olduğunu karşıya söyleyemeyiz
            s.unknown.push_back(path);
            continue;
        }
        if (ignored(own))
            continue;
        const std::string child = join(path, own);
        const fs::path real = longPath(at / name);
        std::error_code f;
        const fs::file_status st = fs::symlink_status(real, f);
        const bool file = st.type() == fs::file_type::regular, dir = st.type() == fs::file_type::directory;
        if (st.type() == fs::file_type::not_found)
            continue; // bu arada silindi
        Node n;
        n.dir = dir;
        if (!f && file)
            n.size = fs::file_size(real, f);
        if (!f && (file || dir))
            n.changed = millis(fs::last_write_time(real, f));
        if (f || (!file && !dir) || !safePath(child) || depth >= kDeep || s.tree.size() >= kMost || (file && elsewhere(real))) {
            s.unknown.push_back(child);
            continue;
        }
        s.tree[child] = n;
        if (dir)
            scanInto(s, at / name, child, depth + 1);
    }
}

} // namespace

bool same(const Node& a, const Node& b) { return a.dir == b.dir && (a.dir || (a.size == b.size && sameTime(a.changed, b.changed))); }
bool sameText(const std::string& a, const std::string& b) { return a == b || folded(a) == folded(b); }
bool under(const std::string& path, const std::string& folder)
{
    return folder.empty() || path == folder || (path.size() > folder.size() && path[folder.size()] == '/' && path.compare(0, folder.size(), folder) == 0);
}

bool ignored(const std::string& name)
{
    const std::string n = folded(name);
    const auto starts = [&](const char* s) { return n.rfind(s, 0) == 0; };
    const auto ends = [&](const std::string& s) { return n.size() > s.size() && n.compare(n.size() - s.size(), s.size(), s) == 0; };
    return starts(".GARDI-") || starts("~$") || starts(".~LOCK.") || n == "DESKTOP.INI" || n == "THUMBS.DB" || n == ".DS_STORE" || n == "$RECYCLE.BIN" || n == "SYSTEM VOLUME INFORMATION"
        || ends(".TMP") || ends(".CRDOWNLOAD") || ends(".PART") || ends(".PARTIAL");
}

Scan scanTree(const fs::path& root)
{
    Scan s;
    std::error_code e;
    s.ok = !root.empty() && fs::is_directory(longPath(root), e) && !e;
    if (s.ok)
        scanInto(s, root, {}, 0);
    if (s.tree.size() >= kMost) // eksik liste silinmiş sanılmasın
        s.ok = false;
    return s;
}

std::optional<Key> hashFile(const fs::path& p)
{
    const File f(p, false);
    if (!f)
        return std::nullopt;
    Hash h;
    Bytes chunk(256 * 1024);
    for (size_t n; (n = std::fread(chunk.data(), 1, chunk.size(), f.f)) > 0;)
        h.add(chunk.data(), n);
    if (std::ferror(f.f))
        return std::nullopt;
    return h.done();
}

// ---------------------------------------------------------------- karar

Plan planSync(const Base& base, const Scan& mine, const Scan& theirs, Flow flow, const std::set<std::string>& equal, const std::set<std::string>& asked)
{
    Plan plan;
    std::vector<std::string> blind = mine.unknown;
    blind.insert(blind.end(), theirs.unknown.begin(), theirs.unknown.end());

    const auto find = [](const Tree& t, const std::string& p) -> const Node* {
        const auto it = t.find(p);
        return it == t.end() ? nullptr : &it->second;
    };
    std::set<std::string> paths;
    for (const auto& [p, n] : mine.tree)
        paths.insert(p);
    for (const auto& [p, n] : theirs.tree)
        paths.insert(p);
    for (const auto& [p, n] : base)
        paths.insert(p);

    // Yalnızca büyük küçük harfi farklı iki ad Windows'ta aynı dosyadır: hangisinin kalacağına karar verilemez
    std::map<std::string, std::string> byText;
    for (const auto& [p, n] : theirs.tree)
        byText[folded(p)] = p;
    for (const auto& [p, n] : mine.tree)
        if (const auto it = byText.find(folded(p)); it != byText.end() && it->second != p && !find(theirs.tree, p) && !find(mine.tree, it->second) && !base.count(p) && !base.count(it->second)) {
            blind.push_back(p);
            blind.push_back(it->second);
            plan.conflicts.push_back(p);
        }

    const bool toThem = flow != Flow::ToMe, toMe = flow != Flow::ToThem;
    std::vector<Step> removes[2], dirsOut[2], dirsIn[2], puts[2]; // 0: burada, 1: orada
    const auto put = [&](int side, Step::Do what, const std::string& p, const Node* old) {
        puts[side].push_back({what, p, old ? std::optional<Node>(*old) : std::nullopt});
        (side ? plan.give : plan.bring).push_back(p);
        plan.replaces += old != nullptr;
    };
    const auto remove = [&](int side, const std::string& p, const Node& old) {
        removes[side].push_back({Step::Remove, p, old});
        ++plan.removes;
    };

    // Klasörün kendisi hep "aynı" görünür: içinde yeni ya da değişmiş bir şey varsa yer açmak için silinemez
    const auto touchedInside = [&](const Tree& t, const std::string& folder, bool ours) {
        for (auto it = t.upper_bound(folder + '/'); it != t.end() && under(it->first, folder); ++it) {
            const auto s = base.find(it->first);
            if (s == base.end() || !same(it->second, ours ? s->second.mine : s->second.theirs))
                return true;
        }
        return std::any_of(blind.begin(), blind.end(), [&](const std::string& u) { return under(u, folder); });
    };

    for (const std::string& p : paths) {
        const auto known = base.find(p);
        const Known* s = known == base.end() ? nullptr : &known->second;
        if (std::any_of(blind.begin(), blind.end(), [&](const std::string& u) { return under(p, u); })) {
            if (s)
                plan.settled[p] = *s;
            continue;
        }
        const Node *a = find(mine.tree, p), *b = find(theirs.tree, p);
        const bool changedA = s ? !a || !same(*a, s->mine) : a != nullptr, changedB = s ? !b || !same(*b, s->theirs) : b != nullptr;
        const auto keepBase = [&] {
            if (s)
                plan.settled[p] = *s;
        };
        if (!a && !b)
            continue; // iki yanda da silinmiş

        if (a && b && a->dir != b->dir) { // biri klasör olmuş: değişmemiş olan yer açar
            if (!changedB && toThem && s && !(b->dir && touchedInside(theirs.tree, p, false))) {
                if (b->dir)
                    dirsOut[1].push_back({Step::RemoveDir, p, *b}), put(1, Step::Put, p, nullptr);
                else
                    remove(1, p, *b), dirsIn[1].push_back({Step::MakeDir, p, {}});
            } else if (!changedA && toMe && s && !(a->dir && touchedInside(mine.tree, p, true))) {
                if (a->dir)
                    dirsOut[0].push_back({Step::RemoveDir, p, *a}), put(0, Step::Put, p, nullptr);
                else
                    remove(0, p, *a), dirsIn[0].push_back({Step::MakeDir, p, {}});
            } else { // ikisi de değişmiş: dosya (tek yönlüyse hedefteki) çakışma adıyla kenara çekilir
                const int side = flow == Flow::Both ? (a->dir ? 1 : 0) : flow == Flow::ToThem ? 1 : 0;
                const Node& there = side ? *b : *a;
                removes[side].push_back({Step::Aside, p, there});
                if (there.dir)
                    put(side, Step::Put, p, nullptr);
                else
                    dirsIn[side].push_back({Step::MakeDir, p, {}});
                plan.conflicts.push_back(p);
            }
            continue;
        }

        if ((a ? a : b)->dir) {
            if (a && b) {
                plan.settled[p] = {*a, *b};
            } else if (a) { // orada yok: ya silindi ya da hiç olmadı
                if (s && toMe && s->theirs.dir)
                    dirsOut[0].push_back({Step::RemoveDir, p, *a});
                else if (toThem)
                    dirsIn[1].push_back({Step::MakeDir, p, {}});
            } else {
                if (s && toThem && s->mine.dir)
                    dirsOut[1].push_back({Step::RemoveDir, p, *b});
                else if (toMe)
                    dirsIn[0].push_back({Step::MakeDir, p, {}});
            }
            continue;
        }

        if (a && b) {
            if (!changedA && !changedB) {
                plan.settled[p] = *s;
            } else if (same(*a, *b) || equal.count(p)) {
                plan.settled[p] = {*a, *b};
            } else if (a->size == b->size && !asked.count(p)) {
                plan.compare.push_back(p);
                keepBase();
            } else if (!changedB) {
                toThem ? put(1, Step::Put, p, b) : void();
                keepBase();
            } else if (!changedA) {
                toMe ? put(0, Step::Put, p, a) : void();
                keepBase();
            } else { // ikisi de değişmiş (ya da ilk karşılaşma): yenisi adını korur, öbürü yanında kalır
                const bool keepMine = flow == Flow::ToThem || (flow == Flow::Both && a->changed >= b->changed);
                put(keepMine ? 1 : 0, Step::PutKeep, p, keepMine ? b : a);
                --plan.replaces; // hiçbir şeyin yerine geçmiyor
                plan.conflicts.push_back(p);
                keepBase();
            }
        } else if (a) {
            const bool gone = s && !s->theirs.dir; // orada silindi
            if (gone && !changedA && toMe)
                remove(0, p, *a);
            else if (toThem)
                put(1, Step::Put, p, nullptr);
        } else {
            const bool gone = s && !s->mine.dir;
            if (gone && !changedB && toThem)
                remove(1, p, *b);
            else if (toMe)
                put(0, Step::Put, p, nullptr);
        }
    }

    for (int side = 0; side < 2; ++side) {
        // Konacak dosyanın klasörleri: orada silinmiş ama burada içinde yeni bir şey olan klasör geri gelir
        const Tree& tree = side ? theirs.tree : mine.tree;
        std::set<std::string> made;
        // İçinde kalacak bir şey olan klasör silinmez: yalnızca orada bulunan bir dosya, yeni bir şey, okunamayan bir yer
        std::set<std::string> going;
        for (const auto* part : {&removes[side], &dirsOut[side]})
            for (const Step& x : *part)
                if (x.what != Step::Aside)
                    going.insert(x.path);
        std::set<std::string> stays;
        const auto stay = [&](const std::string& p) {
            for (std::string up = parentOf(p); !up.empty() && stays.insert(up).second; up = parentOf(up)) { }
        };
        for (const auto& [p, node] : tree)
            if (!going.count(p))
                stay(p);
        for (const std::string& p : blind)
            stay(p);
        dirsOut[side].erase(std::remove_if(dirsOut[side].begin(), dirsOut[side].end(), [&](const Step& x) { return stays.count(x.path) > 0; }), dirsOut[side].end());

        std::vector<std::string> comes;
        for (const auto* part : {&dirsIn[side], &puts[side]})
            for (const Step& x : *part)
                comes.push_back(x.path);
        for (const Step& d : dirsIn[side])
            made.insert(d.path);
        for (const std::string& x : comes)
            for (std::string up = parentOf(x); !up.empty(); up = parentOf(up))
                if (!find(tree, up) && made.insert(up).second)
                    dirsIn[side].push_back({Step::MakeDir, up, {}});
        std::sort(dirsIn[side].begin(), dirsIn[side].end(), [](const Step& x, const Step& y) { return x.path < y.path; });
        std::sort(dirsOut[side].begin(), dirsOut[side].end(), [](const Step& x, const Step& y) { return x.path > y.path; });
        std::vector<Step>& to = side ? plan.theirs : plan.mine;
        for (auto* part : {&removes[side], &dirsOut[side], &dirsIn[side], &puts[side]})
            to.insert(to.end(), part->begin(), part->end());
    }
    return plan;
}

bool drastic(const Plan& plan, const Base& base)
{
    const int files = int(std::count_if(base.begin(), base.end(), [](const auto& b) { return !b.second.mine.dir; }));
    const int n = plan.removes;
    return n >= 50 || (n >= 5 && n * 3 >= files) || (n >= 2 && n >= files);
}

// ---------------------------------------------------------------- yapma

Keeper::Keeper(fs::path root, std::string otherName)
    : m_root(std::move(root))
    , m_name(std::move(otherName))
{
    for (char& c : m_name)
        if (uint8_t(c) < 0x20 || std::strchr("<>:\"/|?*\\", c))
            c = '-';
}

std::optional<Node> Keeper::look(const std::string& path) const
{
    std::error_code e;
    const fs::path p = longPath(m_root / pathOf(path));
    const fs::file_status s = fs::symlink_status(p, e);
    if (s.type() == fs::file_type::not_found)
        return std::nullopt;
    Node n;
    n.dir = s.type() == fs::file_type::directory;
    if (!e && s.type() == fs::file_type::regular) {
        n.size = fs::file_size(p, e);
        n.changed = millis(fs::last_write_time(p, e));
    } else if (!n.dir) {
        n.changed = INT64_MIN; // bağ ya da okunamıyor: hiçbir beklentiye uymaz
    }
    if (e)
        n.changed = INT64_MIN;
    return n;
}

bool Keeper::parentsAreReal(const std::string& path) const
{
    for (std::string up = parentOf(path); !up.empty(); up = parentOf(up)) {
        std::error_code e;
        if (fs::symlink_status(longPath(m_root / pathOf(up)), e).type() != fs::file_type::directory)
            return false;
    }
    return true;
}

std::optional<fs::path> Keeper::aside(const std::string& path, bool dir)
{
    const std::string name = nameOf(path);
    size_t dot = dir ? std::string::npos : name.rfind('.');
    if (dot == std::string::npos || dot == 0)
        dot = name.size();
    const std::string other = name.substr(0, dot) + " (çakışma, " + m_name + ")" + name.substr(dot);
    const fs::path target = m_root / pathOf(path);
    std::error_code e;
    for (int n = 1; n < 1000; ++n) {
        const fs::path at = target.parent_path() / pathOf(numbered(other, n, dir));
        if (moveTo(target, at))
            return at;
        if (fs::symlink_status(longPath(at), e).type() == fs::file_type::not_found)
            return std::nullopt; // dolu ad değil: dosya kullanılıyor
    }
    return std::nullopt;
}

std::optional<fs::path> Keeper::keepOld(const std::string& path)
{
    const fs::path vault = m_root / kOldFolder;
    std::error_code e;
    if (fs::create_directory(longPath(vault), e))
        hide(vault);
    if (fs::symlink_status(longPath(vault), e).type() != fs::file_type::directory)
        return std::nullopt;
    // O gün aynı yerde bir dosya saklanmışsa ("b.txt") içine girilemez ("b.txt/yeni"): yanına ikinci bir gün klasörü
    for (int day = 1; day < 100; ++day) {
        const fs::path to = vault / pathOf(numbered(today(), day, true)) / pathOf(parentOf(path));
        fs::create_directories(longPath(to), e);
        if (fs::symlink_status(longPath(to), e).type() != fs::file_type::directory)
            continue;
        const std::string name = nameOf(path);
        for (int n = 1; n < 10000; ++n) {
            const fs::path at = to / pathOf(numbered(name, n, false));
            if (moveTo(m_root / pathOf(path), at))
                return at;
            if (fs::symlink_status(longPath(at), e).type() == fs::file_type::not_found)
                return std::nullopt; // dolu ad değil: dosya kullanılıyor
        }
    }
    return std::nullopt;
}

Keeper::Result Keeper::apply(const Step& step, const fs::path& source)
{
    std::error_code e;
    if (!safePath(step.path) || ignored(nameOf(step.path)) || !parentsAreReal(step.path))
        return {};
    const fs::path target = m_root / pathOf(step.path);
    const auto now = look(step.path);
    if (step.what == Step::MakeDir) {
        if (!now)
            fs::create_directory(longPath(target), e);
        const auto after = look(step.path);
        return {after && after->dir, after};
    }
    if (step.what == Step::RemoveDir) {
        if (!now)
            return {true, std::nullopt};
        if (!now->dir)
            return {};
        // Boşsa gider; içinde yalnızca görmezden gelinenler (desktop.ini) varsa onlarla birlikte saklanır
        bool empty = true, junk = true;
        fs::directory_iterator it(longPath(target), e);
        for (; !e && it != fs::directory_iterator(); it.increment(e)) {
            empty = false;
            junk = junk && ignored(utf8(it->path().filename()));
        }
        if (e || !junk)
            return {false, now};
        const bool ok = empty ? fs::remove(longPath(target), e) && !e : keepOld(step.path).has_value();
        return {ok, look(step.path)};
    }
    if (now.has_value() != step.expected.has_value() || (now && !same(*now, *step.expected)))
        return {}; // bu arada değişmiş: dokunma, bir sonraki turda yeniden bakılır
    if (step.what == Step::Aside)
        return {now && aside(step.path, now->dir), look(step.path)};
    if (step.what == Step::Remove) {
        if (!now || now->dir || !keepOld(step.path))
            return {};
        return {true, std::nullopt};
    }
    if (now && now->dir)
        return {};
    if (fs::symlink_status(longPath(source), e).type() != fs::file_type::regular)
        return {}; // gelmemiş
    std::optional<fs::path> old;
    if (now && step.what == Step::PutKeep) {
        old = aside(step.path, false);
    } else if (now) {
        old = keepOld(step.path);
    }
    if (now && !old)
        return {};
    if (!moveTo(source, target)) {
        if (old)
            moveTo(*old, target); // eski yerine döner
        return {};
    }
    return {true, look(step.path)};
}

void Keeper::sweep(const fs::path& root, int days)
{
    const std::string limit = today(days);
    std::error_code e;
    const fs::path vault = longPath(root / kOldFolder);
    if (fs::symlink_status(vault, e).type() != fs::file_type::directory)
        return;
    std::vector<fs::path> old;
    for (fs::directory_iterator it(vault, e); !e && it != fs::directory_iterator(); it.increment(e)) {
        std::string name = utf8(it->path().filename());
        if (name.size() > 12 && name.compare(10, 2, " (") == 0 && name.back() == ')')
            name.resize(10);
        if (name.size() == 10 && name[4] == '-' && name[7] == '-' && name.find_first_not_of("0123456789-") == std::string::npos && name < limit)
            old.push_back(it->path());
    }
    for (const fs::path& p : old)
        fs::remove_all(p, e);
}

Base conclude(const Base& base, const Plan& plan, const Scan& mine, const Scan& theirs, const std::vector<Keeper::Result>& here, const std::vector<Keeper::Result>& there)
{
    Base next = plan.settled;
    const auto close = [&](const std::vector<Step>& steps, const std::vector<Keeper::Result>& results, const Tree& source, bool ours) {
        for (size_t i = 0; i < steps.size(); ++i) {
            const Step& s = steps[i];
            const Keeper::Result r = i < results.size() ? results[i] : Keeper::Result{};
            const bool goes = s.what == Step::Remove || s.what == Step::RemoveDir || s.what == Step::Aside;
            if (!r.ok) {
                if (const auto old = base.find(s.path); old != base.end() && !next.count(s.path))
                    next[s.path] = old->second;
            } else if (goes) {
                next.erase(s.path);
            } else if (r.now) {
                const auto from = source.find(s.path);
                const Node other = s.what == Step::MakeDir ? *r.now : from == source.end() ? Node{} : from->second;
                next[s.path] = ours ? Known{*r.now, other} : Known{other, *r.now};
            }
        }
    };
    close(plan.mine, here, theirs.tree, true);
    close(plan.theirs, there, mine.tree, false);
    return next;
}

} // namespace gardi
