#pragma once

#include "Reach.h"
#include "Station.h"

#include <windows.h>

#include <set>

// Ana bilgisayarın faresini ve klavyesini burada kullanır. Yönetici olarak açılmış pencerelere ve Windows'un izin ekranına
// uzanamaz: Windows buna izin vermez.
class Hands {
public:
    ~Hands() { release(); }

    void act(const gardi::Key& from, const std::string& line, const std::function<void(const std::string&)>& reply); // Station'ın iş parçacıklarından
    void drop(const gardi::Key& from); // bağlantı koptu
    void release();                    // basılı ne varsa bırakır
    static std::string screen();       // bu bilgisayarın ekranı, ana bilgisayara söylenecek satır

private:
    void enter(const gardi::Act& a);
    bool move(const gardi::Act& a); // true: geldiği kenardan çıktı
    void button(int which, bool down);
    void key(int vk, int scan, bool extended, bool down);
    void letGo(); // m_lock altında
    void put();

    std::mutex m_lock;
    std::optional<gardi::Key> m_from; // şu an kullanan
    gardi::Desk m_desk;
    int m_side = 1;
    bool m_window = false; // uzak ekran penceresinden
    double m_dpi = 96, m_x = 0, m_y = 0;
    gardi::Spot m_put;
    int64_t m_putAt = 0, m_since = 0;
    gardi::Push m_push{24, 0};
    std::set<int> m_buttons;
    std::set<std::array<int, 3>> m_keys; // vk, tarama, ek
    std::optional<DWORD> m_mouseKeys;    // faresi olmayan bilgisayarda imleç görünsün diye değiştirilen ayarın eskisi
};
