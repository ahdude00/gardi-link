#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// İmlecin bir bilgisayardan öbürüne geçmesinin hesabı: kenarlar, dayanma, iki yanın konuştuğu satırlar. Windows'a dokunmaz.
//
// Yanlar: -1 sol, 1 sağ, -2 üst, 2 alt; 0: aynı monitör, kenarı yok, ortadan girer ve kısayolla dönülür. "Yer", o yandaki kenar boyunca 0..65535: yukarıdan aşağı ya da soldan sağa.
//
//   ana -> öbür   gir <yan> <yer> <dpi>    ana bilgisayarın o yanından geçti; yer: öbür bilgisayarın kenarında
//                 pencere                  uzak ekran penceresinden kullanıyor: imleç yerinde kalır, kenardan çıkmaz
//                 yer <x> <y>              imleç ana ekranın bu noktasına (yalnızca "pencere"den sonra)
//                 m <dx> <dy>              fare, ana bilgisayarın pikseliyle
//                 b <1..5> <0|1>           düğme: sol, sağ, orta, yandakiler
//                 t <dikey> <yatay>        tekerlek (120 bir tık)
//                 k <vk> <tarama> <ek> <0|1>   tuş
//                 pano                     döndü: oradaki son kopyayı ister (yalnızca bu istenince gönderilir)
//                 monitor <kod> <üretici> <model>   "gir 0" ile birlikte: dönünce monitör bu girişe geri verilsin (Monitor.h)
//                 cik                      ana bilgisayar vazgeçti: basılı ne varsa bırakılır
//   öbür -> ana   don <yer>                geldiği kenardan geri çıktı
//                 ekran <en> <boy> <dpi>   ekranlarının bütünü; bağlanınca ve değişince
//   Kumanda -> Gardi, "gir"den hemen önce:   kim <numara>
namespace gardi {

struct Act {
    enum What { Enter, Move, Button, Wheel, Key, Leave, Back, Screen, Who, Clip, Monitor, Window, At } what = Leave;
    int a = 0, b = 0, c = 0, d = 0; // satırdaki sırayla
};
std::optional<Act> readAct(const std::string& line); // bozuk ya da sınır dışıysa boş
std::string write(const Act& act);

struct Spot {
    int x = 0, y = 0;
};
struct Box { // sağ ve alt dahil değil
    int l = 0, t = 0, r = 0, b = 0;
};

class Desk { // bilgisayarın ekranları
public:
    Desk() = default;
    explicit Desk(std::vector<Box> screens);

    bool empty() const { return m_screens.empty(); }
    const Box& all() const { return m_all; }
    Spot nearest(double x, double y) const;       // en yakın ekranın içindeki piksel
    double beyond(int side, double x, double y) const; // o yandaki son ekranı ne kadar aştı; yanında ekran varsa 0
    bool corner(int side, double x, double y) const;   // o kenarın ucuna çok yakın: kapatma düğmesi, masaüstünü göster
    int level(int side, Spot at) const;
    Spot entrance(int side, int level) const;     // o yanın kenarı

    // ---- yanında duran başka bir bilgisayarın ekranı (bu bilgisayarın pikselleriyle)
    std::optional<int> cross(int side, double x, double y, const Box& other) const; // kenarın tam orasında o varsa: onun kenarındaki yer
    Spot back(int side, int level, const Box& other) const; // oradan dönünce
    Box snap(const Box& other) const; // en yakın boş kenara yapıştırır, uçlar ve ortalar yakınsa hizalar

private:
    const Box& at(double x, double y) const;

    std::vector<Box> m_screens;
    Box m_all;
};

// Kenara değmek yetmez, dayanmak gerekir: hızla kaydırıp duran el öbür bilgisayara geçmez
class Push {
public:
    Push(double much, int64_t least)
        : m_much(much)
        , m_least(least)
    {
    }
    bool add(double beyond, int64_t ms); // beyond > 0 iken; true: geçti
    void reset() { m_sum = 0; }

private:
    const double m_much;
    const int64_t m_least;
    double m_sum = 0;
    int64_t m_from = 0, m_last = 0;
};

} // namespace gardi
