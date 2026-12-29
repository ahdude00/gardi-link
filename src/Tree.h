#pragma once

#include "Files.h"

#include <set>

// Klasör eşitlemenin ağa çıkmayan yanı: klasöre bakma, ne yapılacağına karar verme, bir klasörde güvenle değiştirme.
//
// Kural: hiçbir içerik kaybolmaz. Üstüne yazılan ve silinen, klasörün içindeki gizli .gardi-eski'ye taşınır ve otuz gün durur;
// iki yanda da değişmiş dosyanın ikisi de kalır; beklenenden farklı bulunan dosyaya dokunulmaz, bir sonraki turda yeniden bakılır.
namespace gardi {

struct Node {
    bool dir = false;
    uint64_t size = 0;
    int64_t changed = 0; // ms
};
bool same(const Node& a, const Node& b); // klasörde yalnızca türüne bakar
using Tree = std::map<std::string, Node>; // '/' ile ayrılmış yol; klasör kendi içindekilerden önce gelir

struct Scan {
    bool ok = false;                  // klasörün kendisi okunabildi; değilse boş sayılmamalı
    Tree tree;
    std::vector<std::string> unknown; // okunamayan, bağ olan, adı gidemeyen: altındakiler dahil hiç dokunulmaz
};
Scan scanTree(const fs::path& root);
bool ignored(const std::string& name); // geçici ve sisteme ait adlar: hiç görülmemiş sayılır
bool under(const std::string& path, const std::string& folder); // kendisi ya da içi
bool sameText(const std::string& a, const std::string& b);       // Windows'un aynı saydığı adlar: "A.txt", "a.txt"

enum class Flow : uint8_t { Both = 0, ToThem = 1, ToMe = 2 };

// Son eşitlemede iki yandaki hâl. Saatleri ayrı ayrı tutulur: dosya sistemleri zamanı farklı yuvarlar.
struct Known {
    Node mine, theirs;
};
using Base = std::map<std::string, Known>;

struct Step {
    enum Do : uint8_t {
        Put = 0,    // gelen dosyayı koy; varsa eskisini sakla
        PutKeep = 1, // koy, ama buradakini "çakışma" adıyla yanında bırak
        Remove = 2, // sakla
        MakeDir = 3,
        RemoveDir = 4, // yalnızca boşsa
        Aside = 5,     // buradakini "çakışma" adıyla kenara çek: öbür yanda aynı adda klasör var
    } what = Put;
    std::string path;
    std::optional<Node> expected; // şu an orada olması gereken; boş: hiçbir şey olmamalı
};
struct Plan {
    std::vector<Step> mine, theirs;            // o yanda yapılacaklar, sırasıyla
    std::vector<std::string> bring, give;       // önce getirilecek, götürülecek dosyalar
    std::vector<std::string> compare;           // boyu aynı, saati farklı: içeriğine bakılmadan karar verilmez
    Base settled;                               // şimdiden aynı olanlar (klasörler dahil); silinmiş olanlar bunda yoktur
    std::vector<std::string> conflicts;
    int removes = 0, replaces = 0;              // silinecek ve üstüne yazılacak dosya
    bool empty() const { return mine.empty() && theirs.empty(); }
};
// equal: compare'dekilerden içeriği aynı çıkanlar; asked: içeriğine bakılmış olanlar
Plan planSync(const Base& base, const Scan& mine, const Scan& theirs, Flow flow, const std::set<std::string>& equal = {}, const std::set<std::string>& asked = {});
// Beklenmedik ölçüde çok silme: kullanıcıya sorulmalı
bool drastic(const Plan& plan, const Base& base);

constexpr char kOldFolder[] = ".gardi-eski";

// Bir klasörde değişiklik yapan; dışına çıkmaz, bağ olan bir klasörün içine yazmaz
class Keeper {
public:
    Keeper(fs::path root, std::string otherName); // otherName: çakışan dosyanın adında görünür: buradaki kimin sürümü
    struct Result {
        bool ok = false;         // değilse hiçbir şey değişmedi: beklenen bulunamadı, dosya kullanılıyor…
        std::optional<Node> now; // o yoldaki yeni hâl; silindiyse boş
    };
    Result apply(const Step& step, const fs::path& source = {}); // source: Put için, aynı diskteki hazır dosya
    std::optional<Node> look(const std::string& path) const; // şu anki hâli; yoksa boş
    static void sweep(const fs::path& root, int days = 30);  // eskiyenleri siler

private:
    bool parentsAreReal(const std::string& path) const;
    std::optional<fs::path> aside(const std::string& path, bool dir);
    std::optional<fs::path> keepOld(const std::string& path); // taşındığı yer
    fs::path m_root;
    std::string m_name;
};

// Yapılanlardan sonra bilinen hâl; olmayanlar eskisi gibi kalır, bir sonraki turda yeniden denenir. Sonuçlar plandaki sırayla.
Base conclude(const Base& base, const Plan& plan, const Scan& mine, const Scan& theirs, const std::vector<Keeper::Result>& here, const std::vector<Keeper::Result>& there);

std::optional<Key> hashFile(const fs::path& p);

} // namespace gardi
