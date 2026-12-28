#include "Noise.h"

#include "monocypher.h"

namespace gardi {
namespace {

constexpr size_t kHash = 64, kBlock = 128;

Bytes blake(const Bytes& m)
{
    Bytes h(kHash);
    crypto_blake2b(h.data(), kHash, m.data(), m.size());
    return h;
}

// Noise, BLAKE2b'nin kendi anahtarlı kipini değil HMAC'ı kullanır
Bytes hmac(const Bytes& key, const Bytes& message)
{
    Bytes inner(kBlock, 0x36), outer(kBlock, 0x5c);
    for (size_t i = 0; i < key.size(); ++i) { // anahtar hep 64 bayt ya da daha kısa
        inner[i] ^= key[i];
        outer[i] ^= key[i];
    }
    append(inner, message);
    append(outer, blake(inner));
    Bytes out = blake(outer);
    wipe(inner.data(), inner.size());
    wipe(outer.data(), outer.size());
    return out;
}

void hkdf(const Bytes& ck, const Bytes& input, Bytes* outs[], int n)
{
    Bytes temp = hmac(ck, input), last;
    for (int i = 0; i < n; ++i) {
        last.push_back(uint8_t(i + 1));
        last = hmac(temp, last);
        *outs[i] = last;
    }
    wipe(temp.data(), temp.size());
    wipe(last.data(), last.size());
}

Key first32(const Bytes& b)
{
    Key k;
    std::memcpy(k.data(), b.data(), 32);
    return k;
}

} // namespace

// ---------------------------------------------------------------- Cipher

void Cipher::setKey(const Key& key)
{
    m_key = key;
    m_n = 0;
    m_has = true;
}

std::array<uint8_t, 12> Cipher::nonce() const
{
    std::array<uint8_t, 12> out{};
    for (int i = 0; i < 8; ++i)
        out[size_t(4 + i)] = uint8_t(m_n >> (8 * i));
    return out;
}

void Cipher::encrypt(const Bytes& ad, const uint8_t* plain, size_t n, Bytes& out)
{
    const size_t at = out.size();
    out.resize(at + n + kOverhead);
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, m_key.data(), nonce().data());
    crypto_aead_write(&ctx, out.data() + at, out.data() + at + n, ad.data(), ad.size(), plain, n);
    wipe(&ctx, sizeof ctx);
    ++m_n;
}

bool Cipher::decrypt(const Bytes& ad, const uint8_t* sealed, size_t n, Bytes& out)
{
    if (n < kOverhead)
        return false;
    const size_t at = out.size(), size = n - kOverhead;
    out.resize(at + size);
    crypto_aead_ctx ctx;
    crypto_aead_init_ietf(&ctx, m_key.data(), nonce().data());
    const bool ok = crypto_aead_read(&ctx, out.data() + at, sealed + size, ad.data(), ad.size(), sealed, size) == 0;
    wipe(&ctx, sizeof ctx);
    if (!ok) {
        out.resize(at);
        return false;
    }
    ++m_n;
    return true;
}

// ---------------------------------------------------------------- Handshake

Handshake::Handshake(bool initiator, const Key& secret, const Bytes& prologue, const std::optional<Key>& psk)
    : m_initiator(initiator)
    , m_s(secret)
    , m_spub(publicKey(secret))
    , m_e(randomArray<32>())
    , m_psk(psk)
{
    const std::string_view name = psk ? "Noise_XXpsk3_25519_ChaChaPoly_BLAKE2b" : "Noise_XX_25519_ChaChaPoly_BLAKE2b";
    m_h = bytesOf(name);
    m_h.resize(kHash, 0);
    m_ck = m_h;
    mixHash(prologue.data(), prologue.size());
}

Handshake::~Handshake()
{
    wipe(m_s.data(), m_s.size());
    wipe(m_e.data(), m_e.size());
    wipe(m_ck.data(), m_ck.size());
    if (m_psk)
        wipe(m_psk->data(), m_psk->size());
}

void Handshake::mixHash(const uint8_t* p, size_t n)
{
    m_h.insert(m_h.end(), p, p + n);
    m_h = blake(m_h);
}

void Handshake::mixKey(const uint8_t* p, size_t n)
{
    Bytes ck, k;
    Bytes* outs[] = {&ck, &k};
    hkdf(m_ck, Bytes(p, p + n), outs, 2);
    m_ck = ck;
    m_cipher.setKey(first32(k));
    wipe(k.data(), k.size());
}

void Handshake::mixKeyAndHash(const Key& psk)
{
    Bytes ck, h, k;
    Bytes* outs[] = {&ck, &h, &k};
    hkdf(m_ck, Bytes(psk.begin(), psk.end()), outs, 3);
    m_ck = ck;
    mixHash(h.data(), h.size());
    m_cipher.setKey(first32(k));
    wipe(k.data(), k.size());
}

bool Handshake::mixDh(const Key& secret, const Key& theirs)
{
    auto shared = x25519(secret, theirs);
    if (!shared)
        return false;
    mixKey(shared->data(), shared->size());
    wipe(shared->data(), shared->size());
    return true;
}

void Handshake::sealTo(Bytes& out, const uint8_t* p, size_t n)
{
    const size_t at = out.size();
    if (m_cipher.hasKey())
        m_cipher.encrypt(m_h, p, n, out);
    else
        out.insert(out.end(), p, p + n);
    mixHash(out.data() + at, out.size() - at);
}

bool Handshake::openTo(Bytes& out, const uint8_t* p, size_t n)
{
    if (m_cipher.hasKey()) {
        if (!m_cipher.decrypt(m_h, p, n, out))
            return false;
    } else {
        out.insert(out.end(), p, p + n);
    }
    mixHash(p, n);
    return true;
}

// XX:  -> e      <- e, ee, s, es      -> s, se (psk)
std::optional<Bytes> Handshake::write(const Bytes& payload)
{
    if (m_broken || finished() || m_initiator != (m_step % 2 == 0))
        return std::nullopt;
    Bytes out;
    bool ok = true;
    if (m_step < 2) {
        const Key pub = publicKey(m_e);
        append(out, pub);
        mixHash(pub.data(), pub.size());
        if (m_psk)
            mixKey(pub.data(), pub.size());
    }
    if (m_step == 1)
        ok = mixDh(m_e, *m_re);
    if (ok && m_step > 0) {
        sealTo(out, m_spub.data(), m_spub.size());
        ok = mixDh(m_s, *m_re);
    }
    if (!ok) {
        m_broken = true;
        return std::nullopt;
    }
    if (m_step == 2 && m_psk)
        mixKeyAndHash(*m_psk);
    sealTo(out, payload.data(), payload.size());
    ++m_step;
    return out;
}

std::optional<Bytes> Handshake::read(const Bytes& message)
{
    if (m_broken || finished() || m_initiator == (m_step % 2 == 0))
        return std::nullopt;
    m_broken = true; // yarıda kalan bir okumadan sonra sürdürülemez
    const uint8_t* p = message.data();
    size_t left = message.size();
    if (m_step < 2) {
        if (left < 32)
            return std::nullopt;
        Key e;
        std::memcpy(e.data(), p, 32);
        m_re = e;
        mixHash(p, 32);
        if (m_psk)
            mixKey(p, 32);
        p += 32;
        left -= 32;
    }
    if (m_step == 1 && !mixDh(m_e, *m_re))
        return std::nullopt;
    if (m_step > 0) {
        constexpr size_t sealed = 32 + Cipher::kOverhead;
        Bytes s;
        if (left < sealed || !openTo(s, p, sealed))
            return std::nullopt;
        m_rs = first32(s);
        if (!mixDh(m_e, *m_rs))
            return std::nullopt;
        p += sealed;
        left -= sealed;
    }
    if (m_step == 2 && m_psk)
        mixKeyAndHash(*m_psk);
    Bytes payload;
    if (!openTo(payload, p, left))
        return std::nullopt;
    m_broken = false;
    ++m_step;
    return payload;
}

void Handshake::split(Cipher& send, Cipher& receive)
{
    Bytes a, b;
    Bytes* outs[] = {&a, &b};
    hkdf(m_ck, {}, outs, 2);
    (m_initiator ? send : receive).setKey(first32(a));
    (m_initiator ? receive : send).setKey(first32(b));
    wipe(a.data(), a.size());
    wipe(b.data(), b.size());
}

Key Handshake::secretFor(std::string_view purpose)
{
    Bytes text = bytesOf(purpose);
    append(text, m_h);
    Bytes out = hmac(m_ck, text);
    const Key k = first32(out);
    wipe(out.data(), out.size());
    return k;
}

} // namespace gardi
