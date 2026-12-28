#pragma once

#include "Crypto.h"

// CPace (draft-irtf-cfrg-cpace-21), CPACE-X25519-SHA512, başlatan/yanıtlayan düzeni. Kısa bir koddan güçlü bir ortak
// anahtar çıkarır: ağı dinleyen kodu sonradan deneyerek bulamaz, araya giren her bağlantıda yalnızca bir kod deneyebilir.
namespace gardi {

class Cpace {
public:
    // code: iki tarafın da bildiği. context: protokolün adı; sid: bu görüşmenin rastgele numarası. İkisi iki yanda aynı olmalı.
    Cpace(const Bytes& code, const Bytes& context, const Bytes& sid);
    Cpace(const Bytes& code, const Bytes& context, const Bytes& sid, const Key& scalar); // sınama: rastgele değil
    ~Cpace();
    Cpace(const Cpace&) = delete;
    Cpace& operator=(const Cpace&) = delete;

    const Key& share() const { return m_share; } // karşıya gönderilen
    // Ortak anahtar (64 bayt). Karşının payı geçersizse boş. Kod yanlışsa boş DEĞİLDİR: iki yanda farklı çıkar.
    std::optional<Bytes> finish(bool initiator, const Key& theirs, const Bytes& mine, const Bytes& their) const;

    static Key generator(const Bytes& code, const Bytes& context, const Bytes& sid);

private:
    Bytes m_sid;
    Key m_scalar, m_share;
};

} // namespace gardi
