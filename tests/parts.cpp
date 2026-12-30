// Ağa çıkmayan parçalar: okuma, adres, yol denetimi, bulucu, kayıt
#include "Clip.h"
#include "Files.h"
#include "Finder.h"
#include "Monitor.h"
#include "Reach.h"
#include "Store.h"
#include "Test.h"

#include <cmath>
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

static void reaching()
{
    // Satırlar: yazılan aynen okunur, bozuk olan hiçbir şey yaptırmaz
    for (const char* good : {"gir 1 32768 96", "gir -1 0 144", "m -3 12", "b 1 1", "b 5 0", "t -120 0", "k 65 30 0 1", "cik", "don 65535", "gir -2 9 96", "gir 2 0 96", "ekran 1920 1080 144", "kim 3", "pano", "gir 0 32768 96", "monitor 17 7885 23423", "pencere", "yer 0 0", "yer 1919 1079"}) {
        const auto a = readAct(good);
        CHECK(a && write(*a) == good);
    }
    for (const char* bad : {"", " ", "m", "m 1", "m 1 2 3", "m 1  2", "m a 2", "m 1 2 ", "m 99999 0", "m -", "m - 1", "b 0 1", "b 6 1", "b 1 2", "k 256 1 0 1", "k 1 1 0", "monitor 0 1 1", "yer -1 5", "yer 5", "pencere 1", "monitor 17 1", "gir 3 5 96", "ekran 0 5 96", "ekran 1920 1080", "kim -1", "gir 1 70000 96",
                            "gir 1 5 0", "cik 1", "don -1", "don", "M 1 2", "mm 1 2", "m 0x1 2", "m 99999999999999999999 1"})
        CHECK(!readAct(bad));
    CHECK(write({Act::Move, 1000000, -1000000}) == "m 32767 -32768");

    // Yan yana iki ekran, sağdaki kısa ve aşağıda
    const Desk d({{0, 0, 1920, 1080}, {1920, 400, 3200, 1080}});
    CHECK(d.beyond(1, 1919, 500) == 0 && d.beyond(1, 1925, 500) == 0); // öbür ekrana geçiyor
    CHECK(d.beyond(1, 3205, 500) == 6 && d.beyond(-1, -4, 500) == 4 && d.beyond(-1, 5, 500) == 0);
    CHECK(d.beyond(1, 1930, 100) == 11); // o yükseklikte yanında ekran yok
    CHECK(d.beyond(-1, 1915, 500) == 0);
    CHECK(d.corner(1, 3199, 405) && d.corner(-1, -5, 1075) && !d.corner(1, 3199, 700) && !d.corner(2, 500, 1080) && d.corner(2, 1918, 1081) && d.corner(-2, 5, -3));
    CHECK(d.level(1, {0, 0}) == 0 && d.level(-1, {9, 1079}) == 65535 && d.level(1, {0, -50}) == 0 && d.level(2, {3199, 9}) == 65535);
    for (const int y : {0, 401, 700, 1079}) {
        const Spot in = d.entrance(-1, d.level(-1, {0, y}));
        CHECK(in.x == 0 && in.y == y);
    }
    CHECK(d.entrance(1, 65535).x == 3199);
    CHECK(d.entrance(1, 0).x == 3199 && d.entrance(1, 0).y == 400); // sağdaki ekran orada yok: başladığı yerden
    const Spot n = d.nearest(5000, -20);
    CHECK((n.x == 3199 && n.y == 400));
    const Desk none;
    CHECK(none.beyond(1, 5000, 5) == 0 && none.nearest(3, 4).x == 3 && none.level(1, {0, 5}) >= 0);

    CHECK(d.entrance(0, 5).x == 1600 && d.entrance(0, 5).y == 540); // aynı monitör: ortadan
    // Üst ve alt
    CHECK(d.beyond(-2, 500, -7) == 7 && d.beyond(-2, 2500, 390) == 10 && d.beyond(2, 500, 1085) == 6 && d.beyond(2, 500, 1079) == 0);
    CHECK(d.entrance(-2, 0).x == 0 && d.entrance(-2, 0).y == 0 && d.entrance(2, 65535).x == 3199 && d.entrance(2, 65535).y == 1079);

    // Öbür bilgisayar ikinci ekranın üstünde, biraz sağa kaymış
    const Box up{2000, -680, 3920, 400};
    CHECK(d.cross(-2, 2100, 395, up) && *d.cross(-2, 2100, 395, up) == std::lround(100.0 / 1919 * 65535));
    CHECK(!d.cross(-2, 1950, 395, up));  // orada o yok
    CHECK(!d.cross(-2, 500, -5, up));    // birinci ekranın üstü boş
    CHECK(!d.cross(1, 3205, 500, up));   // sağı da
    CHECK(!d.cross(-2, 2100, 405, up));  // daha içeride
    const Spot b = d.back(-2, *d.cross(-2, 2100, 395, up), up);
    CHECK(b.x == 2100 && b.y == 403);
    const Box low{-1920, 600, 0, 1680}; // solda, aşağı taşıyor
    CHECK(!d.cross(-1, -4, 599, low) && *d.cross(-1, -4, 600, low) == 0);
    CHECK(d.back(-1, 0, low).x == 3 && d.back(-1, 0, low).y == 600);
    CHECK(d.back(-1, 65535, low).y == 1079); // orada bizim ekranımız yok: en yakını

    // Yapışma: hiçbir zaman üst üste binmez, hep bir kenara değer
    const auto same = [](const Box& p, const Box& q) { return p.l == q.l && p.t == q.t && p.r == q.r && p.b == q.b; };
    const Desk one({{0, 0, 1920, 1080}});
    CHECK(same(one.snap({2100, 30, 4020, 1110}), {1920, 0, 3840, 1080}));       // sağ, uçlar hizalandı
    CHECK(same(one.snap({2100, 300, 4020, 1380}), {1920, 300, 3840, 1380}));    // hizaya uzak: olduğu yerde
    CHECK(same(one.snap({300, -900, 1580, -100}), {320, -800, 1600, 0}));       // üst, ortalandı
    CHECK(same(one.snap({900, 5000, 2820, 6080}), {900, 1080, 2820, 2160}));    // alt
    CHECK(same(one.snap({5000, 5000, 6920, 6080}), {1920, 864, 3840, 1944}));   // köşeden: en az bir parmak değer
    for (int x = -4000; x < 5000; x += 370)
        for (int y = -3000; y < 3000; y += 290) {
            const Box k = d.snap({x, y, x + 1536, y + 864});
            CHECK(k.r - k.l == 1536 && k.b - k.t == 864);
            bool touches = false;
            for (const Box& m : {Box{0, 0, 1920, 1080}, Box{1920, 400, 3200, 1080}}) {
                CHECK(!(k.l < m.r && k.r > m.l && k.t < m.b && k.b > m.t));
                touches = touches || ((k.l == m.r || k.r == m.l) && k.t < m.b && k.b > m.t) || ((k.t == m.b || k.b == m.t) && k.l < m.r && k.r > m.l);
            }
            CHECK(touches && same(d.snap(k), k)); // bir daha yapışınca kıpırdamaz
        }

    Push p(40, 80);
    CHECK(!p.add(500, 1000)); // çarpıp durdu
    CHECK(!p.add(5, 2000));   // çok sonra: baştan
    CHECK(!p.add(50, 2050));
    CHECK(p.add(1, 2085));
    CHECK(!p.add(100, 2086)); // geçince sıfırlanır
}

static Bytes picture(int32_t w, int32_t h, uint16_t bits, size_t pixels, uint32_t header = 40, uint32_t how = 0, uint32_t used = 0)
{
    Writer o;
    o.u32(header).u32(uint32_t(w)).u32(uint32_t(h)).u16(1).u16(bits).u32(how).u32(0).u64(0).u32(used).u32(0);
    o.out.resize(header + pixels, 7);
    return o.out;
}

static void clipping()
{
    CHECK(soundDib(picture(3, 2, 24, 24)) && soundDib(picture(3, -2, 24, 24)) && soundDib(picture(2, 2, 32, 16, 124)));
    CHECK(soundDib(picture(2, 2, 32, 16 + 12, 40, 3)) && !soundDib(picture(2, 2, 32, 16, 40, 3))); // maskelerin yeri
    CHECK(soundDib(picture(8, 1, 8, 1024 + 8)) && !soundDib(picture(8, 1, 8, 8)) && soundDib(picture(8, 1, 8, 8 + 8, 40, 0, 2)));
    CHECK(!soundDib(picture(3, 2, 24, 23)) && !soundDib(picture(0, 2, 24, 90)) && !soundDib(picture(-3, 2, 24, 90)) && !soundDib(picture(3, INT32_MIN, 24, 90)));
    CHECK(!soundDib(picture(65535, 65535, 32, 100)) && !soundDib(picture(3, 2, 24, 90, 40, 1)) && !soundDib(picture(3, 2, 7, 90)) && !soundDib(picture(3, 2, 24, 90, 40, 0, 0xffffffff)));
    CHECK(!soundDib({}) && !soundDib(Bytes(39)) && !soundDib(picture(3, 2, 24, 24, 20)));

    const Bytes text{'a', 0, 0x1f, 1}, all = packClip({{ClipPart::Text, text}, {ClipPart::Html, {1, 2, 3}}, {ClipPart::Dib, picture(3, 2, 24, 24)}});
    const auto back = unpackClip(all);
    CHECK(back && back->size() == 3 && (*back)[0].data == text && (*back)[1].kind == ClipPart::Html && (*back)[2].data == picture(3, 2, 24, 24));
    for (size_t cut = 0; cut < all.size(); ++cut) { // yarım kalan ya tümden bozuktur ya da tam bir parçanın sonudur
        const auto some = unpackClip(Bytes(all.begin(), all.begin() + long(cut)));
        CHECK(!some || cut == 9 || cut == 17);
    }
    CHECK(!unpackClip(packClip({{ClipPart::Text, text}, {ClipPart::Text, text}})));
    CHECK(!unpackClip(packClip({{ClipPart::Text, {1, 2, 3}}})));
    CHECK(!unpackClip(packClip({{ClipPart::Png, {1, 2, 3, 4, 5, 6, 7, 8, 9}}})));
    CHECK(!unpackClip(packClip({{ClipPart::Dib, picture(3, 2, 24, 20)}})));
    CHECK(!unpackClip(packClip({{ClipPart::Kind(77), text}})));
    CHECK(unpackClip(packClip({{ClipPart::Kind(77), text}, {ClipPart::Text, text}}))->size() == 1); // tanımadığını atlar
}

static void monitors()
{
    using namespace monitor;
    using V = std::vector<int>;
    CHECK((readInputs("(prot(monitor)type(LCD)model(U2720Q)cmds(01 02 03 07 0C E3 F3)vcp(02 04 05 08 10 12 14(04 05 06 08 09 0B) 16 18 1A 52 60(0F 11 12 ) AA(01 02 04 ) AC DC(00 02))mccs_ver(2.1))") == V{0x0F, 0x11, 0x12}));
    CHECK((readInputs("(vcp(1012146001DC)mswhql(1))") == V{}));
    CHECK((readInputs("(VCP(0204056 0(1112 1b)62))") == V{}));      // bozuk: 6 ile 0 ayrı
    CHECK((readInputs("(vcp(02040560(0F1112)62)") == V{0x0F, 0x11, 0x12})); // boşluksuz
    CHECK((readInputs("vcp(14(60 11) 60(11 11 00 0f") == V{0x11, 0x0F})); // yarım, yinelenen, sıfır
    for (const char* none : {"", "vcp(", "vcp()", "(type(LCD))", "vcp(60)", "vcp(60())", "))((", "vcp(60(zz))"})
        CHECK(readInputs(none).empty());
    CHECK(inputName(0x11) == "HDMI 1" && inputName(0x0F) == "DisplayPort 1" && inputName(77) == "Giriş 77");
    const auto b = readBrand("//?/DISPLAY#GSM5B7F#5&1a2b3c&0&UID4353#{e6f07b5f-ee97-4a90-b076-33f57bf4eaa7}");
    CHECK(b && b->model == 0x5B7F && b->maker == (7 * 32 + 19) * 32 + 13);
    for (const char* bad : {"", "DISPLAY#", "DISPLAY#gsm5B7F#", "DISPLAY#GSM5B7", "DISPLAY#GSMZZZZ#"})
        CHECK(!readBrand(bad));
#ifdef _WIN32
    for (const Info& i : list()) // sunucuda DDC bilen monitör yoktur; yalnızca çökmesin
        std::printf("monitör: %s %s, giriş %d, %zu giriş\n", i.name.c_str(), i.id.c_str(), i.now.value_or(-1), i.inputs.size());
    CHECK(!show("olmayan", 0x11));
#endif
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
    reaching();
    clipping();
    monitors();
    storing(dir);
    fs::remove_all(dir);
    return finish("parts");
}
