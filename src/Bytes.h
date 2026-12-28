#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace gardi {

using Bytes = std::vector<uint8_t>;

inline Bytes bytesOf(std::string_view s) { return Bytes(s.begin(), s.end()); }
inline void append(Bytes& to, const Bytes& more) { to.insert(to.end(), more.begin(), more.end()); }
template <size_t N>
void append(Bytes& to, const std::array<uint8_t, N>& more) { to.insert(to.end(), more.begin(), more.end()); }

// Ağdan geçen her şey küçük uçludur (little-endian); metinler UTF-8, önünde 16 bit uzunluğu.
class Writer {
public:
    Writer& u8(uint8_t v) { return put(v, 1); }
    Writer& u16(uint16_t v) { return put(v, 2); }
    Writer& u32(uint32_t v) { return put(v, 4); }
    Writer& u64(uint64_t v) { return put(v, 8); }
    Writer& i64(int64_t v) { return put(uint64_t(v), 8); }
    Writer& raw(const uint8_t* p, size_t n)
    {
        out.insert(out.end(), p, p + n);
        return *this;
    }
    template <typename C>
    Writer& raw(const C& c) { return raw(c.data(), c.size()); }
    Writer& text(std::string_view s) // 65535'ten uzunu kesilir
    {
        s = s.substr(0, 0xffff);
        u16(uint16_t(s.size()));
        return raw(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    }

    Bytes out;

private:
    Writer& put(uint64_t v, int n)
    {
        for (int i = 0; i < n; ++i)
            out.push_back(uint8_t(v >> (8 * i)));
        return *this;
    }
};

// Eksik ya da bozuk veride durur: ok false olur, okunanlar sıfırdır. Sonuç kullanılmadan önce ok'e bakılmalı.
class Reader {
public:
    Reader(const uint8_t* p, size_t n) : m_p(p), m_left(n) {}
    explicit Reader(const Bytes& b) : Reader(b.data(), b.size()) {}

    uint8_t u8() { return uint8_t(get(1)); }
    uint16_t u16() { return uint16_t(get(2)); }
    uint32_t u32() { return uint32_t(get(4)); }
    uint64_t u64() { return get(8); }
    int64_t i64() { return int64_t(get(8)); }
    template <size_t N>
    std::array<uint8_t, N> fixed()
    {
        std::array<uint8_t, N> a{};
        if (need(N)) {
            std::memcpy(a.data(), m_p, N);
            skip(N);
        }
        return a;
    }
    std::string text()
    {
        const size_t n = u16();
        if (!need(n))
            return {};
        std::string s(reinterpret_cast<const char*>(m_p), n);
        skip(n);
        return s;
    }
    Bytes rest()
    {
        Bytes b(m_p, m_p + m_left);
        skip(m_left);
        return b;
    }
    const uint8_t* data() const { return m_p; }
    size_t left() const { return m_left; }

    bool ok = true;

private:
    bool need(size_t n) { return ok = ok && n <= m_left; }
    void skip(size_t n)
    {
        m_p += n;
        m_left -= n;
    }
    uint64_t get(int n)
    {
        if (!need(size_t(n)))
            return 0;
        uint64_t v = 0;
        for (int i = 0; i < n; ++i)
            v |= uint64_t(m_p[i]) << (8 * i);
        skip(size_t(n));
        return v;
    }

    const uint8_t* m_p;
    size_t m_left;
};

} // namespace gardi
