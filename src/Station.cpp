#include "Station.h"

#include "Clip.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace gardi {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr auto kCodeLife = std::chrono::minutes(5);
constexpr int kWrong = 3;   // bu kadar yanlıştan sonra kod değişir
constexpr int kRounds = 5;  // bu kadar koddan sonra eşleşme kapanır
constexpr size_t kMaxWorkers = 16;
constexpr auto kAskEvery = milliseconds(1000), kListenFor = milliseconds(500);
constexpr auto kDirectEvery = std::chrono::seconds(10);
constexpr auto kElsewhere = std::chrono::seconds(30);

template <typename F, typename... A>
void tell(const F& f, A&&... a)
{
    if (f)
        f(std::forward<A>(a)...);
}

// Elle bulunan bilgisayarın adresi: "192.168.1.20 47610"
std::string written(const Address& a) { return a.text() + ' ' + std::to_string(a.port); }
std::optional<Address> readAddress(const std::string& s)
{
    const size_t at = s.rfind(' ');
    const std::string port = at == std::string::npos ? "" : s.substr(at + 1);
    if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos)
        return std::nullopt;
    const unsigned long n = std::stoul(port);
    return n > 0 && n < 65536 ? Address::parse(s.substr(0, at), uint16_t(n)) : std::nullopt;
}

} // namespace

struct Station::Link {
    Key key{};
    bool caller = false, pairing = false;
    std::string address;
    std::unique_ptr<Channel> channel;
    std::unique_ptr<Incoming> incoming;
    Bytes clip; // gelmekte olan; yalnızca okuyan iş parçacığında
    size_t clipSize = 0;
    std::thread sender;

    // m_lock altında
    Linked about;
    bool up = false;     // Hello geldi, eşleşme de bittiyse
    bool greeted = false;
    bool settled = false; // eşleşmenin sonucu bildirildi
    bool notSaved = false;
    bool dead = false;
    std::shared_ptr<Outgoing> sending;

    ~Link()
    {
        if (channel) {
            channel->close();
            channel->join(); // geri çağırmalar Link'i kullanır ve sender'ı başlatır: önce onlar biter
        }
        if (sender.joinable())
            sender.join();
    }
};

Station::Station(Options options, Events events)
    : m_options(std::move(options))
    , m_events(std::move(events))
    , m_store(m_options.data / "baglanti.gizli")
    , m_package(m_options.package)
{
    for (const Cargo c : {Cargo::Files, Cargo::Package}) // eşitlemeninkiyi Sync temizler
        if (const fs::path folder = m_options.folder ? m_options.folder(c) : fs::path(); !folder.empty())
            Incoming::sweep(folder);
    if (m_options.listen) {
        for (int i = 0; i < 20 && !m_udp4.valid(); ++i) { // rastgele kapıda (0): UDP'si de boş olan bir numara
            m_door = Socket::listen(m_options.port, &m_port);
            m_udp4 = m_door.valid() ? Socket::udpListen(m_port, true, nullptr) : Socket();
            if (m_options.port != 0)
                break;
        }
        if (m_door.valid()) {
            m_udp6 = Socket::udpListen(m_port, false, nullptr);
            m_threads.emplace_back([this] { acceptLoop(); });
            m_threads.emplace_back([this] { answerLoop(); });
        } else {
            m_port = 0;
        }
    } else {
        m_threads.emplace_back([this] { dialLoop(); });
    }
    m_threads.emplace_back([this] { tendLoop(); });
}

Station::~Station()
{
    m_stop = true;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        m_wake.notify_all();
        m_dialWake.notify_all();
    }
    for (std::thread& t : m_threads)
        t.join();
    for (Worker& w : m_workers)
        w.thread.join();
    std::vector<std::shared_ptr<Link>> links;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        links.swap(m_links);
    }
    links.clear();
}

void Station::setPackage(const std::string& version)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_package = version;
}

std::vector<Linked> Station::links() const
{
    const std::lock_guard<std::mutex> hold(m_lock);
    std::vector<Linked> out;
    for (const auto& l : m_links)
        if (l->up && !l->dead)
            out.push_back(l->about);
    return out;
}

std::shared_ptr<Station::Link> Station::linkOf(const Key& peer) const // m_lock altında
{
    for (const auto& l : m_links)
        if (l->up && !l->dead && l->key == peer)
            return l;
    return nullptr;
}

void Station::work(std::function<void()> job)
{
    const auto done = std::make_shared<std::atomic<bool>>(false);
    const std::lock_guard<std::mutex> hold(m_lock);
    if (m_stop)
        return;
    m_workers.push_back({std::thread([job = std::move(job), done] {
                             job();
                             *done = true;
                         }),
                         done});
}

// ---------------------------------------------------------------- eşleşme kodu

void Station::openPairing()
{
    std::string code;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        uint32_t n;
        do { // 2^32, bir milyona tam bölünmez: artan kısım atılır ki her kod eşit olasılıkla çıksın
            const auto r = randomArray<4>();
            std::memcpy(&n, r.data(), 4);
        } while (n >= 4294000000u);
        code = std::to_string(1000000 + n % 1000000).substr(1);
        m_code = code;
        m_wrong = m_rounds = 0;
        m_codeUntil = Clock::now() + kCodeLife;
    }
    tell(m_events.code, code);
}

void Station::closePairing()
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (m_code.empty())
            return;
        m_code.clear();
    }
    tell(m_events.code, std::string());
}

std::string Station::code()
{
    const std::lock_guard<std::mutex> hold(m_lock);
    return Clock::now() < m_codeUntil ? m_code : std::string();
}

bool Station::tried(const std::string& code, bool right)
{
    bool renew = false;
    int rounds = 0;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (m_code.empty() || m_code != code || Clock::now() >= m_codeUntil)
            return false;
        if (right) {
            m_code.clear(); // tek kullanımlık
        } else {
            if (++m_wrong < kWrong)
                return true;
            rounds = m_rounds + 1;
            renew = rounds < kRounds;
            if (!renew)
                m_code.clear();
        }
    }
    if (renew) {
        openPairing();
        const std::lock_guard<std::mutex> hold(m_lock);
        m_rounds = rounds;
    } else {
        tell(m_events.code, std::string());
    }
    return true;
}

// ---------------------------------------------------------------- dinleyen

void Station::acceptLoop()
{
    const Channel::Door door{[this](const Key& k) { return m_store.find(k).has_value(); }, [this] { return code(); },
                             [this](const std::string& c, bool right) { return tried(c, right); }};
    while (!m_stop) {
        if (!m_door.waitReadable(200))
            continue;
        auto socket = std::make_shared<Socket>(m_door.accept(nullptr));
        if (!socket->valid()) {
            std::this_thread::sleep_for(milliseconds(50));
            continue;
        }
        size_t busy;
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            busy = size_t(std::count_if(m_workers.begin(), m_workers.end(), [](const Worker& w) { return !*w.done; }));
        }
        if (busy >= kMaxWorkers)
            continue; // yalnızca yoğunlukta: kapanır, arayan yeniden dener
        work([this, socket, door] {
            Channel::Opened o = Channel::accept(std::move(*socket), m_store.secret(), door, m_stop);
            if (o.channel)
                greet(std::move(o.channel), false, {});
        });
    }
}

void Station::answerLoop()
{
    Clock::time_point joined{};
    Bytes data;
    while (!m_stop) {
        if (Clock::now() - joined > std::chrono::seconds(3)) { // kablo sonradan takılmış olabilir
            joined = Clock::now();
            if (m_udp6.valid())
                for (const Adapter& a : adapters())
                    if (a.v6)
                        m_udp6.joinGroup(a.index);
        }
        bool any = false;
        for (Socket* s : {&m_udp4, &m_udp6}) {
            if (!s->valid() || !s->waitReadable(any ? 0 : 100))
                continue;
            any = true;
            Address from;
            if (s->receive(data, &from) <= 0)
                continue;
            const auto q = readQuestion(data);
            if (!q)
                continue;
            Host host;
            host.port = m_port;
            host.peers = m_store.peers();
            host.open = !code().empty();
            host.name = m_options.name;
            host.instance = m_instance;
            for (const Bytes& reply : answer(*q, host))
                s->sendTo(reply, from);
        }
        if (!m_udp4.valid() && !m_udp6.valid())
            std::this_thread::sleep_for(milliseconds(200));
    }
}

// ---------------------------------------------------------------- arayan

void Station::search(bool on)
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_search = on;
    m_dialWake.notify_all();
}

void Station::searchWide()
{
    const std::lock_guard<std::mutex> hold(m_lock);
    m_wide = true;
    m_dialWake.notify_all();
}

void Station::pair(const Address& at, const std::string& code, bool remember)
{
    std::string digits; // "482 913" da yazılabilir
    for (const char c : code)
        if (c >= '0' && c <= '9')
            digits += c;
    work([this, at, digits, remember] {
        Channel::Opened o = Channel::pair(at, m_store.secret(), digits, m_stop);
        if (!o.channel)
            return tell(m_events.paired, std::nullopt, o.failure);
        greet(std::move(o.channel), true, remember ? written(at) : std::string());
    });
}

void Station::dial(const Address& at, const Key& peer)
{
    Channel::Opened o = Channel::connect(at, m_store.secret(), peer, m_stop);
    if (o.channel)
        greet(std::move(o.channel), true, {});
    bool first;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        const auto it = std::find(m_otherVersion.begin(), m_otherVersion.end(), peer);
        first = o.failure == Failure::OtherVersion && it == m_otherVersion.end();
        if (first)
            m_otherVersion.push_back(peer);
        else if (o.failure == Failure::None && it != m_otherVersion.end())
            m_otherVersion.erase(it);
    }
    if (first)
        tell(m_events.unlinked, peer, o.failure);
}

void Station::dialLoop()
{
    Socket four = Socket::udpAsk(true), six = Socket::udpAsk(false);
    std::map<Key, Clock::time_point> direct;
    Bytes data;
    bool sent4 = false, sent6 = false; // hiç göndermemiş soket dinlenemez
    while (!m_stop) {
        bool search, wide;
        std::vector<Peer> wanted = m_store.peers();
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            search = m_search;
            wide = std::exchange(m_wide, false);
            wanted.erase(std::remove_if(wanted.begin(), wanted.end(), [&](const Peer& p) {
                const auto later = m_later.find(p.key);
                return std::find(m_refused.begin(), m_refused.end(), p.key) != m_refused.end() || (later != m_later.end() && Clock::now() < later->second)
                    || std::any_of(m_links.begin(), m_links.end(), [&](const auto& l) { return !l->dead && l->key == p.key; });
            }), wanted.end());
        }
        if (search || wide || !wanted.empty()) {
            const Nonce nonce = randomArray<16>();
            const Bytes question = ask(nonce, search || wide, wanted);
            for (const Adapter& a : m_options.cables ? adapters() : std::vector<Adapter>())
                if (wide || a.cable()) {
                    sent4 |= four.broadcast(question, a, kPort);
                    sent6 |= six.broadcast(question, a, kPort);
                }
            for (const Address& a : m_options.also)
                (a.v4() ? sent4 : sent6) |= (a.v4() ? four : six).sendTo(question, a);

            std::vector<Found> open;
            std::vector<Key> called;
            for (const auto until = Clock::now() + kListenFor * (wide ? 4 : 1); Clock::now() < until && !m_stop;) {
                if (!sent4 && !sent6)
                    std::this_thread::sleep_for(milliseconds(50));
                for (Socket* s : {&four, &six}) {
                    Address from;
                    if (!(s == &four ? sent4 : sent6) || !s->waitReadable(40) || s->receive(data, &from) <= 0)
                        continue;
                    const auto f = readAnswer(data, from, nonce, wanted);
                    if (!f)
                        continue;
                    if (f->paired) {
                        if (std::find(called.begin(), called.end(), f->peer) == called.end()) {
                            called.push_back(f->peer);
                            dial(f->at, f->peer);
                        }
                    } else if (open.size() < 64 && std::none_of(open.begin(), open.end(), [&](const Found& o) { return o.instance == f->instance; })) {
                        open.push_back(*f);
                    }
                }
            }
            if (search || wide)
                tell(m_events.found, open);
            // Adresi bilinenler (kablo dışında eşleşilmiş): arada bir doğrudan denenir
            for (const Peer& p : wanted) {
                const auto at = readAddress(p.address);
                if (!at || m_stop || std::find(called.begin(), called.end(), p.key) != called.end() || Clock::now() - direct[p.key] < kDirectEvery)
                    continue;
                direct[p.key] = Clock::now();
                dial(*at, p.key);
            }
        }
        std::unique_lock<std::mutex> hold(m_lock);
        m_dialWake.wait_for(hold, kAskEvery, [&] { return m_stop || m_wide || m_search != search; });
    }
}

// ---------------------------------------------------------------- bağlantılar

void Station::greet(std::unique_ptr<Channel> channel, bool caller, const std::string& address)
{
    const auto link = std::make_shared<Link>();
    link->key = channel->peer();
    link->caller = caller;
    link->pairing = channel->pairing();
    link->address = address;
    link->channel = std::move(channel);
    link->incoming = std::make_unique<Incoming>(*link->channel, [this](Cargo c) { return m_options.folder ? m_options.folder(c) : fs::path(); },
                                                Incoming::Events{[this](const Progress& p) { tell(m_events.progress, p); },
                                                                 [this](const Progress& p, const Outcome& o) { tell(m_events.finished, p, o); }});
    std::vector<std::shared_ptr<Link>> old;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (m_stop)
            return;
        for (const auto& l : m_links)
            if (!l->dead && l->key == link->key)
                old.push_back(l);
        m_links.push_back(link);
    }
    for (const auto& l : old) // aynı bilgisayar yeniden bağlandı: kablo çekilip takılmış, eskisi daha fark etmemiş
        l->channel->close(Bye::Replaced);
    // Geri çağırmalar sahip değildir: ~Link onların bitmesini bekler. Sahip olsalardı Link'i kendi iş parçacığı yıkabilirdi.
    Link* const l = link.get();
    l->channel->start([this, l](Msg type, Reader& r) { onMessage(*l, type, r); }, [this, l](std::optional<Bye> bye) { onClosed(*l, bye); });
    std::string package;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        package = m_package;
    }
    link->channel->send(Msg::Hello, Writer().text(m_options.name).text(m_options.version).text(package).out);
}

void Station::onHello(Link& link, Reader& r)
{
    Linked about;
    about.key = link.key;
    about.name = r.text().substr(0, 128);
    about.version = r.text().substr(0, 64);
    about.package = r.text().substr(0, 128);
    if (!r.ok)
        return;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (link.greeted)
            return;
        link.greeted = true;
        link.about = about;
    }
    if (link.pairing) { // önce arayan kaydeder ve söyler; dinleyen onu duyunca kaydeder ve geri söyler
        if (link.caller) {
            const Peer p{link.key, link.channel->finderKey(), about.name, link.address, 0};
            if (m_store.put(p))
                link.channel->send(Msg::Paired);
            else {
                link.notSaved = true;
                link.channel->close();
            }
        }
        return;
    }
    if (auto p = m_store.find(link.key); p && p->name != about.name) {
        p->name = about.name;
        m_store.put(*p);
    }
    deliver(link);
}

// Bağlantı kullanıma hazır: bekleyen dosyalar gitmeye başlar
void Station::deliver(Link& link)
{
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (link.up || link.dead)
            return;
        link.up = true;
    }
    tell(m_events.linked, link.about);
    Link* const l = &link; // sender, Link yıkılmadan biter
    const std::lock_guard<std::mutex> hold(m_lock);
    l->sender = std::thread([this, l] {
        for (;;) {
            std::shared_ptr<Outgoing> next;
            {
                std::unique_lock<std::mutex> wait(m_lock);
                m_wake.wait(wait, [&] { return m_stop || l->dead || !m_outbox[l->key].empty(); });
                if (m_stop || l->dead)
                    return;
                next = m_outbox[l->key].front();
                next->prepare();
                l->sending = next;
            }
            const auto outcome = next->run(*l->channel, [this](const Progress& p) { tell(m_events.progress, p); });
            {
                const std::lock_guard<std::mutex> done(m_lock);
                l->sending.reset();
                auto& box = m_outbox[l->key];
                if (outcome && !box.empty() && box.front() == next)
                    box.pop_front();
            }
            if (!outcome)
                return; // bağlantı koptu: sırada durur, yeniden bağlanınca kaldığı yerden sürer
            tell(m_events.finished, next->progress(), *outcome);
        }
    });
}

void Station::onMessage(Link& link, Msg type, Reader& r)
{
    if (type == Msg::Hello)
        return onHello(link, r);
    if (type == Msg::Paired && link.pairing) {
        {
            const std::lock_guard<std::mutex> hold(m_lock);
            if (!link.greeted || link.settled)
                return;
            link.settled = true;
            m_refused.erase(std::remove(m_refused.begin(), m_refused.end(), link.key), m_refused.end());
        }
        const Peer p{link.key, link.channel->finderKey(), link.about.name, link.address, 0};
        if (!link.caller) {
            if (!m_store.put(p)) {
                tell(m_events.paired, std::nullopt, Failure::NotSaved);
                link.channel->close();
                return;
            }
            link.channel->send(Msg::Paired);
        }
        tell(m_events.paired, m_store.find(link.key), Failure::None);
        return deliver(link);
    }
    std::shared_ptr<Outgoing> sending;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        if (!link.up)
            return; // tanışmadan önce başka bir şey konuşulmaz
        sending = link.sending;
    }
    switch (type) {
    case Msg::Note: {
        const std::string title = r.text();
        if (r.ok)
            tell(m_events.note, link.key, title, r.rest());
        break;
    }
    case Msg::Sync:
        tell(m_events.sync, link.key, r.rest());
        break;
    case Msg::Screen:
        tell(m_events.screen, link.key, r.rest());
        break;
    case Msg::Clip: {
        const size_t size = r.u32(), at = r.u32();
        if (at == 0) {
            link.clip.clear();
            link.clipSize = size;
        }
        if (!r.ok || size == 0 || size > kMaxClip || size != link.clipSize || at != link.clip.size() || r.left() == 0 || r.left() > size - at) {
            link.clip = {};
            link.clipSize = 0;
            break;
        }
        link.clip.insert(link.clip.end(), r.data(), r.data() + r.left());
        if (link.clip.size() == size) {
            link.clipSize = 0;
            tell(m_events.clip, link.key, std::exchange(link.clip, {}));
        }
        break;
    }
    case Msg::Input: {
        const Bytes line = r.rest();
        tell(m_events.input, link.key, std::string(line.begin(), line.end()));
        break;
    }
    case Msg::Want:
    case Msg::Done:
    case Msg::Cancel: {
        Reader whole = r;
        const TransferId id = r.fixed<16>();
        if (sending && r.ok && sending->progress().id == id)
            sending->onMessage(type, r);
        else if (type == Msg::Cancel && !link.incoming->onMessage(type, whole))
            link.channel->close();
        break;
    }
    case Msg::Offer:
    case Msg::Data:
    case Msg::FileEnd:
        if (!link.incoming->onMessage(type, r))
            link.channel->close();
        break;
    default: break; // yeni bir sürümün bilmediğimiz mesajı
    }
}

void Station::onClosed(Link& link, std::optional<Bye> bye)
{
    bool wasUp, unfinished, elsewhere;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        link.dead = true;
        wasUp = link.up;
        unfinished = link.pairing && !link.settled;
        if (bye == Bye::NotPaired && link.caller)
            m_refused.push_back(link.key);
        // Karşısı "yenin geldi" diyor ama bizim yenimiz yok: aynı kimliği kullanan başka bir program var. Hemen geri
        // bağlansak ikisi sırayla birbirini düşürürdü.
        elsewhere = bye == Bye::Replaced && link.caller && std::none_of(m_links.begin(), m_links.end(), [&](const auto& l) { return !l->dead && l->key == link.key; });
        if (elsewhere)
            m_later[link.key] = Clock::now() + kElsewhere;
        if (link.sending)
            link.sending->disconnected();
        m_wake.notify_all();
        m_dialWake.notify_all();
    }
    if (unfinished) {
        if (link.caller)
            m_store.remove(link.key); // karşısı kaydetmedi
        tell(m_events.paired, std::nullopt, link.notSaved ? Failure::NotSaved : Failure::Unreachable);
    } else if (m_stop) {
        return; // biz kapanıyoruz
    } else if (elsewhere || (bye != Bye::Replaced && (wasUp || bye == Bye::NotPaired))) {
        tell(m_events.unlinked, link.key, elsewhere ? Failure::Elsewhere : bye == Bye::NotPaired ? Failure::NotPaired : bye ? Failure::Left
                                          : m_store.find(link.key) ? Failure::Unreachable : Failure::None);
    }
}

// Kapanan bağlantıları yıkar (kendi iş parçacıkları kendilerini yıkamaz), süresi dolan kodu kapatır
void Station::tendLoop()
{
    while (!m_stop) {
        std::vector<std::shared_ptr<Link>> dead;
        std::vector<Worker> done;
        bool expired;
        {
            std::unique_lock<std::mutex> hold(m_lock);
            m_wake.wait_for(hold, milliseconds(500), [&] { return m_stop || std::any_of(m_links.begin(), m_links.end(), [](const auto& l) { return l->dead; }); });
            for (auto it = m_links.begin(); it != m_links.end();) {
                if ((*it)->dead) {
                    dead.push_back(std::move(*it));
                    it = m_links.erase(it);
                } else {
                    ++it;
                }
            }
            for (auto it = m_workers.begin(); it != m_workers.end();) {
                if (*it->done) {
                    done.push_back(std::move(*it));
                    it = m_workers.erase(it);
                } else {
                    ++it;
                }
            }
            expired = !m_code.empty() && Clock::now() >= m_codeUntil;
        }
        for (Worker& w : done)
            w.thread.join();
        dead.clear();
        if (expired)
            closePairing();
    }
}

bool Station::forget(const Key& peer)
{
    std::vector<std::shared_ptr<Link>> links;
    if (!m_store.remove(peer))
        return false;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        for (const auto& l : m_links)
            if (l->key == peer)
                links.push_back(l);
        m_outbox.erase(peer);
    }
    for (const auto& l : links)
        l->channel->close(Bye::NotPaired);
    return true;
}

bool Station::allow(const Key& peer, uint32_t what)
{
    auto p = m_store.find(peer);
    if (!p)
        return false;
    p->allowed = what;
    return m_store.put(*p);
}

// ---------------------------------------------------------------- dosya ve haber

std::optional<TransferId> Station::send(const Key& peer, const std::vector<fs::path>& items, Cargo cargo, std::vector<std::string>* skipped)
{
    if (!m_store.find(peer))
        return std::nullopt;
    const auto o = std::make_shared<Outgoing>(peer, items, cargo);
    if (skipped)
        *skipped = o->unreadable();
    if (o->entries().empty())
        return std::nullopt;
    const std::lock_guard<std::mutex> hold(m_lock);
    m_outbox[peer].push_back(o);
    m_wake.notify_all();
    return o->progress().id;
}

void Station::cancel(const TransferId& id)
{
    std::shared_ptr<Outgoing> waiting;
    std::vector<std::shared_ptr<Link>> links;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        for (auto& [peer, box] : m_outbox)
            for (auto it = box.begin(); it != box.end(); ++it) {
                if ((*it)->progress().id != id)
                    continue;
                if (std::any_of(m_links.begin(), m_links.end(), [&](const auto& l) { return l->sending == *it; })) {
                    (*it)->cancel(); // run() döner, gerisini gönderen iş parçacığı yapar
                    return;
                }
                waiting = *it;
                box.erase(it);
                break;
            }
        links = m_links;
    }
    if (waiting) {
        Outcome o;
        o.how = Outcome::Cancelled;
        tell(m_events.finished, waiting->progress(), o);
        return;
    }
    for (const auto& l : links)
        l->incoming->cancel(id);
}

bool Station::note(const Key& peer, const std::string& title, const Bytes& body)
{
    std::shared_ptr<Link> link;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        link = linkOf(peer);
    }
    return link && link->channel->send(Msg::Note, Writer().text(title).raw(body).out);
}

std::optional<TransferId> Station::sendInside(const Key& peer, const fs::path& root, const std::vector<std::string>& paths, const std::string& top)
{
    if (!m_store.find(peer))
        return std::nullopt;
    const auto o = std::make_shared<Outgoing>(peer, root, paths, top);
    if (o->entries().empty())
        return std::nullopt;
    const std::lock_guard<std::mutex> hold(m_lock);
    m_outbox[peer].push_back(o);
    m_wake.notify_all();
    return o->progress().id;
}

bool Station::sync(const Key& peer, const Bytes& message)
{
    std::shared_ptr<Link> link;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        link = linkOf(peer);
    }
    return link && link->channel->sendBulk(Msg::Sync, message);
}

bool Station::clip(const Key& peer, const Bytes& all, const std::atomic<bool>& cancel)
{
    std::shared_ptr<Link> link;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        link = linkOf(peer);
    }
    if (!link || all.empty() || all.size() > kMaxClip)
        return false;
    for (size_t at = 0; at < all.size(); at += kChunk) {
        const size_t n = std::min(kChunk, all.size() - at);
        if (cancel || !link->channel->sendBulk(Msg::Clip, Writer().u32(uint32_t(all.size())).u32(uint32_t(at)).raw(all.data() + at, n).out))
            return false;
    }
    return true;
}

bool Station::screen(const Key& peer, const Bytes& message)
{
    std::shared_ptr<Link> link;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        link = linkOf(peer);
    }
    return link && link->channel->send(Msg::Screen, message);
}

bool Station::input(const Key& peer, const std::string& line)
{
    std::shared_ptr<Link> link;
    {
        const std::lock_guard<std::mutex> hold(m_lock);
        link = linkOf(peer);
    }
    return link && link->channel->send(Msg::Input, Bytes(line.begin(), line.end()));
}

} // namespace gardi
