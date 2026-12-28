#pragma once

#include "Crypto.h"

#include <filesystem>
#include <mutex>
#include <vector>

// Bu bilgisayarın kalıcı kimliği ve eşleştiği bilgisayarlar; tek dosyada, Windows'ta kullanıcının anahtarıyla (DPAPI)
// şifreli. Dosya okunamıyorsa üstüne yazılmaz, kenara konup yeni bir kimlikle başlanır.
namespace gardi {

struct Peer {
    Key key{};             // kalıcı açık anahtarı: kimliği budur, adı ve adresi değişebilir
    Key finder{};          // yalnızca ikimizin bildiği sır: ağda başkasına belli etmeden bulmak için
    std::string name;
    std::string address;   // kablo dışında, elle ya da ağda aranarak bulunduysa; boş olabilir
    uint32_t allowed = 0;  // Gardi'nin verdiği izinler; çekirdek anlamına bakmaz
};

class Store { // her iş parçacığından
public:
    explicit Store(const std::filesystem::path& file);

    const Key& secret() const { return m_secret; }
    const Key& own() const { return m_public; }
    std::vector<Peer> peers() const;
    std::optional<Peer> find(const Key& key) const;
    bool put(const Peer& peer); // ekler ya da değiştirir; diske yazılamadıysa false (bellekte de değişmez)
    bool remove(const Key& key);
    bool saved() const { return m_ok; } // kimlik diske yazılabildi; yazılamadıysa eşleşme kalıcı olmaz
    bool wasBroken() const { return m_broken; }

private:
    bool load();
    bool save(const std::vector<Peer>& peers) const;

    std::filesystem::path m_file;
    mutable std::mutex m_lock;
    Key m_secret{}, m_public{};
    std::vector<Peer> m_peers;
    bool m_ok = false, m_broken = false;
};

} // namespace gardi
