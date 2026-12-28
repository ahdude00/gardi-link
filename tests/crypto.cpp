#include "Cpace.h"
#include "Noise.h"
#include "Test.h"

using namespace gardi;

// draft-irtf-cfrg-cpace-21, ek B.1
static void cpace()
{
    const Bytes prs = bytesOf("Password"), ci = unhex("0b415f696e69746961746f720b425f726573706f6e646572"), sid = unhex("7e4b4791d6a8ef019b936c79fb7f2c57");
    CHECK(hex(Cpace::generator(prs, ci, sid)) == "d04bf6d41f6a289632a2e929fa29bebd51092512a7829fdde7d314b62f05a73f");
    const Cpace a(prs, ci, sid, key("21b4f4bd9e64ed355c3eb676a28ebedaf6d8f17bdc365995b319097153044080"));
    const Cpace b(prs, ci, sid, key("848b0779ff415f0af4ea14df9dd1d3c29ac41d836c7808896c4eba19c51ac40a"));
    CHECK(hex(a.share()) == "1d13c89278cdadd826f6d8d7f887701430f8380ddc17611cdd6dc989ce0c9f32");
    CHECK(hex(b.share()) == "248cccf6d5cdc3646f0ad593f9e6cef4e69d4945f8372e623512ecea32185623");
    const Bytes ada = bytesOf("ADa"), adb = bytesOf("ADb");
    const auto ka = a.finish(true, b.share(), ada, adb), kb = b.finish(false, a.share(), adb, ada);
    CHECK(ka && kb && *ka == *kb);
    CHECK(ka && hex(*ka) == "6e19b875f7a561d6b3ca3dbb9ef42ac55de3e717881018204b8922b4d5e53bb2aa82c300bea7b65d2b671da71922ddf6472301b79bc270adfa8bf413285f2263");

    // Düşük dereceli noktalar reddedilir (B.1.10)
    for (const char* low : {"0000000000000000000000000000000000000000000000000000000000000000", "0100000000000000000000000000000000000000000000000000000000000000",
                            "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800",
                            "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157", "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
                            "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"})
        CHECK(!a.finish(true, key(low), ada, adb));
    CHECK(x25519(key("af46e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449aff"), key("daffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"))
          == key("d8e2c776bbacd510d09fd9278b7edcd25fc5ae9adfba3b6e040e8d3b71b21806"));

    // Yanlış kod, başka bağlam ya da başka görüşme: anahtarlar tutmaz
    const auto same = [&](const Bytes& code, const Bytes& context, const Bytes& id) {
        const Cpace x(prs, ci, sid), y(code, context, id);
        return *x.finish(true, y.share(), ada, adb) == *y.finish(false, x.share(), adb, ada);
    };
    for (int i = 0; i < 20; ++i)
        CHECK(same(prs, ci, sid));
    CHECK(!same(bytesOf("Passwore"), ci, sid));
    CHECK(!same(prs, bytesOf("baska"), sid));
    CHECK(!same(prs, ci, bytesOf("baska")));
}

struct Vector {
    const char *psk, *hash;
    std::vector<std::pair<const char*, const char*>> messages;
};

// Bağımsız bir uygulamanın (cacophony) yayımladığı değerler
static void noise(const Vector& v)
{
    std::optional<Key> psk;
    if (v.psk)
        psk = key(v.psk);
    const Bytes prologue = unhex("4a6f686e2047616c74");
    const Key si = key("e61ef9919cde45dd5f82166404bd08e38bceb5dfdfded0a34c8df7ed542214d1"), sr = key("4a3acbfdb163dec651dfa3194dece676d437029c62a408b4c5ea9114246e4893");
    Handshake i(true, si, prologue, psk), r(false, sr, prologue, psk);
    i.fixEphemeral(key("893e28b9dc6ca8d611ab664754b8ceb7bac5117349a4439a6b0569da977c464a"));
    r.fixEphemeral(key("bbdb4cdbd309f1a1f2e1456967fe288cadd6f712d65dc7b7793d5e63da6b375b"));
    for (int m = 0; m < 3; ++m) {
        Handshake &from = m % 2 ? r : i, &to = m % 2 ? i : r;
        CHECK(!to.write({}));
        const auto sealed = from.write(unhex(v.messages[size_t(m)].first));
        CHECK(sealed && hex(*sealed) == v.messages[size_t(m)].second);
        const auto open = to.read(*sealed);
        CHECK(open && hex(*open) == v.messages[size_t(m)].first);
    }
    CHECK(i.finished() && r.finished());
    CHECK(hex(i.hash()) == v.hash && i.hash() == r.hash());
    CHECK(i.peer() == publicKey(sr) && r.peer() == publicKey(si));
    CHECK(i.secretFor("a") == r.secretFor("a") && i.secretFor("a") != i.secretFor("b"));
    Cipher is, ir, rs, rr;
    i.split(is, ir);
    r.split(rs, rr);
    for (size_t m = 3; m < v.messages.size(); ++m) {
        const Bytes plain = unhex(v.messages[m].first);
        Bytes sealed, open;
        (m % 2 ? rs : is).encrypt({}, plain.data(), plain.size(), sealed);
        CHECK(hex(sealed) == v.messages[m].second);
        CHECK((m % 2 ? ir : rr).decrypt({}, sealed.data(), sealed.size(), open) && open == plain);
        CHECK(!(m % 2 ? ir : rr).decrypt({}, sealed.data(), sealed.size(), open)); // yinelenen
    }
}

static void tampering()
{
    const Key a = randomArray<32>(), b = randomArray<32>(), good = randomArray<32>(), bad = randomArray<32>();
    for (int broken = 0; broken < 3; ++broken) { // her mesajın son baytı bozulur; ilki şifresizdir, bir sonrakinde anlaşılır
        Handshake i(true, a, {}), r(false, b, {});
        bool ok = true;
        for (int m = 0; m < 3 && ok; ++m) {
            auto sealed = (m % 2 ? r : i).write({1, 2, 3});
            ok = sealed.has_value();
            if (ok && m == broken)
                sealed->back() ^= 1;
            ok = ok && (m % 2 ? i : r).read(*sealed);
        }
        CHECK(!ok);
    }
    Handshake i(true, a, {}, good), r(false, b, {}, bad);
    CHECK(r.read(*i.write({})));
    CHECK(i.read(*r.write({})));
    CHECK(!r.read(*i.write({}))); // kod anahtarı üçüncü mesajda devreye girer: tutmuyor
    Handshake p(true, a, bytesOf("bir")), q(false, b, bytesOf("iki"));
    CHECK(q.read(*p.write({})));
    CHECK(!p.read(*q.write({}))); // başlangıçları farklı
    CHECK(!p.write({}));          // bozulan sürdürülemez
}

int main()
{
    cpace();
    noise({nullptr,
           "8cf47d7b3cb5804c0109d48e8bcdbee2cbb65687d8ea2c92994ca361fb86151ad93627b98936cbb32de56e8abb21def3925011ac3e35db9cbeea73ab9a4392c2",
           {{"4c756477696720766f6e204d69736573",
             "ca35def5ae56cec33dc2036731ab14896bc4c75dbb07a61f879f8e3afa4c79444c756477696720766f6e204d69736573"},
            {"4d757272617920526f746862617264",
             "95ebc60d2b1fa672c1f46a8aa265ef51bfe38e7ccb39ec5be34069f1448088430505b6745ce64a5f33f0e8e3b83f11ce8802bca507f4f2d8b564dbe277e1966116e132faa2dfd70b8b077b9f94b913df5056ae1319469b824a98d54bbaa82c325595587064f978c4b6d104f7596e6f"},
            {"462e20412e20486179656b",
             "99579e1c1ee15e422a57ddd6b16d37087b17558e8369c18991b4b2ca3a824abf904cdcf5458b5431a75af034ca9e9b982de039eaaf156775e2d580cd4e5ebae89c3f8cb2594b556d8a8169"},
            {"4361726c204d656e676572",
             "fc56eea290b3f3a21aac0c70cd5787b5ee99be37d2f4d751329b55"},
            {"4a65616e2d426170746973746520536179",
             "bb31c9da10d5639a4cdb88a12f5c61de41bbc7df09bf75d94f8184fe4157f5c68f"},
            {"457567656e2042f6686d20766f6e2042617765726b",
             "f6199cadb152fb27f82be0a0891ec76a33598ae92a46cab2fb5a8ed5bf48b7f267f8370af7"}}});
    noise({"54686973206973206d7920417573747269616e20706572737065637469766521",
           "46b5997dfa51492ae9be5b611748455e83aebdbc2ea3c47d264ec6dd408cc076e962ff056890c60398fe3e7a430bbe057f34383a84df9ff99391266dcfd638b0",
           {{"4c756477696720766f6e204d69736573",
             "ca35def5ae56cec33dc2036731ab14896bc4c75dbb07a61f879f8e3afa4c79440aa831d1e3bbd16bd7ffda87e9f7b6eeca2510006499a573ac27af3392ed1b69"},
            {"4d757272617920526f746862617264",
             "95ebc60d2b1fa672c1f46a8aa265ef51bfe38e7ccb39ec5be34069f14480884381a78489d56c9e2ac962826f25684980b25244dbfd505b7d903a94d4f4fd84004a1c7fbe94d686bc4c1f67259364f6f2a41cb40bf5198b9b3975be2cdd49d3e065a554e12c477d82029fabc6555bc1"},
            {"462e20412e20486179656b",
             "291dfeff6eff386e29adb0bdbd5a1ae9e09de4449c8695d109adcb63e80e489555792a3e9150eff75d6d45571f824ed231173cb66e31e7da914241f86d0cbb678335ffe768a7445d2f5bc1"},
            {"4361726c204d656e676572",
             "6579dd60eb5e6a8b29dd60004289f5d3c2f69fcdbf683a869f59a8"},
            {"4a65616e2d426170746973746520536179",
             "24715fd39c3c7606e81b26e69e47b54d043d9d87c512f9417bae51ab48ebb17722"},
            {"457567656e2042f6686d20766f6e2042617765726b",
             "e49194a013d873712318643acbf0e3851086326bb168c500a766439ff543a7a1e2deb3215c"}}});
    tampering();
    return finish("crypto");
}
