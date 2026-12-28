#include "Cpace.h"

#include "monocypher-ed25519.h"
#include "monocypher.h"

namespace gardi {
namespace {

constexpr size_t kBlock = 128; // SHA-512'nin girdi bloğu

void add(Bytes& out, const uint8_t* p, size_t n) // prepend_len: uzunluğu LEB128
{
    size_t len = n;
    do {
        out.push_back(uint8_t((len & 0x7f) | (len > 0x7f ? 0x80 : 0)));
        len >>= 7;
    } while (len);
    out.insert(out.end(), p, p + n);
}
template <typename C>
void add(Bytes& out, const C& c) { add(out, c.data(), c.size()); }

// Monocypher sayının 254 bitine bakar ve alanın yarısından küçük olmasını bekler; bizimki 255 bitlik herhangi bir sayı.
// Elligator2 u ile p-u'yu aynı noktaya götürür: p'ye göre indirgenir, büyükse öbürü alınır. İşlem süresi koda bağlı değildir.
Key representative(const uint8_t hash[32])
{
    uint16_t limb[16];
    static const uint16_t p[16] = {0xffed, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0x7fff};
    for (int i = 0; i < 16; ++i)
        limb[i] = uint16_t(hash[2 * i] | hash[2 * i + 1] << 8);
    limb[15] &= 0x7fff;
    const auto subtract = [](const uint16_t* a, const uint16_t* b, uint16_t* out) { // borç kaldıysa 1
        uint32_t borrow = 0;
        for (int i = 0; i < 16; ++i) {
            const uint32_t d = uint32_t(a[i]) - b[i] - borrow;
            out[i] = uint16_t(d);
            borrow = (d >> 16) & 1;
        }
        return borrow;
    };
    const auto choose = [](uint16_t* a, const uint16_t* b, uint32_t takeB) {
        const uint16_t mask = uint16_t(0u - takeB);
        for (int i = 0; i < 16; ++i)
            a[i] = uint16_t((a[i] & ~mask) | (b[i] & mask));
    };
    uint16_t other[16];
    choose(limb, other, 1 - subtract(limb, p, other)); // u >= p ise u-p
    subtract(p, limb, other);
    uint16_t scratch[16];
    choose(limb, other, subtract(other, limb, scratch)); // p-u < u ise p-u
    Key out;
    for (int i = 0; i < 16; ++i) {
        out[size_t(2 * i)] = uint8_t(limb[i]);
        out[size_t(2 * i + 1)] = uint8_t(limb[i] >> 8);
    }
    wipe(limb, sizeof limb);
    wipe(other, sizeof other);
    wipe(scratch, sizeof scratch);
    return out;
}

} // namespace

Key Cpace::generator(const Bytes& code, const Bytes& context, const Bytes& sid)
{
    const Bytes dsi = bytesOf("CPace255");
    Bytes text, padded;
    add(padded, code);
    const size_t used = padded.size() + 1 + dsi.size();
    add(text, dsi);
    append(text, padded);
    add(text, Bytes(used + 1 < kBlock ? kBlock - used - 1 : 0, 0));
    add(text, context);
    add(text, sid);
    uint8_t hash[64];
    crypto_sha512(hash, text.data(), text.size());
    Key r = representative(hash), g;
    crypto_elligator_map(g.data(), r.data());
    wipe(hash, sizeof hash);
    wipe(r.data(), r.size());
    wipe(text.data(), text.size());
    wipe(padded.data(), padded.size());
    return g;
}

Cpace::Cpace(const Bytes& code, const Bytes& context, const Bytes& sid)
    : Cpace(code, context, sid, randomArray<32>())
{
}

Cpace::Cpace(const Bytes& code, const Bytes& context, const Bytes& sid, const Key& scalar)
    : m_sid(sid)
    , m_scalar(scalar)
{
    Key g = generator(code, context, sid);
    crypto_x25519(m_share.data(), m_scalar.data(), g.data());
    wipe(g.data(), g.size());
}

Cpace::~Cpace() { wipe(m_scalar.data(), m_scalar.size()); }

std::optional<Bytes> Cpace::finish(bool initiator, const Key& theirs, const Bytes& mine, const Bytes& their) const
{
    auto shared = x25519(m_scalar, theirs);
    if (!shared)
        return std::nullopt;
    Bytes text;
    add(text, bytesOf("CPace255_ISK"));
    add(text, m_sid);
    add(text, *shared);
    add(text, initiator ? m_share : theirs);
    add(text, initiator ? mine : their);
    add(text, initiator ? theirs : m_share);
    add(text, initiator ? their : mine);
    Bytes out(64);
    crypto_sha512(out.data(), text.data(), text.size());
    wipe(shared->data(), shared->size());
    wipe(text.data(), text.size());
    return out;
}

} // namespace gardi
