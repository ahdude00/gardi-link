#pragma once

#include "Net.h"
#include "Store.h"

// Aynı kablodaki Gardi'yi bulmak. Arayan sorar, dinleyen yalnızca kendisini ilgilendiren soruya cevap verir: eşleştiği biri
// soruyorsa ya da eşleşme ekranı açıksa. Cevap bir ipucudur, kimlik ancak bağlanınca kanıtlanır.
namespace gardi {

using Nonce = std::array<uint8_t, 16>;

struct Found {
    Address at;
    bool paired = false;
    Key peer{};            // paired ise
    std::string name;       // değilse
    std::array<uint8_t, 8> instance{}; // değilse: aynı programın birkaç yoldan gelen cevapları birleşsin
};

struct Question {
    Nonce nonce{};
    bool pairable = false; // eşleşme bekleyenler de cevap versin
    std::vector<Tag> tags; // tanıdıkların her biri için bir işaret; başkası kimin arandığını anlayamaz
};
Bytes ask(const Nonce& nonce, bool pairable, const std::vector<Peer>& wanted);
std::optional<Question> readQuestion(const Bytes& data);

struct Host { // cevap veren
    uint16_t port = 0;
    std::vector<Peer> peers;
    bool open = false; // eşleşme ekranı açık
    std::string name;
    std::array<uint8_t, 8> instance{};
};
std::vector<Bytes> answer(const Question& q, const Host& host);
std::optional<Found> readAnswer(const Bytes& data, const Address& from, const Nonce& nonce, const std::vector<Peer>& wanted);

} // namespace gardi
