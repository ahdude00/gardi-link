#pragma once

#include "Bytes.h"

// İki Gardi'nin konuştuğu dilin sabitleri. Ayrıntısı docs/protokol.md'de.
namespace gardi {

constexpr uint16_t kPort = 47610;   // TCP ve UDP
constexpr uint8_t kProtocol = 1;    // yalnızca eskisiyle anlaşılamayacak değişiklikte artar
constexpr size_t kMaxPlain = 65535 - 16;
constexpr size_t kChunk = 60 * 1024; // bir Data mesajındaki dosya parçası

enum class Mode : uint8_t { Connect = 1, Pair = 2 };

// Dinleyenin ilk cevabı
enum class Greeting : uint8_t { Ok = 0, OtherVersion = 1, PairingClosed = 2, Busy = 3 };

// Şifreli mesajlar. Bilinmeyen tür atlanır: yeni sürüm eskisiyle konuşabilsin.
enum class Msg : uint8_t {
    Hello = 1,    // kim olduğu
    Ping = 2,
    Bye = 3,      // neden kapatıyor
    Paired = 4,   // eşleşme iki yanda da kaydedildi
    Note = 5,     // Gardi'nin haberleri: başlık ve içerik (çekirdek anlamına bakmaz)
    Input = 6,    // fare ve klavye, bir satır (Reach.h)
    Clip = 7,     // pano, parça parça: bütünün boyu, bu parçanın yeri, içerik
    Sync = 8,     // klasör eşitlemenin soruları ve cevapları (Sync.cpp)

    Screen = 9,   // ekran görüntüsü (Screen.cpp)

    Offer = 16,   // dosya listesi, parça parça
    Want = 17,    // alan: şu dosyayı şu bayttan sonra gönder
    Data = 18,
    FileEnd = 19, // o dosyanın özeti ya da neden gönderilemediği
    Done = 20,    // alan: bitti
    Cancel = 21,  // iki yandan biri vazgeçti
};

enum class Bye : uint8_t { Closing = 0, NotPaired = 1, Replaced = 2 };

} // namespace gardi
