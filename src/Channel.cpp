#include "Channel.h"

#include "Cpace.h"

#include <chrono>

namespace gardi {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr int kConnectMs = 3000;
constexpr int kShakeMs = 6000;     // el sıkışmasının tamamı
constexpr int kPingMs = 2000;
constexpr int kSilentMs = 7000;    // bu kadar ses çıkmazsa kablo çekilmiştir
constexpr int kWriteMs = 30000;   // karşının diski yavaş olabilir; kablo çekilmişse okuyan taraf daha önce anlar
constexpr size_t kMaxShake = 1024; // el sıkışmasında bundan uzun mesaj yok
constexpr size_t kMaxBulk = 1024 * 1024;

constexpr char kMagic[] = "GRDL";
const char kContext[] = "gardi-link eslesme 1";

// El sıkışmasının mesajları: 16 bit uzunluk ve içerik; toplam süresi sınırlı
class Shake {
public:
    Shake(const Socket& s, const std::atomic<bool>& cancel) : m_s(s), m_cancel(cancel), m_until(Clock::now() + milliseconds(kShakeMs)) {}

    bool raw(const Bytes& b) const { return m_s.writeAll(b.data(), b.size(), kWriteMs); }
    std::optional<Bytes> raw(size_t n) const
    {
        Bytes b(n);
        for (size_t at = 0; at < n;) {
            if (m_cancel || Clock::now() > m_until)
                return std::nullopt;
            if (!m_s.waitReadable(100))
                continue;
            const int got = m_s.read(b.data() + at, n - at);
            if (got == -2)
                continue;
            if (got <= 0)
                return std::nullopt;
            at += size_t(got);
        }
        return b;
    }
    bool send(const Bytes& b) const { return raw(Writer().u16(uint16_t(b.size())).raw(b).out); }
    bool send(const std::optional<Bytes>& b) const { return b && send(*b); }
    std::optional<Bytes> receive() const
    {
        const auto head = raw(size_t(2));
        if (!head)
            return std::nullopt;
        const size_t n = Reader(*head).u16();
        return n <= kMaxShake ? raw(n) : std::nullopt;
    }

private:
    const Socket& m_s;
    const std::atomic<bool>& m_cancel;
    Clock::time_point m_until;
};

Bytes preface(uint8_t second)
{
    return Writer().raw(reinterpret_cast<const uint8_t*>(kMagic), 4).u8(kProtocol).u8(second).out;
}
bool isPreface(const Bytes& b) { return b.size() == 6 && std::memcmp(b.data(), kMagic, 4) == 0; }

Key derive(const Bytes& isk, std::string_view purpose, const Bytes& transcript)
{
    Bytes text = bytesOf(purpose);
    append(text, transcript);
    Key k;
    std::memcpy(k.data(), isk.data(), 32);
    const Tag a = tagOf(k, text);
    text.push_back(1);
    const Tag b = tagOf(k, text);
    wipe(k.data(), k.size());
    std::memcpy(k.data(), a.data(), 16);
    std::memcpy(k.data() + 16, b.data(), 16);
    return k;
}
Bytes proof(const Bytes& isk, std::string_view who, const Bytes& transcript)
{
    const Key k = derive(isk, who, transcript);
    return Bytes(k.begin(), k.end());
}
bool matches(const Bytes& theirs, const Bytes& expected)
{
    Key a{}, b{};
    if (theirs.size() != 32 || expected.size() != 32)
        return false;
    std::memcpy(a.data(), theirs.data(), 32);
    std::memcpy(b.data(), expected.data(), 32);
    return equal(a, b);
}

} // namespace

const char* text(Failure f)
{
    switch (f) {
    case Failure::None: return "Bağlandı";
    case Failure::Unreachable: return "Öbür bilgisayara ulaşamadım";
    case Failure::OtherVersion: return "İki bilgisayardaki sürümler anlaşamıyor, eski olanı güncelle";
    case Failure::PairingClosed: return "Öbür bilgisayarda eşleşme ekranı açık değil";
    case Failure::WrongCode: return "Kod tutmadı";
    case Failure::WrongPeer: return "Orada başka bir bilgisayar var";
    case Failure::NotPaired: return "Öbür bilgisayar bizi tanımıyor, yeniden eşleşin";
    case Failure::Busy: return "Öbür bilgisayar meşgul, birazdan yeniden dene";
    case Failure::Left: return "Öbür bilgisayardaki program kapandı";
    case Failure::Elsewhere: return "Bu bilgisayarda başka bir Gardi bağlandı";
    case Failure::NotSaved: return "Eşleşmeyi diske kaydedemedim";
    }
    return "";
}

// ---------------------------------------------------------------- arayan

static Channel::Opened failed(Failure f, uint8_t version = 0) { return {nullptr, f, version}; }

// Dinleyenin ilk cevabını okur; anlaşıldıysa iki tarafın da söylediğini transcript'e koyar
static Channel::Opened greet(const Shake& shake, Mode mode, Bytes& transcript)
{
    const Bytes mine = preface(uint8_t(mode));
    if (!shake.raw(mine))
        return failed(Failure::Unreachable);
    const auto theirs = shake.raw(mine.size());
    if (!theirs || !isPreface(*theirs))
        return failed(Failure::Unreachable);
    const uint8_t version = (*theirs)[4];
    switch (Greeting((*theirs)[5])) {
    case Greeting::Ok: break;
    case Greeting::OtherVersion: return failed(Failure::OtherVersion, version);
    case Greeting::PairingClosed: return failed(Failure::PairingClosed, version);
    default: return failed(Failure::Busy, version);
    }
    transcript = mine;
    append(transcript, *theirs);
    return {nullptr, Failure::None, version};
}

Channel::Opened Channel::connect(const Address& to, const Key& secret, const Key& expected, const std::atomic<bool>& cancel)
{
    Socket socket = Socket::connect(to, kConnectMs, cancel);
    if (!socket.valid())
        return failed(Failure::Unreachable);
    const Shake shake(socket, cancel);
    Bytes transcript;
    Opened out = greet(shake, Mode::Connect, transcript);
    if (out.failure != Failure::None)
        return out;
    Handshake h(true, secret, transcript);
    if (!shake.send(h.write({})))
        return failed(Failure::Unreachable);
    const auto second = shake.receive();
    if (!second || !h.read(*second))
        return failed(Failure::Unreachable);
    if (!equal(*h.peer(), expected)) // üçüncü mesaj kim olduğumuzu söylerdi
        return failed(Failure::WrongPeer);
    if (!shake.send(h.write({})))
        return failed(Failure::Unreachable);
    out.channel.reset(new Channel(std::move(socket), h, false));
    return out;
}

Channel::Opened Channel::pair(const Address& to, const Key& secret, const std::string& code, const std::atomic<bool>& cancel)
{
    Socket socket = Socket::connect(to, kConnectMs, cancel);
    if (!socket.valid())
        return failed(Failure::Unreachable);
    const Shake shake(socket, cancel);
    Bytes transcript;
    Opened out = greet(shake, Mode::Pair, transcript);
    if (out.failure != Failure::None)
        return out;

    const auto sid = randomArray<16>();
    const Bytes sidBytes(sid.begin(), sid.end());
    const Cpace pake(bytesOf(code), bytesOf(kContext), sidBytes);
    const Bytes first = Writer().raw(sid).raw(pake.share()).out;
    if (!shake.send(first))
        return failed(Failure::Unreachable);
    const auto second = shake.receive();
    if (!second || second->size() != 32)
        return failed(Failure::Unreachable);
    Key theirs;
    std::memcpy(theirs.data(), second->data(), 32);
    auto isk = pake.finish(true, theirs, bytesOf("arayan"), bytesOf("dinleyen"));
    if (!isk)
        return failed(Failure::Unreachable);
    append(transcript, first);
    append(transcript, *second);
    // Kodu bildiğimizi önce biz kanıtlarız: karşı taraf yanlış denemeleri sayabilsin, bize bir şey sızdırmadan
    if (!shake.send(proof(*isk, "arayan kanit", transcript)))
        return failed(Failure::Unreachable);
    const auto answer = shake.receive();
    if (!answer)
        return failed(Failure::Unreachable);
    if (!matches(*answer, proof(*isk, "dinleyen kanit", transcript)))
        return failed(Failure::WrongCode);

    Handshake h(true, secret, transcript, derive(*isk, "noise psk", transcript));
    wipe(isk->data(), isk->size());
    if (!shake.send(h.write({})))
        return failed(Failure::Unreachable);
    const auto reply = shake.receive();
    if (!reply || !h.read(*reply) || !shake.send(h.write({})))
        return failed(Failure::Unreachable);
    out.channel.reset(new Channel(std::move(socket), h, true));
    return out;
}

// ---------------------------------------------------------------- dinleyen

Channel::Opened Channel::accept(Socket socket, const Key& secret, const Door& door, const std::atomic<bool>& cancel)
{
    const Shake shake(socket, cancel);
    const auto theirs = shake.raw(size_t(6));
    if (!theirs || !isPreface(*theirs))
        return failed(Failure::Unreachable);
    const uint8_t version = (*theirs)[4];
    const Mode mode = Mode((*theirs)[5]);
    const auto greeting = [&](Greeting g) { return preface(uint8_t(g)); };
    if (version != kProtocol) {
        shake.raw(greeting(Greeting::OtherVersion));
        return failed(Failure::OtherVersion, version);
    }
    std::string code;
    if (mode == Mode::Pair) {
        code = door.code();
        if (code.empty()) {
            shake.raw(greeting(Greeting::PairingClosed));
            return failed(Failure::PairingClosed, version);
        }
    } else if (mode != Mode::Connect) {
        return failed(Failure::Unreachable);
    }
    const Bytes mine = greeting(Greeting::Ok);
    if (!shake.raw(mine))
        return failed(Failure::Unreachable);
    Bytes transcript = *theirs;
    append(transcript, mine);

    std::optional<Key> psk;
    if (mode == Mode::Pair) {
        const auto first = shake.receive();
        if (!first || first->size() != 48)
            return failed(Failure::Unreachable);
        const Cpace pake(bytesOf(code), bytesOf(kContext), Bytes(first->begin(), first->begin() + 16));
        Key share;
        std::memcpy(share.data(), first->data() + 16, 32);
        auto isk = pake.finish(false, share, bytesOf("dinleyen"), bytesOf("arayan"));
        const Bytes second(pake.share().begin(), pake.share().end());
        if (!isk || !shake.send(second))
            return failed(Failure::Unreachable);
        append(transcript, *first);
        append(transcript, second);
        const auto claimed = shake.receive();
        if (!claimed)
            return failed(Failure::Unreachable); // kanıt vermeden giden hiçbir şey öğrenmedi: deneme sayılmaz
        const bool right = matches(*claimed, proof(*isk, "arayan kanit", transcript));
        if (!door.tried(code, right) || !right) {
            shake.send(Bytes{});
            return failed(Failure::WrongCode);
        }
        if (!shake.send(proof(*isk, "dinleyen kanit", transcript)))
            return failed(Failure::Unreachable);
        psk = derive(*isk, "noise psk", transcript);
        wipe(isk->data(), isk->size());
    }

    Handshake h(false, secret, transcript, psk);
    const auto a = shake.receive();
    if (!a || !h.read(*a) || !shake.send(h.write({})))
        return failed(Failure::Unreachable);
    const auto c = shake.receive();
    if (!c || !h.read(*c))
        return failed(Failure::Unreachable);
    const bool known = mode == Mode::Pair || door.knows(*h.peer());
    Opened out;
    out.theirVersion = version;
    out.channel.reset(new Channel(std::move(socket), h, mode == Mode::Pair));
    if (!known) { // nedenini yalnızca şifreli olarak ve kimliğini kanıtlayana söyleriz
        out.channel->start([](Msg, Reader&) {}, [](std::optional<Bye>) {});
        out.channel->close(Bye::NotPaired);
        return failed(Failure::NotPaired, version);
    }
    return out;
}

// ---------------------------------------------------------------- bağlantı

Channel::Channel(Socket socket, Handshake& done, bool pairing)
    : m_socket(std::move(socket))
    , m_peer(*done.peer())
    , m_pairing(pairing)
{
    done.split(m_out, m_in);
    if (pairing)
        m_finder = done.secretFor("bulucu");
}

Channel::~Channel()
{
    join();
    wipe(m_finder.data(), m_finder.size());
}

void Channel::join()
{
    finish();
    if (m_writer.joinable())
        m_writer.join();
    if (m_reader.joinable())
        m_reader.join();
}

void Channel::start(OnMessage onMessage, OnClosed onClosed)
{
    m_onMessage = std::move(onMessage);
    m_onClosed = std::move(onClosed);
    m_writer = std::thread([this] { write(); });
    m_reader = std::thread([this] { read(); });
}

bool Channel::send(Msg type, const Bytes& body)
{
    if (body.size() + 1 > kMaxPlain)
        return false;
    const std::lock_guard<std::mutex> hold(m_lock);
    if (m_closed || m_leaving)
        return false;
    m_urgent.push_back(Writer().u8(uint8_t(type)).raw(body).out);
    m_wake.notify_one();
    return true;
}

bool Channel::sendBulk(Msg type, const Bytes& body)
{
    if (body.size() + 1 > kMaxPlain)
        return false;
    Bytes message = Writer().u8(uint8_t(type)).raw(body).out;
    std::unique_lock<std::mutex> hold(m_lock);
    m_room.wait(hold, [&] { return m_closed || m_leaving || m_bulkBytes < kMaxBulk; });
    if (m_closed || m_leaving)
        return false;
    m_bulkBytes += message.size();
    m_bulk.push_back(std::move(message));
    m_wake.notify_one();
    return true;
}

void Channel::close(Bye why)
{
    std::unique_lock<std::mutex> hold(m_lock);
    if (!m_closed && !m_leaving) {
        m_urgent.push_back({uint8_t(Msg::Bye), uint8_t(why)});
        m_leaving = true;
        m_wake.notify_one();
        m_room.notify_all();
    }
    m_room.wait_for(hold, milliseconds(1000), [&] { return bool(m_closed); });
    hold.unlock();
    finish();
}

void Channel::finish()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_closed = true;
        m_wake.notify_all();
        m_room.notify_all();
    }
    m_socket.stop();
}

void Channel::write()
{
    Bytes frame;
    for (;;) {
        Bytes message;
        bool last = false;
        {
            std::unique_lock<std::mutex> hold(m_lock);
            m_wake.wait_for(hold, milliseconds(kPingMs), [&] { return m_closed || !m_urgent.empty() || (!m_leaving && !m_bulk.empty()); });
            if (m_closed)
                break;
            if (!m_urgent.empty()) {
                message = std::move(m_urgent.front());
                m_urgent.pop_front();
                last = m_leaving && m_urgent.empty();
            } else if (!m_bulk.empty()) {
                message = std::move(m_bulk.front());
                m_bulk.pop_front();
                m_bulkBytes -= message.size();
                m_room.notify_all();
            } else {
                message = {uint8_t(Msg::Ping)}; // uzun süredir söyleyecek bir şey yok: hâlâ buradayız
            }
        }
        frame.assign({uint8_t(message.size() + Cipher::kOverhead), uint8_t((message.size() + Cipher::kOverhead) >> 8)});
        m_out.encrypt({}, message.data(), message.size(), frame);
        if (!m_socket.writeAll(frame.data(), frame.size(), kWriteMs) || last)
            break;
    }
    finish();
}

void Channel::read()
{
    Bytes buffer, plain;
    size_t used = 0;
    std::optional<Bye> bye;
    auto heard = Clock::now();
    Bytes chunk(256 * 1024);
    while (!m_closed) {
        if (!m_socket.waitReadable(200)) {
            if (Clock::now() - heard > milliseconds(kSilentMs))
                break;
            continue;
        }
        const int got = m_socket.read(chunk.data(), chunk.size());
        if (got == -2)
            continue;
        if (got <= 0)
            break;
        heard = Clock::now();
        buffer.insert(buffer.end(), chunk.begin(), chunk.begin() + got);
        bool ok = true;
        while (ok && !m_closed && buffer.size() - used >= 2) {
            const size_t n = size_t(buffer[used]) | size_t(buffer[used + 1]) << 8;
            if (buffer.size() - used < n + 2)
                break;
            plain.clear();
            ok = m_in.decrypt({}, buffer.data() + used + 2, n, plain) && !plain.empty();
            used += n + 2;
            if (!ok)
                break;
            Reader r(plain.data() + 1, plain.size() - 1);
            const Msg type = Msg(plain[0]);
            if (type == Msg::Bye) {
                bye = Bye(r.u8());
                ok = false;
            } else if (type != Msg::Ping) {
                m_onMessage(type, r);
            }
        }
        buffer.erase(buffer.begin(), buffer.begin() + std::ptrdiff_t(used));
        used = 0;
        if (!ok)
            break;
        heard = Clock::now(); // mesajı işlemek (diske yazmak) uzun sürmüş olabilir
    }
    finish();
    m_onClosed(bye);
}

} // namespace gardi
