// Klasör eşitlemenin kararı ve uygulanışı: önce elle seçilmiş durumlar, sonra iki klasörde rastgele değişikliklerle uzun bir
// deneme. Aranan: hiçbir içerik kaybolmaz ve iki yan sonunda aynı olur.
#include "Disk.h"
#include "Test.h"
#include "Tree.h"

#include <fstream>
#include <random>
#include <sstream>

using namespace gardi;

namespace {

int64_t now = 1700000000000; // dosyaların saati; her yazışta ilerler

struct Side {
    fs::path root;
    void write(const std::string& path, const std::string& text, int64_t when = 0)
    {
        const fs::path p = root / pathOf(path);
        fs::create_directories(p.parent_path());
        std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
        fs::last_write_time(p, fileTime(when ? when : now += 1000));
    }
    std::string read(const std::string& path) const
    {
        std::ifstream f(root / pathOf(path), std::ios::binary);
        return f ? std::string(std::istreambuf_iterator<char>(f), {}) : "(yok)";
    }
    void remove(const std::string& path) const { fs::remove_all(root / pathOf(path)); }
    bool has(const std::string& path) const { return fs::exists(root / pathOf(path)); }
};

struct Pair {
    Side a, b;
    Base base;
    Flow flow = Flow::Both;
    fs::path stage;
    Plan last;

    explicit Pair(const fs::path& dir)
        : a{dir / "a"}, b{dir / "b"}, stage(dir / "ara")
    {
        for (const fs::path& p : {a.root, b.root, stage})
            fs::create_directories(p);
    }
    // meddle: bakmakla yapmak arasında kullanıcının araya girmesi
    Plan pass(const std::function<void()>& meddle = {}, const std::function<bool()>& lost = {})
    {
        const Scan mine = scanTree(a.root), theirs = scanTree(b.root);
        CHECK(mine.ok && theirs.ok);
        Plan plan = planSync(base, mine, theirs, flow);
        if (!plan.compare.empty()) {
            std::set<std::string> asked(plan.compare.begin(), plan.compare.end()), equal;
            for (const std::string& p : asked)
                if (hashFile(a.root / pathOf(p)) == hashFile(b.root / pathOf(p)))
                    equal.insert(p);
            plan = planSync(base, mine, theirs, flow, equal, asked);
            CHECK(plan.compare.empty());
        }
        if (meddle)
            meddle();
        int n = 0;
        const auto fetch = [&](const Side& from, const std::vector<std::string>& paths, const char* where) {
            for (const std::string& p : paths) {
                std::error_code e;
                const fs::path to = stage / where / pathOf(p);
                fs::create_directories(to.parent_path(), e);
                if ((lost && lost()) || !fs::is_regular_file(from.root / pathOf(p), e))
                    continue;
                const auto t = fs::last_write_time(from.root / pathOf(p), e);
                fs::copy_file(from.root / pathOf(p), to, e);
                fs::last_write_time(to, t, e);
                ++n;
            }
        };
        fetch(a, plan.give, "b");
        fetch(b, plan.bring, "a");
        const auto apply = [&](const Side& to, const std::vector<Step>& steps, const char* where, const char* other) {
            Keeper k(to.root, other);
            std::vector<Keeper::Result> all;
            for (const Step& s : steps)
                all.push_back(k.apply(s, stage / where / pathOf(s.path)));
            return all;
        };
        const auto here = apply(a, plan.mine, "a", "BU"), there = apply(b, plan.theirs, "b", "LAPTOP");
        base = conclude(base, plan, mine, theirs, here, there);
        fs::remove_all(stage);
        return last = plan;
    }
    int settle() // kaç turda durulur
    {
        for (int i = 1; i < 8; ++i)
            if (pass().empty())
                return i;
        return 99;
    }
};

// Yol -> içerik; klasörler "/" ile biter
std::map<std::string, std::string> all(const Side& s, bool withOld = false)
{
    std::map<std::string, std::string> out;
    for (fs::recursive_directory_iterator it(s.root), end; it != end; ++it) {
        const std::string rel = utf8(it->path().lexically_relative(s.root));
        if (!withOld && rel.rfind(kOldFolder, 0) == 0)
            continue;
        if (it->is_directory())
            out[rel + "/"] = "";
        else
            out[rel] = s.read(rel);
    }
    return out;
}
std::set<std::string> contents(const Pair& p)
{
    std::set<std::string> out;
    for (const Side* s : {&p.a, &p.b})
        for (const auto& [path, text] : all(*s, true))
            if (path.back() != '/')
                out.insert(text);
    return out;
}

// ---------------------------------------------------------------- elle seçilmiş durumlar

void cases(const fs::path& dir)
{
    int n = 0;
    const auto fresh = [&] { return Pair(dir / ("d" + std::to_string(++n))); };
    {
        Pair p = fresh(); // ilk karşılaşma: birleşir, hiçbir şey silinmez
        p.a.write("yalniz a.txt", "1");
        p.a.write("ortak/ayni.txt", "aynı", 5000);
        p.b.write("ortak/ayni.txt", "aynı", 9000); // saati farklı, içeriği aynı
        p.b.write("yalniz b/iki.txt", "2");
        fs::create_directories(p.b.root / "bos klasor");
        CHECK(p.settle() == 2 && p.last.conflicts.empty());
        CHECK(all(p.a) == all(p.b) && all(p.a).size() == 6);
        CHECK(!p.a.has(kOldFolder) && !p.b.has(kOldFolder));

        p.a.write("ortak/ayni.txt", "yeni"); // tek yanda değişti
        p.b.remove("yalniz a.txt");           // tek yanda silindi
        p.b.remove("yalniz b");               // klasörüyle
        p.pass();
        CHECK(p.last.removes == 2 && p.last.replaces == 1);
        CHECK(p.b.read("ortak/ayni.txt") == "yeni" && !p.a.has("yalniz a.txt") && !p.a.has("yalniz b"));
        CHECK(contents(p).count("aynı") && contents(p).count("1") && contents(p).count("2")); // eskiler saklandı
        CHECK(p.pass().empty());

        fs::rename(p.a.root / "ortak", p.a.root / "baska"); // ad değiştirme: sil ve ekle gibi
        CHECK(p.settle() < 4 && all(p.a) == all(p.b) && p.b.read("baska/ayni.txt") == "yeni" && !p.b.has("ortak"));
    }
    {
        Pair p = fresh(); // iki yanda da değişti
        p.a.write("belge.tar.gz", "ilk");
        p.a.write("silinen.txt", "s");
        p.settle();
        p.a.write("belge.tar.gz", "a'nınki", 1800000000000);
        p.b.write("belge.tar.gz", "b'ninki daha yeni", 1800000005000);
        p.a.remove("silinen.txt");
        p.b.write("silinen.txt", "ama orada değişti");
        CHECK(p.settle() == 3);
        CHECK(all(p.a) == all(p.b) && p.a.read("belge.tar.gz") == "b'ninki daha yeni");
        CHECK(p.a.read("belge.tar (çakışma, BU).gz") == "a'nınki");
        CHECK(p.a.read("silinen.txt") == "ama orada değişti"); // değişen, silinene üstün gelir
    }
    {
        Pair p = fresh(); // yalnızca oraya
        p.flow = Flow::ToThem;
        p.a.write("x.txt", "1");
        p.b.write("orada zaten.txt", "kalsın");
        p.settle();
        CHECK(!p.a.has("orada zaten.txt") && p.b.read("x.txt") == "1" && p.b.read("orada zaten.txt") == "kalsın");
        p.b.write("x.txt", "orada oynandı");
        CHECK(p.pass().empty() && p.a.read("x.txt") == "1" && p.b.read("x.txt") == "orada oynandı"); // dokunulmaz
        p.a.write("x.txt", "kaynak da değişti");
        p.settle();
        CHECK(p.b.read("x.txt") == "kaynak da değişti" && p.b.read("x (çakışma, LAPTOP).txt") == "orada oynandı" && all(p.a).size() == 1);
        p.a.remove("x.txt");
        p.settle();
        CHECK(!p.b.has("x.txt") && p.b.has("orada zaten.txt"));
        p.flow = Flow::ToMe; // yön değişince
        p.settle();
        CHECK(p.a.read("orada zaten.txt") == "kalsın");
    }
    {
        Pair p = fresh(); // dosya klasör oldu, klasör dosya oldu
        p.a.write("d", "dosya");
        p.a.write("k/ic.txt", "iç");
        p.settle();
        p.a.remove("d"), p.a.write("d/yeni.txt", "artık klasör");
        p.a.remove("k"), p.a.write("k", "artık dosya");
        CHECK(p.settle() < 4 && all(p.a) == all(p.b) && p.b.read("d/yeni.txt") == "artık klasör" && p.b.read("k") == "artık dosya");
        CHECK(contents(p).count("dosya") && contents(p).count("iç"));
    }
    {
        Pair p = fresh(); // görmezden gelinenler ve boş kalmayan klasör
        p.a.write("k/~$acik.docx", "kilit");
        p.a.write("k/a.txt", "a");
        p.a.write("k/Thumbs.db", "t");
        p.settle();
        CHECK(all(p.b).size() == 2);
        p.b.remove("k");
        p.settle();
        CHECK(!p.a.has("k") && !p.b.has("k") && p.pass().empty() && contents(p).count("a"));
    }
    { // okunamayan ya da bağ olan yerin altı silinmiş sayılmaz
        Scan mine, theirs;
        mine.ok = theirs.ok = true;
        Base base;
        for (const char* path : {"k/1", "k/2", "kk"})
            base[path] = {{false, 1, 1000}, {false, 1, 1000}}, theirs.tree[path] = {false, 1, 1000};
        theirs.tree["k"] = {true, 0, 0};
        mine.unknown = {"k"};
        const Plan plan = planSync(base, mine, theirs, Flow::Both);
        CHECK(plan.theirs.size() == 1 && plan.theirs[0].path == "kk" && plan.mine.empty() && plan.settled.size() == 2);
        CHECK(!scanTree(dir / pathOf("olmayan klasör")).ok);
        // Yalnızca harf boyu farklı iki ayrı dosya: dokunulmaz, söylenir
        Scan x, y;
        x.ok = y.ok = true;
        x.tree["Rapor.txt"] = {false, 1, 1000};
        y.tree["rapor.TXT"] = {false, 2, 2000};
        const Plan clash = planSync({}, x, y, Flow::Both);
        CHECK(clash.empty() && clash.conflicts.size() == 1);
    }
    { // çok silme
        Base base;
        for (int i = 0; i < 30; ++i)
            base["f" + std::to_string(i)] = {};
        Plan plan;
        for (const auto& [removes, asks] : std::map<int, bool>{{0, false}, {1, false}, {4, false}, {9, false}, {10, true}, {30, true}}) {
            plan.removes = removes;
            CHECK(drastic(plan, base) == asks);
        }
        base.clear();
        base["tek"] = {};
        plan.removes = 1;
        CHECK(!drastic(plan, base));
    }
    { // güvenlik: klasörün dışına çıkmaz
        Pair p = fresh();
        Keeper k(p.a.root, "X");
        const fs::path source = dir / "kaynak";
        std::ofstream(source) << "x";
        for (const char* bad : {"../disari.txt", "a/../../disari.txt", "/etc/x", "C:/x", "", ".gardi-eski/x", "a//b"})
            CHECK(!k.apply({Step::Put, bad, {}}, source).ok && !k.apply({Step::MakeDir, bad, {}}).ok);
        CHECK(!k.apply({Step::Put, "yok/x.txt", {}}, source).ok); // klasörü yok
#ifndef _WIN32
        fs::create_directories(dir / "disarisi");
        std::ofstream(dir / "disarisi/degerli.txt") << "d";
        fs::create_directory_symlink(dir / "disarisi", p.a.root / "bag");
        CHECK(!k.apply({Step::Put, "bag/x.txt", {}}, source).ok && !fs::exists(dir / "disarisi/x.txt"));
        CHECK(!k.apply({Step::Remove, "bag/degerli.txt", Node{false, 1, 0}}).ok && fs::exists(dir / "disarisi/degerli.txt"));
        const Scan s = scanTree(p.a.root);
        CHECK(s.ok && s.tree.empty() && s.unknown == std::vector<std::string>{"bag"});
#endif
        CHECK(fs::exists(source));
        // Beklenenden farklıysa dokunmaz
        p.a.write("v.txt", "başka");
        CHECK(!k.apply({Step::Put, "v.txt", {}}, source).ok && !k.apply({Step::Remove, "v.txt", Node{false, 5, 5}}).ok && p.a.read("v.txt") == "başka");
    }
    { // eskiyenler
        Pair p = fresh();
        p.a.write(std::string(kOldFolder) + "/2020-01-05/eski.txt", "e");
        p.a.write(std::string(kOldFolder) + "/2999-01-01/yeni.txt", "y");
        p.a.write(std::string(kOldFolder) + "/notlarim/benim.txt", "b");
        Keeper::sweep(p.a.root);
        CHECK(!p.a.has(".gardi-eski/2020-01-05") && p.a.has(".gardi-eski/2999-01-01/yeni.txt") && p.a.has(".gardi-eski/notlarim/benim.txt"));
    }
}

// ---------------------------------------------------------------- rastgele

void storm(const fs::path& dir, unsigned seed, int rounds)
{
    std::mt19937 rng(seed);
    const auto roll = [&](int n) { return int(rng() % unsigned(n)); };
    Pair p(dir);
    p.flow = Flow(seed % 4 == 3 ? 1 + roll(2) : 0);
    int written = 0;
    const char* names[] = {"a", "b.txt", "c.tar.gz", "ğ ü.docx", "d"};
    const auto path = [&] {
        std::string s = names[roll(5)];
        while (roll(3) == 0)
            s = std::string(names[roll(5)]) + "/" + s;
        return s;
    };
    const auto touch = [&](Side& s) {
        const std::string x = path();
        std::error_code e;
        switch (roll(7)) {
        case 0: fs::remove_all(s.root / pathOf(x), e); break;
        case 1: { // taşı
            const std::string to = path();
            fs::create_directories((s.root / pathOf(to)).parent_path(), e);
            if (!e && !fs::exists(s.root / pathOf(to), e))
                fs::rename(s.root / pathOf(x), s.root / pathOf(to), e);
            break;
        }
        case 2: fs::create_directories(s.root / pathOf(x), e); break;
        case 3: // yalnızca saati değişti
            if (fs::is_regular_file(s.root / pathOf(x), e))
                fs::last_write_time(s.root / pathOf(x), fileTime(now += 1000), e);
            break;
        default: {
            fs::create_directories((s.root / pathOf(x)).parent_path(), e);
            if (e || fs::is_directory(s.root / pathOf(x), e))
                break;
            std::string text = "icerik " + std::to_string(++written);
            if (roll(4)) // çoğu aynı boyda
                text.resize(12, ' ');
            std::ofstream(s.root / pathOf(x), std::ios::binary | std::ios::trunc) << text;
            fs::last_write_time(s.root / pathOf(x), fileTime(now += 1000), e);
        }
        }
    };
    for (int i = 0; i < rounds; ++i) {
        for (int k = roll(6); k >= 0; --k)
            touch(roll(2) ? p.a : p.b);
        std::set<std::string> before;
        const auto mineBefore = all(p.a), theirsBefore = all(p.b);
        const bool rude = roll(3) == 0;
        p.pass(
            [&] {
                if (rude) // kullanıcı tam o sırada değiştiriyor
                    for (int k = roll(4); k >= 0; --k)
                        touch(roll(2) ? p.a : p.b);
                before = contents(p);
            },
            [&] { return rude && roll(5) == 0; }); // bazı dosyalar yolda kalıyor
        const auto after = contents(p);
        for (const std::string& text : before)
            if (!after.count(text)) {
                std::printf("tohum %u tur %d: kayboldu: %s\n", seed, i, text.c_str());
                CHECK(false);
                return;
            }
        if (!rude && p.flow == Flow::ToThem)
            CHECK(all(p.a) == mineBefore);
        if (!rude && p.flow == Flow::ToMe)
            CHECK(all(p.b) == theirsBefore);
        if (roll(4) == 0) { // rahat bırakılınca durulur
            const int took = p.settle();
            const bool even = p.flow != Flow::Both || all(p.a) == all(p.b);
            if (took > 5 || !even) {
                std::printf("tohum %u tur %d: %d turda durulmadı, aynı: %d\n", seed, i, took, int(even));
                for (const auto& [x, t] : all(p.a))
                    std::printf("  a %s = %s\n", x.c_str(), t.c_str());
                for (const auto& [x, t] : all(p.b))
                    std::printf("  b %s = %s\n", x.c_str(), t.c_str());
                for (const auto* side : {&p.last.mine, &p.last.theirs})
                    for (const Step& s : *side)
                        std::printf("  %s %d %s\n", side == &p.last.mine ? "burada" : "orada", int(s.what), s.path.c_str());
                CHECK(false);
                return;
            }
        }
    }
}

} // namespace

int main(int argc, char** argv)
{
    const fs::path dir = fs::temp_directory_path() / ("gardi-tree-" + hex(randomArray<6>()));
    fs::create_directories(dir);
    cases(dir);
    const int seeds = argc > 1 ? std::atoi(argv[1]) : 40;
    const unsigned from = argc > 2 ? unsigned(std::atoi(argv[2])) : 1;
    for (int i = 0; i < seeds && failures() < 5; ++i) {
        storm(dir / ("f" + std::to_string(i)), from + unsigned(i), 60);
        fs::remove_all(dir / ("f" + std::to_string(i)));
    }
    fs::remove_all(dir);
    return finish("tree");
}
