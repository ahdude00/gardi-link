#pragma once

#include "Bytes.h"
#include "Crypto.h"

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

namespace gardi {

// Kopyalananın yoldaki hâli. Her tür en çok bir kez geçer.
struct ClipPart {
    enum Kind : uint8_t { Text = 1, Html = 2, Rtf = 3, Dib = 4, Png = 5 } kind = Text; // metin UTF-16, küçük uçlu
    Bytes data;
};
constexpr size_t kMaxClip = 64 * 1024 * 1024;

Bytes packClip(const std::vector<ClipPart>& parts);
std::optional<std::vector<ClipPart>> unpackClip(const Bytes& all); // tek bir parçası bile bozuksa boş: başka programlar bunu okuyacak
bool soundDib(const Bytes& dib);                                   // başlığındaki boy, gelen veriye sığıyor

// Bu bilgisayarın panosu; yalnızca Windows. Hepsi kendi iş parçacığında olur: panoyu tutan program donmuşsa yalnızca o bekler.
// İki yan da bunu kullanır: fare geçerken buradaki öbürüne gider, karşınınki buraya konur.
class Clip {
public:
    using Send = std::function<bool(const Bytes&, const std::atomic<bool>& cancel)>;

    Clip();
    ~Clip();
    void stop(); // süren gönderme yarıda kalır; sonrasında hiçbir çağrı bir şey yapmaz

    void offer(const Key& to, Send send); // karşı taraf buradakini bilmiyorsa gönderir. Gizli işaretlenmiş olan gitmez.
    void expect(const Key& from);         // birazdan ondan bir şey gelebilir
    void take(const Key& from, Bytes all); // yalnızca beklenirken ve o arada burada yeni bir şey kopyalanmadıysa konur
    void forget(const Key& who);

private:
    void run();
    void post(std::function<void()> f);
    std::optional<Bytes> read(uint32_t* number);
    bool write(const std::vector<ClipPart>& parts);

    std::mutex m_lock;
    void* m_wake = nullptr; // Windows olayı
    std::deque<std::function<void()>> m_tasks;
    std::atomic<bool> m_stop{false};
    std::thread m_thread;

    // m_thread'in
    void* m_window = nullptr;
    std::map<Key, uint32_t> m_known;    // panonun hangi hâlini biliyor (Windows'un sıra numarası)
    std::map<Key, uint32_t> m_expected; // beklemeye başladığımızdaki hâli
};

} // namespace gardi
