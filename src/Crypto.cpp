#include "Crypto.h"

#include "monocypher.h"

#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <sys/random.h>
#endif

namespace gardi {

void wipe(void* p, size_t n) { crypto_wipe(p, n); }

void randomBytes(uint8_t* p, size_t n)
{
#ifdef _WIN32
    const bool ok = BCRYPT_SUCCESS(BCryptGenRandom(nullptr, p, ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
#else
    bool ok = true;
    for (size_t at = 0; ok && at < n;) {
        const ssize_t got = getrandom(p + at, n - at, 0);
        ok = got > 0;
        at += ok ? size_t(got) : 0;
    }
#endif
    if (!ok) { // tahmin edilebilir bir anahtarla sürdürmektense
        std::fputs("rastgele sayi uretilemedi\n", stderr);
        std::abort();
    }
}

Key publicKey(const Key& secret)
{
    Key out;
    crypto_x25519_public_key(out.data(), secret.data());
    return out;
}

std::optional<Key> x25519(const Key& secret, const Key& theirs)
{
    Key out;
    crypto_x25519(out.data(), secret.data(), theirs.data());
    if (equal(out, Key{}))
        return std::nullopt;
    return out;
}

bool equal(const Key& a, const Key& b) { return crypto_verify32(a.data(), b.data()) == 0; }
bool equal(const Tag& a, const Tag& b) { return crypto_verify16(a.data(), b.data()) == 0; }

Tag tagOf(const Key& key, const Bytes& message)
{
    Tag out;
    crypto_blake2b_keyed(out.data(), out.size(), key.data(), key.size(), message.data(), message.size());
    return out;
}

std::string hex(const uint8_t* p, size_t n)
{
    static const char digits[] = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        s += digits[p[i] >> 4];
        s += digits[p[i] & 15];
    }
    return s;
}

} // namespace gardi
