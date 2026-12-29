#pragma once

#include "Files.h"

#include "monocypher.h"

#include <cstdio>
#include <utility>

// Files.cpp ile Tree.cpp'nin ortak küçük parçaları
namespace gardi {

struct Hash {
    crypto_blake2b_ctx ctx;
    Hash() { crypto_blake2b_init(&ctx, 32); }
    void add(const uint8_t* p, size_t n) { crypto_blake2b_update(&ctx, p, n); }
    Key done()
    {
        Key k;
        crypto_blake2b_final(&ctx, k.data());
        return k;
    }
};

struct File { // stdio, geniş yol adlarıyla
    std::FILE* f = nullptr;
    File() = default;
    File(const fs::path& p, bool write, bool keep = false);
    File(File&& o) noexcept : f(std::exchange(o.f, nullptr)) {}
    File& operator=(File&& o) noexcept
    {
        std::swap(f, o.f);
        return *this;
    }
    ~File() { close(); }
    bool close()
    {
        const bool ok = !f || std::fclose(f) == 0;
        f = nullptr;
        return ok;
    }
    explicit operator bool() const { return f != nullptr; }
};

int64_t millis(fs::file_time_type t);
fs::file_time_type fileTime(int64_t ms);
bool sameTime(int64_t a, int64_t b); // millis() her çağrıda birkaç mikrosaniye oynar
bool moveTo(const fs::path& from, const fs::path& to); // hedefte aynı adda bir şey varsa olmaz; üstüne yazmaz
void hide(const fs::path& p);
std::string numbered(const std::string& name, int n, bool dir); // "rapor.pdf" -> "rapor (2).pdf"; klasörde noktaya bakılmaz

} // namespace gardi
