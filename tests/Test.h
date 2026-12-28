#pragma once

#include "Bytes.h"

#include <cstdio>
#include <string>

// Küçük sınama düzeni: başarısız olan satırı yazar, main'den failures() döner.
inline int& failures()
{
    static int n = 0;
    return n;
}
#define CHECK(x)                                                             \
    do {                                                                     \
        if (!(x)) {                                                          \
            std::printf("BASARISIZ %s:%d  %s\n", __FILE__, __LINE__, #x);    \
            std::fflush(stdout);                                             \
            ++failures();                                                    \
        }                                                                    \
    } while (0)

inline gardi::Bytes unhex(const std::string& s)
{
    gardi::Bytes b;
    for (size_t i = 0; i + 1 < s.size(); i += 2)
        b.push_back(uint8_t(std::stoi(s.substr(i, 2), nullptr, 16)));
    return b;
}
inline std::array<uint8_t, 32> key(const std::string& s)
{
    std::array<uint8_t, 32> k{};
    const gardi::Bytes b = unhex(s);
    std::memcpy(k.data(), b.data(), b.size() < 32 ? b.size() : 32);
    return k;
}
inline int finish(const char* name)
{
    std::printf("%s: %s\n", name, failures() ? "BASARISIZ" : "tamam");
    return failures() ? 1 : 0;
}
