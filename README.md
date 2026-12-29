# gardi-link

[Gardi](https://github.com/ahdude00/DesktopMascot)'nin iki bilgisayar arasında gidip gelmesini sağlayan bağlantı çekirdeği.
Kabloyla bağlı bilgisayarı bulur, altı haneli bir kodla eşleşir, dosyaları şifreli bir bağlantıdan taşır.

Qt'siz, saf C++17. Gardi bunu submodule olarak alır; ayrıca kurulması gereken bir kütüphane yoktur.

## Neler var

- **Yön:** Ana bilgisayar yalnızca arar, öbürü dinler. Windows'ta dinlemek yönetici izni istediği için ana bilgisayarda hiçbir
  izin gerekmez.
- **Bulma:** Yalnızca doğrudan kabloda sorar; ağa bağlı kartlara, VPN'e ve kablosuza karışmaz. Eşleşme ekranı kapalı olan bilgisayar, onu
  tanımayan kimseye cevap vermez.
- **Eşleşme:** Kod tek kullanımlıktır, beş dakika geçerlidir, üç yanlışta değişir. Ağı dinleyen kodu sonradan deneyerek
  bulamaz.
- **Dosya:** Klasörler ve çok sayıda dosya; kopunca kaldığı yerden sürer, her dosyanın özeti denetlenir, var olanın üstüne
  hiçbir zaman yazılmaz.
- **İki yöne:** Öbür bilgisayardan da gönderilir: misafirin üstüne, Karşılayıcı'nın penceresine bırakarak ya da **Gönder > Gardi** ile.
- **Klasör eşitleme:** Seçilen klasör iki bilgisayarda aynı kalır; iki yönlü ya da tek yönlü. Üstüne yazılan ve silinen otuz gün
  `.gardi-eski`'de durur, iki yanda da değişmiş dosyanın ikisi de kalır, beklenmedik çok silme sorulur.
- **Misafir Gardi:** Ana bilgisayardaki Gardi kendi programını yollar, Karşılayıcı onu açar ve ikisinin haberlerini taşır.
  Paket yalnızca eşleşilen bilgisayardan alınır; bağlantı kopunca misafir kapanır.
- **Fare ve klavye:** Ana bilgisayarın ekranının, öbür bilgisayardan yana olan kenarına (dört yandan biri) dayanınca imleç oraya geçer (`GardiKumanda.exe`, yalnızca
  açılınca çalışır). `Ctrl+Alt+Esc` her durumda geri getirir. Yönetici pencerelerine ve Windows'un izin ekranına uzanamaz.
- **Pano:** Kopyalanan metin ve resim fareyle birlikte geçer, yalnızca geçilen bilgisayara. Parola yöneticilerinin gizli
  işaretlediği gitmez; kopyalanan dosyalar daha geçmiyor.
- **Aynı monitör:** İki bilgisayar aynı monitöre bağlıysa `Ctrl+Alt+Enter` monitörün girişini, fareyi ve klavyeyi birlikte
  geçirir (DDC/CI). Monitörün bunu desteklemesi ve ayarlarında açık olması gerekir.
- **Uzak ekran:** Öbür bilgisayarın ana ekranı burada bir pencerede. H.264, Windows'un kendi çeviricisiyle; yetişilemezse kare
  atlar, geride kalmaz. Şimdilik yalnızca görüntü.
- **Birden çok bilgisayar:** Ana bilgisayar istediği kadarıyla eşleşir.

## Daha olmayanlar

Uzak ekranda fare ve klavye, yönetici pencereleri.

Gönderen program kapanırsa yarım kalan gönderme unutulur; yeniden gönderilince baştan başlar.

## Deneme

Programlar GitHub'daki her derlemenin (Actions) çıktısında, `gardi-link-windows` adıyla durur. İmzasızdırlar: Windows ilk
açılışta uyarabilir (**Ek bilgi → Yine de çalıştır**).

**İkinci bilgisayar:** `Karsilayici.exe`'yi aç, **Başla** de, Windows'un sorusunu onayla. Bir kod gösterir. Kendini
`%LOCALAPPDATA%\Programs\GardiKarsilayici` klasörüne kopyalar, güvenlik duvarına yalnızca aynı ağdaki bilgisayarlar için bir
izin ekler ve Windows ile başlar. Gelenler `İndirilenler\Gardi` klasörüne konur. Penceresindeki **Kaldır** bunları geri alır.

**Ana bilgisayar:** `gardi-link.exe`'nin klasöründe bir komut istemi aç:

```bat
gardi-link ara
gardi-link gonder "C:\bir\klasor"
gardi-link bekle
```

`ara` kabloda bulamazsa `gardi-link --her-yer ara` bütün ağlarda sorar.

## Derleme

```bash
cmake -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Linux'ta kütüphane, komut satırı aracı ve sınamalar derlenir; `-DGARDI_LINK_SANITIZE=adres` bellek, `=is` yarış denetimi ekler.

## Kullanma

`src/Station.h` tek giriş kapısıdır:

```cpp
gardi::Station::Options o;
o.data = ...;    // kimliğin durduğu klasör
o.name = "Kasa";
o.folder = [](gardi::Cargo) { return indirilenler; };
gardi::Station::Events e;
e.linked = [](const gardi::Linked& l) { /* arka plandaki bir iş parçacığından çağrılır */ };
gardi::Station station(o, e);
```

Protokolün ayrıntısı ve neye karşı koruyup neye karşı korumadığı: [docs/protokol.md](docs/protokol.md).

Şifreleme [Monocypher](https://monocypher.org) 4.0.2 ile yapılır (`third_party/monocypher`, BSD-2 ya da CC-0).
