#pragma once

#include "Crypto.h"

// Noise Protocol Framework (sürüm 34): Noise_XX_25519_ChaChaPoly_BLAKE2b ve kodla eşleşirken Noise_XXpsk3_….
// Üç mesajda iki taraf birbirinin kalıcı anahtarını öğrenir ve kanıtlar; her bağlantının anahtarları yenidir.
namespace gardi {

class Cipher { // bir yöndeki trafik
public:
    void setKey(const Key& key);
    bool hasKey() const { return m_has; }
    void encrypt(const Bytes& ad, const uint8_t* plain, size_t n, Bytes& out); // out'un sonuna ekler
    bool decrypt(const Bytes& ad, const uint8_t* sealed, size_t n, Bytes& out);
    ~Cipher() { wipe(m_key.data(), m_key.size()); }

    static constexpr size_t kOverhead = 16;

private:
    std::array<uint8_t, 12> nonce() const;
    Key m_key{};
    uint64_t m_n = 0;
    bool m_has = false;
};

class Handshake {
public:
    Handshake(bool initiator, const Key& secret, const Bytes& prologue, const std::optional<Key>& psk = std::nullopt);
    ~Handshake();
    Handshake(const Handshake&) = delete;
    Handshake& operator=(const Handshake&) = delete;

    void fixEphemeral(const Key& secret) { m_e = secret; } // yalnızca sınama

    std::optional<Bytes> write(const Bytes& payload); // sıra bizdeyken
    std::optional<Bytes> read(const Bytes& message);  // sıra karşıdayken; bozuksa ya da anahtar tutmuyorsa boş
    bool finished() const { return m_step == 3; }

    // read()/write() karşının kalıcı anahtarını öğrenince: başlatanda 2., yanıtlayanda 3. mesajdan sonra
    const std::optional<Key>& peer() const { return m_rs; }
    // Yalnızca finished() iken
    void split(Cipher& send, Cipher& receive);
    const Bytes& hash() const { return m_h; } // bu görüşmeye özgü, iki yanda aynı, gizli değil
    Key secretFor(std::string_view purpose);  // iki yanda aynı, dışarıdan bilinemez

private:
    void mixHash(const uint8_t* p, size_t n);
    void mixKey(const uint8_t* p, size_t n);
    void mixKeyAndHash(const Key& psk);
    bool mixDh(const Key& secret, const Key& theirs);
    void sealTo(Bytes& out, const uint8_t* p, size_t n);
    bool openTo(Bytes& out, const uint8_t* p, size_t n);

    bool m_initiator;
    int m_step = 0;
    bool m_broken = false;
    Key m_s, m_spub, m_e;
    std::optional<Key> m_re, m_rs, m_psk;
    Bytes m_ck, m_h;
    Cipher m_cipher;
};

} // namespace gardi
