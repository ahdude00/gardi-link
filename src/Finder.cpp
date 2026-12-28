#include "Finder.h"

namespace gardi {
namespace {

constexpr char kMagic[] = "GRDF";
constexpr uint8_t kVersion = 1, kAsk = 1, kAnswer = 2;
constexpr uint8_t kKnown = 1, kOpen = 2;
constexpr size_t kMaxTags = 24;
constexpr size_t kLeast = 256; // soru, hiçbir cevaptan kısa olmaz: başkasına trafik yağdırmak için kullanılamasın
constexpr size_t kMaxName = 128;

Tag mark(const Key& finder, std::string_view what, const Nonce& nonce, uint16_t port = 0)
{
    return tagOf(finder, Writer().raw(reinterpret_cast<const uint8_t*>(what.data()), what.size()).raw(nonce).u16(port).out);
}
Writer head(uint8_t kind, const Nonce& nonce)
{
    Writer w;
    w.raw(reinterpret_cast<const uint8_t*>(kMagic), 4).u8(kVersion).u8(kind).raw(nonce);
    return w;
}
bool isHead(Reader& r, uint8_t kind)
{
    const auto magic = r.fixed<4>();
    return r.ok && std::memcmp(magic.data(), kMagic, 4) == 0 && r.u8() == kVersion && r.u8() == kind;
}

} // namespace

Bytes ask(const Nonce& nonce, bool pairable, const std::vector<Peer>& wanted)
{
    const size_t n = wanted.size() < kMaxTags ? wanted.size() : kMaxTags;
    Writer w = head(kAsk, nonce);
    w.u8(pairable).u8(uint8_t(n));
    for (size_t i = 0; i < n; ++i)
        w.raw(mark(wanted[i].finder, "ariyorum", nonce));
    if (w.out.size() < kLeast)
        w.out.resize(kLeast, 0);
    return w.out;
}

std::optional<Question> readQuestion(const Bytes& data)
{
    Reader r(data);
    if (data.size() < kLeast || !isHead(r, kAsk))
        return std::nullopt;
    Question q;
    q.nonce = r.fixed<16>();
    q.pairable = r.u8() != 0;
    for (size_t n = r.u8(); n > 0 && r.ok; --n)
        q.tags.push_back(r.fixed<16>());
    if (!r.ok || q.tags.size() > kMaxTags)
        return std::nullopt;
    return q;
}

std::vector<Bytes> answer(const Question& q, const Host& host)
{
    std::vector<Bytes> out;
    for (const Peer& p : host.peers) {
        const Tag expected = mark(p.finder, "ariyorum", q.nonce);
        for (const Tag& t : q.tags)
            if (equal(t, expected)) {
                Writer w = head(kAnswer, q.nonce);
                out.push_back(w.u16(host.port).u8(kKnown).raw(mark(p.finder, "buradayim", q.nonce, host.port)).out);
            }
    }
    if (q.pairable && host.open) {
        Writer w = head(kAnswer, q.nonce);
        out.push_back(w.u16(host.port).u8(kOpen).raw(host.instance).text(host.name.substr(0, kMaxName)).out);
    }
    return out;
}

std::optional<Found> readAnswer(const Bytes& data, const Address& from, const Nonce& nonce, const std::vector<Peer>& wanted)
{
    Reader r(data);
    if (!isHead(r, kAnswer) || r.fixed<16>() != nonce)
        return std::nullopt;
    Found f;
    f.at = from;
    f.at.port = r.u16();
    const uint8_t kind = r.u8();
    if (kind == kKnown) {
        const Tag t = r.fixed<16>();
        for (const Peer& p : wanted)
            if (r.ok && equal(t, mark(p.finder, "buradayim", nonce, f.at.port))) {
                f.paired = true;
                f.peer = p.key;
                f.name = p.name;
                return f;
            }
        return std::nullopt;
    }
    f.instance = r.fixed<8>();
    f.name = r.text();
    if (kind != kOpen || !r.ok || f.at.port == 0 || f.name.size() > kMaxName)
        return std::nullopt;
    return f;
}

} // namespace gardi
