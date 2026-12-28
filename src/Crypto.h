#pragma once

#include "Bytes.h"

#include <optional>

// Kendi şifreleme yöntemimiz yok: hepsi Monocypher'dan, protokoller Noise.h ve Cpace.h'de.
namespace gardi {

using Key = std::array<uint8_t, 32>;

void wipe(void* p, size_t n);
void randomBytes(uint8_t* p, size_t n); // işletim sisteminin üreteci; olmazsa program durur
template <size_t N>
std::array<uint8_t, N> randomArray()
{
    std::array<uint8_t, N> a;
    randomBytes(a.data(), N);
    return a;
}

Key publicKey(const Key& secret);
std::optional<Key> x25519(const Key& secret, const Key& theirs); // düşük dereceli noktada (sonuç sıfır) boş
bool equal(const Key& a, const Key& b);                           // süresi içeriğe bağlı değil

using Tag = std::array<uint8_t, 16>;
Tag tagOf(const Key& key, const Bytes& message); // anahtarlı BLAKE2b
bool equal(const Tag& a, const Tag& b);

std::string hex(const uint8_t* p, size_t n);
template <typename C>
std::string hex(const C& c) { return hex(c.data(), c.size()); }

} // namespace gardi
