#pragma once

#include <optional>
#include <string>
#include <vector>

// Monitörün hangi girişi gösterdiği (DisplayPort, HDMI…): kablodan DDC/CI ile sorulur ve değiştirilir, MCCS standardının 0x60
// ayarı. Bir çağrı yarım saniyeyi, listeleme birkaç saniyeyi bulabilir: arayüzün iş parçacığından çağrılmamalı.
//
// Çoğu monitör yalnızca o an gösterdiği bilgisayarın sözünü dinler. Bu yüzden geri dönüşü iki yan da ister (Karşılayıcı da).
namespace gardi::monitor {

struct Brand { // EDID'den: aynı monitörü iki bilgisayarda da tanımak için
    int maker = 0, model = 0;
    bool operator==(const Brand& o) const { return maker == o.maker && model == o.model; }
};
struct Info {
    std::string id;          // Windows'un o monitöre verdiği yol; takılı olduğu girişe göre değişebilir
    std::string name;        // "DELL U2720Q"
    Brand brand;
    std::vector<int> inputs; // girişlerinin kodları; söylemiyorsa boş
    std::optional<int> now;  // gösterdiği giriş
};

std::vector<Info> list(bool inputs = true); // giriş değiştirmeyi bilenler; inputs: girişlerini de sor (yavaş)
bool show(const std::string& id, int input);
bool showOn(const Brand& brand, int input); // o markadakinde; tek monitör varsa markaya bakmaz

std::string inputName(int code);                    // 0x11 -> "HDMI 1"
std::vector<int> usualInputs();                     // monitör söylemezse denenecekler
std::vector<int> readInputs(const std::string& capabilities); // "(…vcp(02 60(0F 11 12) 62…)…)"
std::optional<Brand> readBrand(const std::string& path);      // "\\?\DISPLAY#GSM5B7F#…"

} // namespace gardi::monitor
