# Protokol

Sürüm 1. TCP ve UDP 47610. Sayılar küçük uçlu, metinler UTF-8 ve önünde 16 bit uzunlukları var.

Kendi şifreleme yöntemimiz yok, yayımlanmış iki protokol kullanılıyor:

- **CPace** (draft-irtf-cfrg-cpace-21, CPACE-X25519-SHA512): altı haneli koddan güçlü bir ortak anahtar çıkarır.
- **Noise** (sürüm 34, `Noise_XX_25519_ChaChaPoly_BLAKE2b`, eşleşirken `XXpsk3`): her bağlantıda yeni anahtarlar, iki tarafın
  kalıcı kimliğinin kanıtı.

İkisi de `tests/crypto.cpp`'de yayımlanmış resmî değerlerle sınanır.

## 1. Bulma (UDP)

Arayan, kablo saydığı her ağ kartında IPv4 yayınıyla ve `ff12::6761:7264:6c6b` grubuyla sorar: 16 baytlık rastgele bir sayı ve
aradığı her tanıdık için `BLAKE2b(ortak sır, "ariyorum" + sayı)`. Dinleyen yalnızca kendi işaretini tanırsa ya da eşleşme ekranı
açıksa cevap verir. Cevap sorudan uzun olmaz.

Buradaki hiçbir şey kimlik kanıtı değildir; yalnızca nereye bağlanılacağını söyler.

Arayan dinlemez: soketini bir kapıya bağlamaz, yalnızca gönderdiği sorunun cevabını alır.

## 2. Selamlaşma (TCP)

Altı bayt: `GRDL`, sürüm, kip (1 bağlan, 2 eşleş). Dinleyen aynı biçimde cevap verir; son bayt sonuçtur (0 tamam, 1 başka sürüm,
2 eşleşme kapalı, 3 meşgul). İki tarafın dedikleri el sıkışmasının özetine girer: araya giren biri sürümü ya da kipi değiştiremez.

## 3. Eşleşme

1. Arayan: 16 baytlık görüşme numarası ve CPace payı
2. Dinleyen: CPace payı
3. Arayan: kodu bildiğinin kanıtı
4. Dinleyen: kanıt tuttuysa kendi kanıtı, tutmadıysa boş
5. Noise XXpsk3; psk, CPace anahtarından türetilir
6. İki taraf `Hello` der; arayan kaydeder ve `Paired` der, dinleyen kaydeder ve geri söyler

Kanıtı önce arayan verir. Yanlış deneme böylece sayılabilir, deneyen de kendi kodunun yanlışlığından başka bir şey öğrenmez. Üç
yanlışta kod değişir, beşinci koddan sonra ekran kapanır: rastgele deneyen birinin şansı en çok 15 / 1 000 000.

## 4. Bağlantı

Noise XX. Arayan, dinleyenin kimliği beklediği değilse kendi kimliğini söylemeden kapatır. Dinleyen tanımadığı birine
bunu şifreli olarak söyleyip kapatır.

Sonraki her mesaj: 16 bit uzunluk, ChaCha20-Poly1305 ile şifreli içerik. İçeriğin ilk baytı türüdür (`src/Protocol.h`).
Bilinmeyen tür atlanır. İki saniye söyleyecek bir şeyi olmayan `Ping` der; yedi saniye ses gelmezse bağlantı kopmuş sayılır.

## 5. Dosya

Gönderen listeyi verir (`Offer`), alan dosyaları tek tek ister (`Want`: hangi dosya, hangi bayttan sonra), gönderen parçaları
(`Data`) ve sonunda BLAKE2b-256 özetini yollar (`FileEnd`), alan sonucu bildirir (`Done`).

Alan taraf istediği için sürdürme kendiliğinden gelir: bağlantı yeniden kurulunca aynı liste aynı numarayla önerilir, alan yalnızca
eksikleri ister. Gelenler hedefteki gizli `.gardi-<numara>` klasöründe birikir, hepsi bitince yerine konur.

Karşıdan gelen yollar: hedefin dışına çıkan, sürücü ya da aygıt adı taşıyan, Windows'un değiştireceği (sonu nokta ya da boşluk) hiçbir ad
kabul edilmez.

## 6. Misafir Gardi

Eşleşilen arayan, `surum-<16 onaltılık hane>` adlı bir klasörü `Package` türüyle gönderir; hane içeriğinin özetidir. Karşılayıcı
içinde `Gardi.exe` varsa yerine koyar, `Hello`'da o özeti söyler (arayan aynıysa bir daha göndermez) ve bağlı kaldıkça
`Gardi.exe --misafir` çalıştırır. İki Gardi, başlığı `gardi` olan `Note` mesajlarıyla konuşur; Karşılayıcı bunları misafirin
girişine ve çıkışına satır satır aktarır, ayrıca gelen dosyaları haber verir (`{"op":"paket",…}`).

Misafirin `!` ile başlayan satırları Karşılayıcı'yadır ve öbürüne geçmez: üstüne bırakılan her şey için `!yol <yol>`, sonunda
`!gonder`. Karşılayıcı bunları ana bilgisayara gönderir, misafire `{"op":"yolda","ad":…}` der; ad boşsa gönderilecek bir şey yoktur.

**Eşleşmek, o bilgisayara burada program çalıştırma izni vermektir.** Karşılayıcı bunu kodu gösterirken söyler.

Pakette daha yeni bir `Karsilayici.exe` varsa çalışanın yerine geçer.

## 7. Fare ve klavye

`Input` mesajları, her biri `src/Reach.h`'de anlatılan bir satır. Yalnızca arayan yönetir; dinleyen ancak "geldiği kenardan geri
çıktı" (`don`) ve ekranının boyutunu (`ekran`) söyleyebilir. Dinleyen `gir` duymadan hiçbir şey yapmaz, bozuk ya da sınır dışı satırı atlar, `cik` gelince ya da
bağlantı kopunca basılı tuşları bırakır. Tuşun yeri (tarama kodu) gider, harfini öbür bilgisayarın klavye düzeni verir.

Ana bilgisayarda tuşları dinleyen program ayrıdır (`apps/kumanda`): ağa çıkmaz, geçilmemişken hiçbir tuşu bildirmez.

İki bilgisayar aynı monitördeyse kenar yoktur: `gir 0` ortadan girer, dinleyen `don` demez. Arayan `monitor` satırıyla kendi
girişini söyler; `cik` gelince ya da bağlantı kopunca dinleyen de monitörü oraya verir, çünkü çoğu monitör yalnızca o an gösterdiği
bilgisayarın sözünü dinler.

## 8. Pano

`Clip` mesajları: bütünün boyu, bu parçanın yeri, içerik; en çok 64 MB. Arayan geçerken (`gir`) kendi panosunu yollar, dönünce
`pano` satırıyla dinleyeninkini ister; dinleyen istenmeden göndermez. İki yan da ancak beklediği sırada ve o arada kendisinde yeni
bir şey kopyalanmadıysa panosuna koyar. Biçimler `src/Clip.h`'de; resmin başlığı verisine sığmıyorsa hiçbiri konmaz.

## 9. Klasör eşitleme

`Sync` mesajları: eşitlemenin numarası, soru türü, soru sayısı, son parça mı, içerik. Arayan yönetir; dinleyen yalnızca kendi
seçtiği klasörde sorulanı söyler (`List`, `Hashes`) ve isteneni yapar (`Give`, `Apply`). Dosyalar `Sync` türünde olağan taşımayla
gider, klasörün içindeki gizli `.gardi-gelen`'de birikir ve ancak hedefte **beklenen hâl duruyorsa** yerine konur; bu arada değişmiş
dosyaya dokunulmaz. Karar kuralları `src/Tree.h`'de, sınaması `tests/tree.cpp`'de.

Dinleyen klasörünü değiştirince numarası da değişir: arayan eski hâle bakıp silme yapmaz, iki klasörü birleştirir.

## 10. Ekran

`Screen` mesajları. Arayan açar (`Open`: oturum, penceredeki yer), dinleyen H.264 kareleri yollar; arayan çözdüğü her kareyi söyler
(`Seen`) ve yolda en çok iki kare olur: yetişilemezse kare atlanır, gecikme birikmez. Hiçbir kare kaybolmadığı için baştan
çözülebilen yalnızca ilkidir; çözücü takılırsa yenisi istenir (`Again`). İmleç ayrıca gider. Yalnızca dinleyen ekranını verir,
bakıldığını kendi penceresinde ve bildirim alanında söyler.

Pencerenin içinden kullanınca `Input` satırları gider: `pencere` ile başlar, `yer` imlecin noktasını söyler, `cik` ile biter. Ayrıntısı `src/Screen.h`'de.

## Neye karşı korur, neye karşı korumaz

| | |
|---|---|
| Ağı dinleyen | Dosyaları, adları, kimin kiminle eşleştiğini göremez. Trafiğin varlığını ve boyunu görür. |
| Eşleşirken araya giren | Kodu bilmiyorsa bir denemede bir kod tahmin edebilir. |
| Sonradan araya giren | Kalıcı kimlikler sabitlendiği için iki tarafın yerine de geçemez. |
| Aynı ağdaki yabancı | Eşleşme kapalıyken cevap alamaz. Kapının açık olduğunu bağlanmayı deneyerek anlayabilir. |
| **Eşleşilmiş bilgisayar** | Dosya gönderebilir; hedef klasörün dışına yazamaz, var olanı ezemez. Gönderdiği dosyanın zararsız olduğunu kimse denetlemez. Dinleyende Misafir Gardi olarak program da çalıştırabilir, faresini, klavyesini ve panosunu kullanabilir, ekranını görebilir. |
| **Bu bilgisayarda çalışan başka bir program** | Aynı kullanıcıyla çalışıyorsa kimliği okuyabilir; buna karşı koruma yok. |
