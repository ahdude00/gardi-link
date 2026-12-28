// Ağa çıkmayan parçalar: okuma, adres, yol denetimi, bulucu, kayıt
#include "Files.h"
#include "Finder.h"
#include "Store.h"
#include "Test.h"

#include <fstream>

using namespace gardi;

static void bytes()
{
    const Bytes b = Writer().u8(7).u16(0x1234).u32(0xdeadbeef).u64(1ull << 60).i64(-5).text("ığüşöç").out;
    Reader r(b);
    CHECK(r.u8() == 7 && r.u16() == 0x1234 && r.u32() == 0xdeadbeef && r.u64() == 1ull << 60 && r.i64() == -5 && r.text() == "ığüşöç" && r.ok && r.left() == 0);
    CHECK(r.u8() == 0 && !r.ok);
    for (size_t cut = 0; cut < b.size(); ++cut) { // her yerden kesilmiş: taşmadan, sessizce bozuk
        Reader s(b.data(), cut);
        s.u8(), s.u16(), s.u32(), s.u64(), s.i64(), s.text();
        CHECK(!s.ok);
    }
}

static void addresses()
{
    const auto a = Address::parse("169.254.10.7", 5);
    CHECK(a && a->v4() && a->text() == "169.254.10.7" && a->port == 5);
    const auto b = Address::parse("fe80::1%12", 5);
    CHECK(b && !b->v4() && b->scope == 12 && b->text() == "fe80::1%12");
    for (const char* bad : {"", "1.2.3", "1.2.3.4.5", "fe80::1%", "fe80::1%x", "fe80::1%99999999999", "ornek.com"})
        CHECK(!Address::parse(bad, 1));
}

static void cables()
{
    Adapter a;
    a.wired = a.real = true;
    CHECK(a.cable()); // adresini daha almamış
    a.v4 = {{0xa9feb07a, 16}};
    CHECK(a.cable());
    a.managed = true;
    CHECK(a.cable()); // eski ağından DNS kalmış ama adresi kendinden
    a.v4 = {{0x0a010203, 16}};
    CHECK(!a.cable()); // şirket ağı, dışarı çıkışı olmasa da
    a.managed = false;
    CHECK(a.cable()); // elle verilmiş adres
    a.gateway = true;
    CHECK(!a.cable());
    a.gateway = false;
    a.real = false;
    CHECK(!a.cable()); // VPN
    a.real = true;
    a.wired = false;
    CHECK(!a.cable());
}

static void paths()
{
    for (const char* good : {"a", "a.txt", "Tatil/IMG 1.jpg", "çiğ köfte 🎉.pdf", ".gizli", "a..b", "console", "COM10", "kom/com.txt"})
        CHECK(safePath(good));
    for (const char* bad : {"", "/", "/etc", "a/", "a//b", ".", "..", "../a", "a/../b", "a/..", "a\\b", "C:/a", "a:b", "a.", "a ", ".. ", "a/b ", "a*", "a?", "a\"", "a|", "<a", "a\nb",
                            "CON", "con", "nul.txt", "a/PRN", "com1", "LPT9.tar.gz", "aux .txt", "CONIN$", "\xff", "a\xc3", "\xc0\xaf", "\xed\xa0\x80", "\xf5\x80\x80\x80"})
        CHECK(!safePath(bad));
    CHECK(!safePath(std::string("a\0b", 3)));
    CHECK(!safePath(std::string(256, 'a')) && safePath(std::string(255, 'a')));
    std::string deep = "a";
    for (int i = 0; i < 64; ++i)
        deep += "/a";
    CHECK(!safePath(deep));
}

static Peer someone(const char* name)
{
    Peer p;
    p.key = randomArray<32>();
    p.finder = randomArray<32>();
    p.name = name;
    return p;
}

static void finding()
{
    const Peer a = someone("Laptop"), b = someone("Kasa"), stranger = someone("Yabancı");
    const Nonce nonce = randomArray<16>();
    Host host;
    host.port = 1234;
    host.name = "Laptop";
    host.peers = {a};
    const Address from = Address::v4(0xa9fe0101, 9999);

    const Bytes q = ask(nonce, false, {b, a});
    const auto question = readQuestion(q);
    CHECK(question && !question->pairable && question->tags.size() == 2);
    const auto replies = answer(*question, host);
    CHECK(replies.size() == 1 && replies[0].size() <= q.size());
    const auto f = readAnswer(replies[0], from, nonce, {b, a});
    CHECK(f && f->paired && f->peer == a.key && f->at.port == 1234 && f->at.ip == from.ip);
    CHECK(!readAnswer(replies[0], from, randomArray<16>(), {a})); // başka bir sorunun cevabı
    CHECK(!readAnswer(replies[0], from, nonce, {b}));
    Bytes moved = replies[0]; // araya giren kapıyı değiştirmiş
    moved[22] ^= 1;
    CHECK(!readAnswer(moved, from, nonce, {a}));

    CHECK(answer(*readQuestion(ask(nonce, false, {stranger})), host).empty()); // tanımadığına görünmez
    CHECK(answer(*readQuestion(ask(nonce, true, {})), host).empty());          // eşleşme kapalıyken de
    host.open = true;
    const auto open = answer(*readQuestion(ask(nonce, true, {})), host);
    CHECK(open.size() == 1);
    const auto g = readAnswer(open[0], from, nonce, {});
    CHECK(g && !g->paired && g->name == "Laptop");

    for (size_t n = 0; n < q.size(); ++n)
        CHECK(!readQuestion(Bytes(q.begin(), q.begin() + long(n))));
    for (size_t n = 0; n < open[0].size(); ++n)
        CHECK(!readAnswer(Bytes(open[0].begin(), open[0].begin() + long(n)), from, nonce, {}));
}

static void storing(const fs::path& dir)
{
    const fs::path file = dir / "kimlik";
    const Peer a = someone("Laptop");
    Key own;
    {
        Store s(file);
        CHECK(s.saved() && !s.wasBroken() && s.peers().empty());
        own = s.own();
        CHECK(s.put(a) && s.put(someone("Kasa")));
        Peer renamed = a;
        renamed.name = "Yeni ad";
        CHECK(s.put(renamed) && s.peers().size() == 2);
    }
    {
        Store s(file);
        CHECK(s.saved() && s.own() == own && s.own() == publicKey(s.secret()) && s.peers().size() == 2);
        CHECK(s.find(a.key) && s.find(a.key)->name == "Yeni ad" && s.find(a.key)->finder == a.finder);
        CHECK(s.remove(a.key) && !s.find(a.key) && s.remove(a.key));
    }
    CHECK(Store(file).peers().size() == 1);
    for (int i = 0; i < 2; ++i) { // bozuk dosya silinmez, kenara konur
        std::ofstream(file, std::ios::binary) << "bozuk" << i;
        const Store s(file);
        CHECK(s.wasBroken() && s.saved() && s.peers().empty() && s.own() != own);
    }
    CHECK(fs::exists(dir / "kimlik.bozuk") && fs::exists(dir / "kimlik.bozuk2"));
}

int main()
{
    const fs::path dir = fs::temp_directory_path() / ("gardi-parts-" + hex(randomArray<6>()));
    fs::create_directories(dir);
    bytes();
    addresses();
    cables();
    paths();
    finding();
    storing(dir);
    fs::remove_all(dir);
    return finish("parts");
}
