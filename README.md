<div align="center">

# Vetra

**Windows 10 & 11 için yerel, ultra hafif ve kişiselleştirilebilir masaüstü dock’u.**

[![Platform](https://img.shields.io/badge/Windows-10%20%2F%2011%20(x64)-0078D6?style=flat-square&logo=windows)](https://github.com/kbudak/Vetra)
[![Language](https://img.shields.io/badge/C%2B%2B-20-00599C?style=flat-square&logo=cplusplus)](https://github.com/kbudak/Vetra)
[![Graphics](https://img.shields.io/badge/UI-Win32%20%2B%20Direct2D%20%2B%20DirectWrite-111827?style=flat-square)](https://github.com/kbudak/Vetra)
[![Widgets](https://img.shields.io/badge/Widget%20Katalo%C4%9Fu-84%20Widget-2FD36B?style=flat-square)](https://github.com/kbudak/Vetra)
[![Portable](https://img.shields.io/badge/Kurulum-Tek%20EXE%20%C2%B7%20Ta%C5%9F%C4%B1nabilir-8B5CF6?style=flat-square)](https://github.com/kbudak/Vetra)

</div>

---

## Vetra Nedir?

**Vetra**, Windows’un varsayılan görev çubuğunun yerini alabilen, tamamen yerel **C++20 / Win32 / Direct2D / DirectWrite** ile yazılmış modern bir masaüstü dock’udur. Electron, WebView veya harici bir çalışma zamanı gerektirmez; tek bir taşınabilir `Vetra.exe` (~2,3 MB) olarak çalışır, yönetici izni veya kurulum istemez.

Sadece uygulama başlatmakla kalmaz; **84 modüler widget**, **yerel Denetim Merkezi**, **HD Gizli Simgeler ve panel içi sağ tık menüsü**, **evrensel Windows Atlama Listeleri (Jump Lists)**, **canlı CPU/RAM/sıcaklık telemetrisi** ve **yapay zekâ kota takibi** ile masaüstünü tek bir akıcı şeritte toplar.

---

## Öne Çıkan Özellikler

### Cam Estetiği, Temalar ve Çoklu Monitör
- **5 tema:** **Liquid Glass**, **Buzlu cam**, **Beyaz**, **Siyah** ve dock zeminini gizleyip bağımsız siyah kartlar bırakan **Çerçevesiz** tema.
- **Canlı özelleştirme:** Cam temalarında doğrudan sürüklenebilir veya tekerlekle ayarlanabilir **Cam tonu (0–100)** ve özel **Vurgu rengi**.
- **Akıcı yay animasyonları:** Ekran yenileme hızına uyarlanan (≤90 Hz tam bölenli) kritik sönümlü yaylar, simge dalga ölçeklemesi ve başlatma sıçraması (Windows animasyon tercihi kapalıysa anlık geçiş).
- **Tüm monitörlerde eşzamanlı dock:** Bağlı tüm ekranlarda ortak düzeni paylaşır; paneller tıklanan ekranda açılır ve tam ekran uygulamalar yalnızca bulundukları monitörün dock’unu gizler.

### Masaüstü Dostu Görünürlük Modları
**Görünüm → Dock görünürlüğü** üzerinden üç mod arasında anında geçiş yapabilirsin:
- **Sabit göster:** Dock’u seçili kenarda sürekli görünür tutar; büyütülen pencereler dock’un arkasına uzanabilir.
- **Kenar ile aç:** İmleç ekran kenarına geldiğinde dock’u yumuşakça açar, ayrılınca gizler.
- **Yer ayır:** Büyütülen pencerelerin (Chrome, VS Code, Dosya Gezgini vb.) dock’un arkasına girmesini engelleyecek çalışma alanını her monitörde ayırır — bunu masaüstüne `SPIF_SENDCHANGE` yayını göndermeden sessiz `SPI_SETWORKAREA` ile yaptığı için **masaüstü simge düzenini bozmaz**.
- **Güvenli görev çubuğu yönetimi:** Vetra çalışırken Windows görev çubuğunu gizler (isteğe bağlı olarak **Görünüm → Windows görev çubuğunu gizle** üzerinden kapatılabilir). Normal çıkışta veya beklenmedik kapanmada izleyici süreç (`--restore-taskbar`) görev çubuğunu Vetra açılmadan önceki son Windows ayarına (`ABS_AUTOHIDE` durumu dahil) otomatik olarak geri yükler.

### Akıllı Uygulama Şeridi ve Evrensel Jump List Desteği
- **Özgür sürükle-bırak düzeni:** Widget’ları, sabit uygulamaları ve açık pencereleri dock üzerinde birbirlerinin arasına serbestçe sürükleyebilir; masaüstünden, Gezgin’den veya Başlat’tan uygulama / `.lnk` kısayolu bırakarak sabitleyebilirsin (**Windows sabitlerini al** dahil).
- **Evrensel Windows Atlama Listeleri (Jump Lists):** Dock’taki herhangi bir uygulamaya (hem mevcut hem de sonradan kuracağın tüm Win32 ve MSIX/UWP uygulamalarına) sağ tıkladığında Windows görev çubuğundaki gerçek görevler, sabitlenenler ve son kullanılanlar kendi simgeleriyle görünür:
  - *Chrome:* Yeni pencere, Yeni Gizli pencere, En çok ziyaret edilenler (site favicon’larıyla), Son kapatılanlar
  - *Outlook:* Yeni İleti, Yeni Etkinlik, Takvim Aç
  - *ChatGPT / Codex:* Yeni sohbet, Yakın zamanlı sohbetler
  - *VS Code / Antigravity IDE:* New Window, Recent Folders, son dosyalar
  - *Dosya Gezgini:* Sabitlenenler ve Sık kullanılan klasörler
  - *Windows Terminal:* Kurulu tüm kabuk profilleri
  - Alt bölümde **Dock’a sabitle / kaldır**, **Pencereye geç / Uygulamayı aç** ve açık pencereler için **Pencereyi kapat / Tüm pencereleri kapat (N)** yer alır.
- **Tüm uygulamalar için canlı pencere önizlemesi:** İmleci dock üzerindeki herhangi bir açık uygulama simgesinin (Chrome, Netflix, Outlook, Dosya Gezgini, Claude, ChatGPT, Antigravity veya sabitlenmemiş pencereler) üzerinde bekletince küçültülmüş olanlar dahil tüm pencerelerin gerçek içeriği canlı Windows DWM küçük resimleri (`DwmRegisterThumbnail`) ve kart üzeri kapatma (`×`) düğmesiyle gösterilir; uygulamalar arasında gezerken önizleme gecikmesiz geçiş yapar. Tek pencereli uygulamalara tıklamak anında odak/küçültme yapar, çok pencereli uygulamalarda seçim panelini açar. Chrome pencereleri açılma sırasına göre soldan sağa dizilir.

### Yerel Denetim Merkezi, Windows Durum Alanı ve Sıfır Titremeli Gizli Simgeler
- **Windows Durum Alanı:** Mikrofon, klavye dili, ağ, ses, pil, saat/tarih ve bildirim zili ayrı dock öğeleridir. Göstergeler, Gizli simgeler, Denetim Merkezi ve Masaüstü şeridi dock’un ortak yüzeyinde çizilir. **Dock’u düzenle** modunda bunları widget’ların ve uygulamaların arasına sürükleyebilir, kırmızı **−** ile kaldırabilir, **+ → Widget kataloğu** ile yeniden ekleyebilirsin. **Ayarlar → Durum alanı** sekmesindeki anahtarlar etkin profildeki aynı öğeleri yönetir.
  - **Mikrofon göstergesi:** Bir uygulama mikrofonu aktif kullandığında canlı turkuaz renge ve nokta işaretine döner, susturulduğunda kırmızı çarpılı simge gösterir. Sol tık **Mikrofon** panelini (aktif kayıt yapan uygulama adı, hızlı susturma, giriş aygıtı seçici ve gizlilik/ses ayarları), sağ tık anlık susturmayı çalıştırır. İsteğe bağlı olarak **yalnızca kullanımda göster** modu açılabilir.
  - **Klavye dili (`TR`, `EN` vb.):** Etkin pencerenin klavye düzenini canlı takip eder (aynı dilde birden fazla düzen varsa `Q`/`F`/`US` alt etiketiyle). Sol tık yüklü düzenleri listeleyen **Klavye dili** seçici panelini açar; sağ tık veya fare tekerleği bir sonraki düzene anında geçer.
  - **İnternet bağlantısı, Ses ve Pil:** Keskinleştirilmiş Ethernet (kablolu monitör/fiş), Wi-Fi, uçak modu veya çevrimdışı durum simgesi tıklanınca yalnızca **İnternet** panelini (Ethernet durumu, Wi-Fi anahtarı ve yakındaki/kayıtlı ağlar); ses simgesi tıklanınca yalnızca **Ses** panelini (canlı sürüklenebilir/tekerlekli ses kaydırıcısı ve çıkış aygıtı seçici; sağ tık susturma, dock üzerinde fare tekerleğiyle ±%4 ses ayarı); pil simgesi tıklanınca **Pil ve güç** panelini açar.
  - **Saat, tarih ve yerel Bildirim Merkezi:** İki satırlı Windows saat/tarih bloğu ve canlı rozetli bildirim zil düğmesi tıklanınca Windows’un kendi paneli yerine **Vetra’nın yerel Bildirim Merkezi** açılır: canlı Windows bildirimleri (`wpndatabase.db` + uygulama simgeleri, tek tek kapatma ve **Tümünü temizle**), **Rahatsız Etmeyin** modu anahtarı (`WNF`), daraltılabilir **Mini Takvim** ve doğrudan Vetra Pomodoro motoruna bağlı **Odaklanma** oturumu (`− / + / ▶ Odaklanma`). Sağ tık ilgili Windows ayarlarını açar.
- **Denetim Merkezi:** Dock’a bitişik iki sayfalı panelde **Wi-Fi** (canlı ağ taraması ve kayıtlı profiller), **Bluetooth** (A2DP Stereo + HFP `ContainerId` eşleştirmeli doğrudan ses bağlantısı ve varsayılan çıkış geçişi), **Uçak modu**, **Enerji tasarrufu**, **Gece ışığı**, **Mobil etkin nokta**, **Yansıt** (çoklu ekran düzenleri), **Erişilebilirlik** (7 yerel anahtar), **Yakın paylaşım**, **Ses çıkışı seçici** ve **canlı Medya kartı** (Windows SMTC oynat/duraklat, ileri/geri veya ±10 sn sarma) tek panelde çalışır.
- **Gizli simgeler (`^`):** Windows görev çubuğunda ve taşma alanında kayıtlı aynı uygulama Vetra’da bir kez görünür. Sabit uygulama simgelerinde kurulu uygulamanın simgesi, durum göstergelerinde ise varsa canlı simge kullanılır. Sağ tık, imleci yerinden oynatmadan uygulamanın bağlam menüsünü açar. Vetra menüyü okuyamazsa **Windows menüsünü aç** üzerinden yerel bildirim alanına geçebilirsin. **F5** simgeleri yeniler. Simge toplama ve menü okuma arka planda çalışır.
- **Masaüstünü göster (`|`):** Katalogdaki **Masaüstü şeridi** tüm açık pencereleri aşağı alır veya geri getirir. **Gizli simgeler** düğmesiyle birlikte dock’ta taşınabilir, kaldırılabilir ve yeniden eklenebilir.

---

## 84 Widget’lık Katalog ve Profiller

Her widget her profilde kullanılabilir; **Geliştirici**, **Satıcı**, **Kurucu** ve **Öğrenci** profilleri farklı düzen ve görev/not setlerini saklar.

| Kategori | Öne Çıkan Widget’lar |
| --- | --- |
| **Sistem & Donanım** | **Sıcaklık** (canlı PDH termal sensör `°C`, Görev Yöneticisi uyumlu `% Processor Utility` CPU yükü ve RAM), **Sistem**, **İşlemci**, **Bellek**, **Ağ trafiği**, **Depolama**, **Pil**, **Hızlı Kontroller**, **Denetim Merkezi** |
| **Yapay Zekâ** | **AI Limitleri** (ikili & üçlü: Claude, Codex, Antigravity), **ChatGPT Kullanımı** (canlı `codex app-server` + yerel oturum yedeği), **Gemini Kullanımı** (`agy` CLI canlı kota + yerel CLI), **Claude Kullanımı / Plan**, **OpenCode Kullanımı / Plan** (`opencode.db`), **Cursor**, **Grok**, **GLM**, **DeepSeek Bakiye** |
| **Üretkenlik & Zaman** | **Saat**, **Analog saat**, **Segment saat**, **Yaprak saat (Flip)**, **Dünya saati**, **Takvim**, **Bugün**, **7 Gün**, **Gün çizelgesi**, **Ekran süresi** (7 günlük geçmiş), **Pomodoro** (süre çerçeveli), **Sayaç**, **Kronometre**, **Görevler**, **Notlar**, **Gün / Ay / Yıl ilerlemesi**, **Döviz** (Frankfurter), **WhatsApp** |
| **Medya & Ses** | **Ses** (dock üzerinde 1:1 sürüklenebilir/tekerlekli mavi kaydırıcı), **Mikrofon**, **Medya**, **Medya Kompakt**, **Medya Mini**, **Medya Çubuğu** |
| **Hava Durumu** | Anlık durum, **Saat ve hava**, **Saatlik tahmin**, **3 Günlük tahmin**, **Hava ayrıntıları**, **Güneş saatleri** ([Open-Meteo](https://open-meteo.com/en/docs), API anahtarı gerekmez) |
| **Piyasalar & Analiz** | **Kripto** (Binance, anahtarsız), **Hisse grafiği & Takip listesi** (Twelve Data), **GitHub Aktivitesi** (anahtarsız katkı ızgarası), **Stripe Grafiği**, **DataFast Grafiği**, **X Profili**, **Git dalı**, **Satış / Büyüme** |
| **Uygulama & Araçlar** | **Başlat** (sürüklenebilir widget), **Uygulamalar**, **Açık pencereler**, **Son kullanılanlar**, **Ara ve aç**, **Komutlar**, **Ekran yakalama**, **Geri Dönüşüm Kutusu**, **Masaüstünü göster** |

---

## Hızlı Başlangıç ve Kaynaktan Derleme

### Gereksinimler
- **İşletim Sistemi:** Windows 10 (1607+) veya Windows 11 (x64)
- **Derleme Araçları:** Visual Studio veya Visual Studio Build Tools (**Desktop development with C++** iş yükü + C++/WinRT başlıklarını içeren Windows SDK)

### Derleme ve Çalıştırma

```powershell
git clone https://github.com/kbudak/Vetra.git
cd Vetra
./build.ps1
```

Derleme `build\Vetra.exe` dosyasını üretir ve varsayılan olarak uygulamayı otomatik yeniden başlatır (`./build.ps1 -NoLaunch` yalnızca derleme yapar). Ek kurulum veya DLL kopyalaması gerekmez.

> İstersen **Ayarlar → Genel** üzerinden **Windows ile başlat** seçeneğini açabilirsin.

---

## Temel Etkileşimler ve Kısayollar

| Etkileşim | Davranış |
| --- | --- |
| **Sol tık (V simgesi)** | Vetra ayar panelini (Studio) açar |
| **Sağ tık (dock boş alan)** | Dock menüsünü açar (**Dock’u düzenle**, **Widget’lar…**, **Ayarlar**, **Görev Yöneticisi**, **Vetra’yı kapat**) |
| **Sağ tık (uygulama simgesi)** | Uygulamanın Windows Jump List görevlerini, sabitleme ve pencere kapatma menüsünü açar |
| **Basılı tutup yatay sürükleme** | Widget’ları, sabit uygulamaları ve açık pencereleri yeniden sıralar (**Esc** iptal eder) |
| **V simgesinden veya dikey dışarı sürükleme** | Dock’u üst/alt kenara ve sol/orta/sağ hizalamaya taşır |
| **Fare tekerleği** | Ses/Cam tonu kaydırıcılarını, durum alanı ses simgesini ve klavye dilini ayarlar; Katalog, Jump List, Chrome önizlemeleri ve listeleri kaydırır |
| **Tab / Enter / Esc / F5** | Açık panelde gezinir, seçer, kapatır / üst menüye döner; Gizli simgeler ve Chrome önizlemelerinde yeniler |
| **`^`, Durum alanı ve `\|`** | Gizli bildirim simgelerini açar / mikrofon, klavye dili, ağ, ses, pil, saat ve bildirimleri yönetir / Masaüstünü gösterir |

---

## Yapay Zekâ Kota Beslemesi ve İsteğe Bağlı API Anahtarları

- **Otomatik yerel kaynaklar:**
  - **Claude:** Claude Code OAuth kullanım API’si (`~/.claude/.credentials.json`, Windows Kimlik Bilgisi Yöneticisi `Claude Code-credentials*` veya `CLAUDE_CODE_OAUTH_TOKEN` üzerinden `api.anthropic.com/api/oauth/usage`; etkin Claude oturumu algılandığında anında / 20 sn’de bir, boştayken 45 sn’de bir yenilenir; süresi dolan OAuth belirteçleri resmi `claude -p /usage` çağrısıyla otomatik yenilenir ve HTTP `429` yanıtlarında `Retry-After` başlığına uyulur), Claude Desktop kullanım geçmişi (`plan-usage-history.json` — `%LOCALAPPDATA%\Claude-Data\*`, `%APPDATA%\Claude` ve eski MSIX `LocalCache` yolları, 5 sn `mtime` kontrollü) ve yerel `~/.claude/projects` token yedeği.
  - **ChatGPT / Codex:** Resmi `codex app-server` JSON-RPC arayüzü (45 sn, geçici hatada 20 sn yeniden deneme) + `~/.codex/sessions` yerel yedeği.
  - **Antigravity / Gemini:** `%LOCALAPPDATA%\agy\bin` veya `PATH` üzerindeki `agy --print /usage --output-format json` (45 sn, geçici zaman aşımında son bilinen kota korunarak 20 sn yeniden deneme) + `~/.gemini/tmp`.
  - **OpenCode:** Etkin olduğunda `~/.local/share/opencode/opencode.db` (`mtime` kontrollü).
- **Harici JSON beslemesi (`%LOCALAPPDATA%\Vetra\ai_usage.json`):** Herhangi bir betik veya araç bu dosyayı güncellediğinde ilgili kartlar 5 saniye içinde yenilenir (`p1..3` veya `0..1` aralığında `remainingFraction1..3`, `label1..3`, Unix veya ISO-8601 `r1At..3`):
  ```json
  {
    "claude": { "p1": 74, "p2": 62, "r1At": 1795530000 },
    "cursor": { "p1": 85, "p2": 40, "label1": "Auto", "label2": "API" }
  }
  ```
- **API anahtarları:** Twelve Data (`VETRA_TWELVE_DATA_KEY` veya panel), DeepSeek, Stripe ve DataFast anahtarları Windows Kimlik Bilgisi Yöneticisi’nde güvenle saklanır; canlı verisi olmayan kartlar asla sahte örnek veri göstermez (`—`).

---

## Veri Saklama, Performans ve Bilinen Sınırlar

- **Ayarlar ve yerel veriler:** `%LOCALAPPDATA%\Vetra\dock.dat` dosyasında saklanır (eski `%LOCALAPPDATA%\PrismDock\dock.dat` varsa ilk açılışta okunur).
- **Performans mimarisi:** Direct2D G2 yuvarlatılmış dikdörtgen, yay, sparkline, grafik, metin yerleşimi ve cam kenarı fırça önbellekleri; boyut/panel değişiminde `ID2D1DCRenderTarget` ve önbellekli bitmap/fırçaları yok etmeden `BindDC` ile yeniden kullanan (ve açılışta önceden ısıtılan) çizim motoru; animasyon karelerinden önce bekleyen/gönderilen Windows iletilerini (`PeekMessageW`) önceliklendiren giriş döngüsü; açılışta hazır iki şeritli kalıcı arka plan iş parçacığı havuzu (`VetraBgPool` — hızlı yerel görevler ve yavaş ağ/CLI görevleri ayrı şeritlerde, çalışma anında UI üzerinde sıfır `CreateThread` / NT Loader Lock beklemesi); `THREAD_PRIORITY_BELOW_NORMAL` ile öncelik terslenmesi oluşturmayan arka plan ısınma; yalnızca etkin klavye düzenlerini talep anında okuyan tembel `LayoutRegCache`; tamamen arka planda çalışan Core Audio ses/mikrofon, PDH `% Processor Utility`, `GetIfTable2` ağ/hız, disk/Geri Dönüşüm Kutusu/Git dalı, `WlanOpenHandle`, Kimlik Bilgisi Yöneticisi ve `ShellExecuteExW` işlemleri; filtrelenmiş `SetWinEventHook` pencere takibi, değişmeyen boyutta atlanan `DwmUpdateThumbnailProperties` ve ayrı MTA `TrayWorker` + `explorer.exe` kapsamlı `TrayGuard`.
- **Bilinen Windows sınırları:**
  - **Korunan veya erişilebilirlik bilgisi sağlamayan tepsi menüleri** doğrudan Windows bildirim alanında kullanılabilir. Uygulama simgesi yeniden bulunamazsa Windows bildirim alanı açık kalır ve simgeyi oradan seçebilirsin.
  - **Yükseltilmiş ön plan pencerelerinde klavye dili değiştirme** sırasında Windows UIPI sınırı `WM_INPUTLANGCHANGEREQUEST` iletisini engellerse Vetra otomatik olarak `Win + Boşluk` geçişine düşer.
  - **Windows 11 24H2+ canlı Wi-Fi taraması** için Windows Konum izni açık olmalıdır; kapalıysa panel bunu bildirir ve kayıtlı profilleri ayrı gösterir.
  - **WhatsApp bildirim sayısı** paket kimliği ve Windows bildirim izni gerektirir.
  - **Takvim, Satış ve Büyüme** kayıtları yerelde tutulur; bulut senkronizasyonu yoktur.

---

## Proje Yapısı

| Dosya | Sorumluluk |
| --- | --- |
| `main.cpp` | Win32 pencereleri, çoklu monitör yerleşimi, animasyon döngüsü, görünürlük ve giriş olayları |
| `canvas.cpp`, `canvas.h` | Direct2D / DirectWrite çizim motoru ve geometri/fırça/metin/ikon önbellekleri |
| `views.cpp`, `extra_views.cpp` | Dock şeridi, ayar paneli (Studio), widget kataloğu ve Denetim Merkezi görünümleri |
| `tiles.cpp`, `design.h` | Ortak tasarım ölçüleri ve dock/katalog widget kartları |
| `pro_widgets.cpp`, `reference_widgets.cpp` | Yapay zekâ limit/kullanım, PDH CPU Utility & sıcaklık, analiz ve referans widget’ları |
| `app_tools.cpp`, `jump_list.cpp` | Kurulu uygulama listesi, sürükle-bırak sabitleme ve evrensel Windows Jump List okuyucu/çalıştırıcı |
| `system_tray.cpp` | Gizli bildirim simgeleri HD yakalama, sıfır titremeli sağ tık menü okuma ve komut yürütme |
| `shell_taskbar.cpp`, `shell_taskbar.h` | Windows görev çubuğu gizleme/geri yükleme izleyicisi ve masaüstü dostu `Yer ayır` çalışma alanı |
| `widgets.cpp`, `widgets.h`, `radios.cpp` | Açık pencere/ikon yönetimi, Core Audio ses, ağ, Wi-Fi, Bluetooth ve radyo kontrolleri |
| `window_previews.cpp` | Chrome pencerelerinin hover önizleme paneli |
| `data_feeds.cpp`, `productivity.cpp`, `timers.cpp` | Hava durumu, piyasa beslemeleri, gün çizelgesi, döviz, WhatsApp ve Pomodoro/sayaç motoru |
| `model.cpp`, `model.h`, `editor.cpp` | Profil, ayar ve yerel kayıtların kalıcı saklanması ile düzenleme formları |
| `build.ps1`, `Vetra.rc`, `Vetra.manifest`, `Vetra.ico` | MSVC x64 C++20 release derleme betiği ve uygulama kaynakları |

---

## Değişiklik geçmişi

### 2026-12-02
- **Codex canlı limit doğruluğu, etkinlik tabanlı hızlı güncelleme ve ilk açılışta üçlü AI limitlerinin eşzamanlı yüklenmesi:**
  - *Codex Desktop MSIX ikili keşfi (`pro_widgets.cpp`):* `findCodexAppServerCmd()` yalnızca `%APPDATA%\npm`, `PATH` ve `~/.cargo/bin` yollarına baktığı için Microsoft Store / MSIX olarak kurulu **Codex Desktop** (`OpenAI.Codex_*` içindeki `app\resources\codex.exe`) bulunamıyor ve Vetra yalnızca eski `~/.codex/sessions/*.jsonl` kayıtlarına takılıp bayat haftalık/5 saatlik yüzdeleri gösteriyordu. Artık Win32 `GetPackagesByPackageFamily` / `GetPackagePathByFullName` API’si, kullanıcı MSIX kayıt defteri taraması ve çalışan `codex.exe` süreç yolu üzerinden Codex Desktop’ın yerleşik `codex.exe app-server` motoru otomatik bulunur; MSIX sürüm güncellemelerinde önbellek otomatik geçersiz kılınır, zaman aşımı 12 sn’ye çıkarıldı, son satır boru yarışı giderildi ve 5s/haftalık pencere sırası normalize edildi.
  - *Etkinlik tabanlı hızlı yenileme (`pro_widgets.cpp`, `widgets.h`):* `~/.codex` altındaki `state_5.sqlite-wal`, `.codex-global-state.sqlite` ve `session_index.jsonl` değişiklikleri algılandığında canlı `codex app-server` sorgusu hemen tetiklenir (etkin kullanımda 20 sn, boştayken 45 sn, en az 15 sn aralık korumasıyla).
  - *İlk açılışta Claude + Codex + Antigravity eşzamanlı yükleme (`widgets.cpp`, `pro_widgets.cpp`, `main.cpp`):* `VetraBgPool` yavaş şeridi 12 iş parçacığına çıkarıldı, `sampleExtras()` içinde `sampleProWidgets()` hava durumu/piyasa/radyo işlerinden **önce** başlatılacak şekilde öne alındı ve `Antigravity` + `Codex` + `Claude` canlı sorguları aynı anda paralel olarak tetiklenir. Ayrıca son canlı kotalar `%LOCALAPPDATA%\Vetra\ai_live_cache.json` dosyasında (süresi dolan pencereler otomatik `%100`’e devrederek, 24 saatten eski kayıtlar yok sayılarak) saklanır; böylece ilk açılış karesinden itibaren üç sağlayıcı da aynı anda dolu görünür ve arka planda paralel canlı verilerle anında güncellenir.
- **Vetra açıkken bazı uygulamaların ekrana gelmemesi (Kaspersky VPN vb.) ve sistem tepsisi açma düzeltmesi:**
  - *`SW_HIDE` olmadan görev çubuğu gizleme (`shell_taskbar.cpp`, `system_tray.cpp`):* `Shell_TrayWnd` ve `Shell_SecondaryTrayWnd` pencerelerinde `SW_HIDE` çağrılması `IsWindowVisible(Shell_TrayWnd)` sonucunu `FALSE` yaptığı için açılışta görünür görev çubuğu bekleyen uygulamalar (Kaspersky VPN `ksdeui.exe`, Kaspersky Security, çeşitli tepsi/VPN/araç uygulamaları) Vetra kapanana kadar bekleme döngüsünde takılı kalıyordu. Artık görev çubuğu `SW_HIDE` yapılmadan (`WS_VISIBLE` korunarak) boş pencere bölgesi (`SetWindowRgn(0,0,0,0)`), `WS_EX_TRANSPARENT` tıklama geçirgenliği ve `WS_EX_LAYERED` sıfır opaklık ile tamamen görünmez tutulur; Vetra kapandığında veya çökme izleyicisi devreye girdiğinde tüm bölge/stil ve önceki otomatik gizleme durumu (`Vetra.OrigTaskbarState.v1`) eksiksiz geri yüklenir.
  - *Ana uygulama pencerelerinin gizlenmemesi ve tepsi açma yedeği (`system_tray.cpp`):* `guardPopupProc` / `scoreTrayPopup` / `looksLikeImmediatePopup` artık başlık çubuğu, boyutlandırma çerçevesi, simge/ekran kutusu veya `WS_EX_APPWINDOW` taşıyan gerçek uygulama pencerelerini asla bağlam menüsü sanıp ekran dışına (`-4000, -4000`) taşımaz; menü komutu yürütülmeden önce `guardPopupProc` senkron olarak kapatılır ve `pollDeferredTrayUncloak` boşta kalmış `gCloakedMenus` kayıtlarını da kurtarır. Gizli Simgeler (`^`) üzerinden yapılan sol tıklama ve `"Uygulamayı aç"` eylemleri tek tıkla açılmayan tüm tepsi uygulamaları için çift tıklama, mevcut pencereyi öne getirme/ekran dışından kurtarma ve doğrulanmış `.exe` başlatma yedeğiyle güçlendirildi.

### 2026-12-01
- **Gizli Simgeler (`^`) açılıp hemen kapanma hatası düzeltmesi ve daha akıcı menü hover animasyonları:**
  - *Açılıp kapanma yarışı giderildi (`system_tray.cpp`, `main.cpp`):* Taşma penceresi kapatılmadan önce simgeler arayüze yayınlanırken `trayCaptureInFlight` bayrağının erken temizlenmesi ve `dismissOverflowWindow` içindeki genel `SendInput(VK_ESCAPE)` çağrısının odağı alan Vetra paneline sızması sonucu Gizli Simgeler panelinin açılıp anında kapanması düzeltildi. Artık simgeler hemen çizilirken `dismissPending` / `finalizeOnly` iki aşamalı yayınlama ve kısa `trayCaptureGraceUntil` koruması Explorer odak geçişlerinde paneli açık tutar; `VK_ESCAPE` yalnızca taşma penceresine doğrudan `PostMessageW` ile gönderilir.
  - *Akıcı menü hover geçişleri (`main.cpp`, `views.cpp`, `app_tools.cpp`):* Yüksek tazelemeli ekranlarda (120/144 Hz) panel animasyonları tam yenileme hızında çalışır; fare yeni öğeye geçtiğinde ilk kare 1 ms içinde tetiklenir; `advanceViewMotion` giriş/çıkış eğrileri (`22 / 14`) ve düşük yerleşme eşiği (`0.003`) ile tüm buton/satır geçişleri yumuşatıldı. Sağ tık dock menüsü (`ContextMenu`), Gizli Simgeler alt menüleri ve uygulama Jump List menüsü (`AppMenu`) artık satırlar arasında yayla kayan ve giriş/çıkışta yumuşakça solan (`menuHoverY` / `menuHoverH` / `menuHoverAlpha`) ortak seçim kapsülünü kullanır.
- **Gizli Simgeler (`^`) hızlı yükleme ve uygulama geneli performans optimizasyonları:**
  - *Gizli Simgeler ilk açılış ve yenileme hızlandırması (`system_tray.cpp`):* Açılış ısınması (`WarmupTick`, 350 ms) artık `TrayWorker` ve `TrayGuard` iş parçacıklarını, `NotifyIconSettings` kayıt önbelleğini (önceden hesaplanan `tipKey` anahtarlarıyla) ve yalnızca çalışan tepsi uygulamalarının HD simgelerini arka planda önceden ısıtır. Görev çubuğu UIA taraması sabit simgeleri ve şevron öğesini tek geçişte döndürür; `collectSettledOverflowButtons` 155–300 ms sabit bekleme yerine bilinen öğe sayısında ~20 ms’de (ilk açılışta ~50 ms’de) tamamlanır; 8’den az simgede gereksiz kaydırma taraması atlanır; `captureOverflowIcons` piksel kırpmasını yalnızca önbellekte olmayan/dinamik simgelere uygular; ve yakalanan simgeler taşma penceresi kapatılmadan **önce** arayüze yayınlanır (`"Yükleniyor..."` beklemesi ~100+ ms daha kısalır).
  - *Boşta CPU, disk G/Ç ve Direct2D çizim optimizasyonları (`widgets.cpp`, `canvas.cpp`):* Windows bildirim okuyucusu `wpndatabase.db` / `-wal` değişmediğinde dosya kopyalama, SQLite sorgusu ve Shell COM çağrılarını tamamen atlar (`resolveNotifAppName` önbellekli); mikrofon süreç adı önbelleğe alındı ve boştayken yoklama aralığı 3,5 sn’ye çıkarıldı; `refreshOpenWindows` eşleştirme döngüsü `O(N)` karmaşıklığa indirildi; `Draw::image` gerçek 160 öğeli LRU önbelleğine yükseltildi ve `Draw::rimProgress` için 16 öğeli geometri önbelleği eklendi.
- **Claude canlı limit doğruluğu ve hızlı güncelleme düzeltmesi:**
  - *Süresi dolan OAuth belirteçlerinin otomatik yenilenmesi:* Claude Desktop kullanırken `~/.claude/.credentials.json` erişim belirteci 8 saat sonra dolduğu için `api.anthropic.com/api/oauth/usage` çağrılarının sessizce durup 15 dakikalık `plan-usage-history.json` yedeğine takılı kalması giderildi. Belirteç süresi dolduğunda veya `401/403` döndüğünde Vetra kurulu resmi `claude` ikilisini (`claude -p /usage`, `NUL` stdin ile gizli) çalıştırarak OAuth oturumunu yeniler ve güncel 5 saatlik / haftalık kota ile kesin sıfırlanma zamanlarını hemen çeker; `limits[]` alanı ve `CLAUDE_CODE_OAUTH_TOKEN` desteği ile `429 Retry-After` geri çekilmesi eklendi.
  - *Etkinlik tabanlı hızlı yenileme ve öncelik koruması:* `~/.claude/projects` ve `%LOCALAPPDATA%\Claude-Data\*\claude-code-sessions` üzerinde yeni Claude etkinliği algılandığında canlı OAuth yenilemesi hemen tetiklenir (etkin kullanımda 20 sn, boştayken 45 sn, en az 15 sn aralık korumasıyla). Claude Desktop’ın 15 dakikalık `plan-usage-history.json` yazımlarının daha taze canlı OAuth verisini ve kesin sıfırlanma zamanlarını ezmesi engellendi.

### 2026-11-30
- Tepsi menüsü isteği doğrudan Explorer’da odaklanan simgenin penceresine iletiliyor. Explorer menüyü tetiklerken imlecin konumu kısa süreliğine korunuyor. Koruma menü görünür görünmez veya bekleme sınırında kalkıyor.
- Gizli Simgeler’de yinelenen uygulama kayıtları birleştirildi. Veloce gibi simgesi değişen uygulamalarda geçerli kurulumun simgesi eski Windows önbelleğine göre öncelikli.
- Sağ tık ve menü komutları doğrulanmış tepsi öğesine yönlendirilir. Okunamayan uygulama menüleri için **Windows menüsünü aç** eklendi.
- Üst üste gelen tepsi yenilemeleri birleştirildi. Explorer görüntü alma ve menü komutu beklemeleri sınırlandı. Arka plan kuyruğu dolduğunda uygulama listesi, kur, hava durumu, medya ve Chrome önizlemesi hatadan sonra tekrar yüklenebilir. Derleme, Windows görev çubuğu izleyicisinin çıkmasını bekler.

### 2026-11-29
- **Yarı saydam takılı kalan paneller, tıklama/kapanma hataları ve canlı AI Limitleri (Claude, Codex, Antigravity) düzeltmeleri:**
  - *Animasyon zamanlayıcı kilitlenmesi giderildi (`Dock::nextMessage`):* Otomatik sıfırlanan tek atımlık `animationTimer` tetiklendiğinde (`WAIT_OBJECT_0`) hemen önce çağrılan `PeekMessageW` nedeniyle `animateFrame()` ve `armAnimTimer()` adımlarının atlanıp `animTimerActive` bayrağının kalıcı olarak takılması düzeltildi. Artık paneller açılırken %8 saydamlıkta donmaz, kapanırken `WS_EX_TRANSPARENT` ile ekranda hayalet pencere olarak kalmaz ve yüksek frekanslı fare hareketlerinde dahi kareler aksatılmaz; 1 sn’lik zamanlayıcı ve `startAnimTimer()` içinde otomatik yeniden kurma koruması eklendi.
  - *Panel odak, dış tıkla kapatma, Gizli Simgeler ve arka plan havuzu düzeltmeleri:* `Dock::open` odak isteyen panelleri `SW_SHOW` + `SetForegroundWindow` ile güvenilir biçimde etkinleştirir ve odak alamayan açık paneller için dış tıkla kapatma yedeği yalnızca `AppMenu` yerine tüm panellere genelleştirildi. `closeSheet()` yeniden kullanılan `HWND`’ler için katman saydamlık durumunu sıfırlar. `showSystemTray` kapanma animasyonu sırasında yeniden açılmayı engellemez ve `TrayWorker` `LeftClick` erken çıkışında `trayAction` kilitli kalmaz. `VetraBgPool` yavaş şeridi 8 iş parçacığına çıkarıldı ve geçici ses okuma hatasında son geçerli ses düzeyi korunur.
  - *Claude, Codex ve Antigravity için kesintisiz ve doğru limit takibi:*
    - **Claude:** `plan-usage-history.json` artık 5 saatlik ve 7 günlük pencere başlangıçlarını örnek geçişlerinden çıkarır; süresi dolmuş eski 5 saatlik kayıtlar (ör. saatler önceki `%77`) takılı kalmak yerine otomatik `%100`’e devreder ve aktif pencereler için sıfırlanma geri sayımı hesaplanır. `fetchClaudeOAuthUsage` hem `~/.claude/.credentials.json` hem de Windows Kimlik Bilgisi Yöneticisi’ndeki `Claude Code-credentials*` kayıtlarını destekler, elle yenilemede bekleme aralığını atlar ve `fromLiveApi` koruması sayesinde canlı OAuth verisi 5 saatlik kota `%100` iken (`r1At == 0`) yerel dosya tarafından ezilmez.
    - **Antigravity & Codex:** Geçici `agy` zaman aşımında son bilinen Antigravity kotasının silinmesi giderildi; `needAntigravity` ve tüm **Yenile** düğmelerine `antigravityAt = 0` eklendi; Antigravity 5s/haftalık pencere süreleri (`300` / `10080` dk) tanımlandı; `codex app-server` zaman aşımı 8 sn’ye çıkarıldı. Üç sağlayıcı da görünürken 45 sn’de bir, panel açıldığında ve pencere sıfırlanma anı geçtiğinde otomatik yenilenir; geçici hatada 20 sn içinde tekrar dener.

### 2026-11-28
- **Uygulama geneli donma/takılma giderimi, kalıcı iş parçacığı havuzu ve gizli simge mimarisinin sıfırdan yenilenmesi:**
  - *Kalıcı iki şeritli arka plan havuzu (`VetraBgPool`) ve öncelik terslenmesi giderimi:* Tüm uygulama genelindeki 18+ `std::async` ve çalışma anı `std::thread::detach` çağrısı, açılışta önceden başlatılan iki şeritli (hızlı yerel + yavaş ağ/CLI) `VetraBgPool` üzerine taşındı (`launchAsync` / `launchSlowAsync` / `postBgTask`). Böylece UI iş parçacığında çalışma anında `CreateThread()` kaynaklı NT Loader Lock ve güvenlik yazılımı beklemesi ile `std::future` yıkıcı kilitlenmesi tamamen ortadan kalktı. Arka plan ısınma görevlerinde (`prewarmTrayCaches`, `prewarmJumpListIndex`) süreç yığın/yükleyici kilidinde çok saniyelik öncelik terslenmesine yol açan `THREAD_MODE_BACKGROUND_BEGIN` kaldırılıp kademeli `THREAD_PRIORITY_BELOW_NORMAL` kullanımına geçildi.
  - *UI iş parçacığı engelleyicilerinin, giriş açlığının ve kapanış takılmasının kaldırılması:* `Dock::nextMessage` artık animasyon karelerinden önce `PeekMessageW` ile bekleyen/gönderilen Windows iletilerini önceliklendirir. `LayoutRegCache` açılışta ~220 Windows klavye düzeninin tamamında `SHLoadIndirectString` çağırmak yerine yalnızca aktif `(langId, deviceId)` çiftlerini talep anında önbellekler. Periyodik Core Audio ses okuması (`sampleAudioAsync`), PDH `% Processor Utility`, `GetIfTable2` ağ/hız, `CredReadW` (piyasa anahtarı), disk/Geri Dönüşüm Kutusu/Git dalı, `WlanOpenHandle`, erişilebilirlik taraması ve `ShellExecuteExW` başlatmaları tamamen arka plana alındı. `Draw::begin()` boyut/panel değişiminde `ID2D1DCRenderTarget` ile önbellekli fırça/ikonları yok etmeden `BindDC` ile yeniden kullanır ve `bar`/`sheet` hedefleri pencere oluşturulmadan önce ısıtılır. Kapanışta 2+ sn takılmaya yol açan `atexit` `GdiplusShutdown`, PDH `PdhCloseQuery` yarışı ve `OleUninitialize` sonrası `sharedUia` serbest bırakma sorunları giderildi.
  - *Gizli simgeler seri STA `TrayWorker` + kilitlenmesiz sağ tık:* Tüm gizli simge yakalama, sol tık, sağ tık menü okuma ve komut yürütme akışları arayüz iş parçacığından tamamen çıkarılıp tek bir seri arka plan STA iş parçacığına (`TrayWorker`) alındı (ve ısınma sırasında arka planda başlatılır). `AttachThreadInput` kilitli durumdayken COM/UIA RPC ve senkron `SetWindowPos` çağrılarından kaynaklanan Explorer/Vetra kilitlenmesi ve fareyi donduran `ClipCursor` kilidi kaldırıldı.
  - *`TrayGuard` fırtınası ve Explorer XAML durum bozulması düzeltmesi:* Sistem geneli `EVENT_OBJECT_LOCATIONCHANGE` (`pid=0`) ve çift kanca kurulumu kaldırıldı; taşma sabitleme kancası yalnızca `explorer.exe` sürecine (`EVENT_OBJECT_CREATE..SHOW` + `LOCATIONCHANGE`), açılır menü kancası ise yalnızca kısa sağ tık penceresinde konum olayı olmadan açılır menülere sınırlandırıldı. `TopLevelWindowForOverflowXamlIsland` üzerinde Explorer’ın dahili `IsOpen` durumunu bozan `ShowWindowAsync(SW_HIDE)` çağrısı kaldırıldı; şevron çift-tetikleme yarışı giderildi ve gizli `Shell_TrayWnd` açılırken pencerenin gerçekten görünür olması beklenir.
  - *Daha güvenilir Quit/Exit yürütmesi:* `#32768` menülerinde tıklama öncesi boş GDI bölgesi temizlenir, `MN_SELECTITEM + MN_BUTTONDOWN + MN_BUTTONUP` sonrası erken `MN_CANCELMENUS` iptalini önlemek için bekleme süresi arka plan iş parçacığında 160 ms’ye çıkarıldı ve MSAA `accDoDefaultAction` adımı eklendi; başarılı yürütmede taşma kapatılırken hedef uygulamaya yanlışlıkla `VK_ESCAPE` sızması engellendi.

### 2026-11-27
- **Gizli simgeler taşma sızıntısı, sağ tık gecikmesi ve tepsi uygulamalarından çıkış (Quit/Exit) düzeltmeleri:**
  - *Taşma penceresinin sağda belirmesi giderildi:* Windows 11 `TopLevelWindowForOverflowXamlIsland` penceresinin `WM_CLOSE` iletisini yoksayması, UI iş parçacığı COM/UIA beklerken `WinEventHook` olaylarının gecikmesi ve iptal edilen arka plan yakalamalarının geç taşma açması nedenleri çözüldü. Ayrı yüksek öncelikli `TrayGuard` WinEvent iş parçacığı taşma ve açılır pencereleri UI iş parçacığı engellenmeden ekran dışında sabitler; yeni `dismissOverflowWindow` + `forceForegroundWindow` akışı XAML taşmasını `VK_ESCAPE` + `WA_INACTIVE` + odak devri (`SW_HIDE` güvencesiyle) temizce kapatır ve `openingSheet` koruması Vetra panelinin `WA_INACTIVE` ile kapanmasını önler.
  - *Sağ tık hızlandırması:* Görev çubuğu şevron öğesi önbelleğe alındı ve doğrudan `SystemTray.ChevronButton` hedefli `FindFirstBuildCache` aramasına geçildi; arka plan yakalama sırasında sağ tık yapıldığında açık taşma penceresi kapatılıp yeniden açılmadan 0 ms’de devralınır; `snapshotTrayPreWindows` yalnızca görünür pencereleri tarar, `scoreTrayPopup` ekran dışı açılan Electron/WPF/WinUI/Qt menülerini reddetmez, `triggerOffscreenContextMenu` hedef simgenin `HasKeyboardFocus` durumunu doğrular, yakalama sonrası yerel menü kapatma engellemeden ertelenir ve dock’taki açık pencere sağ tıkı (`showWindowMenu`) önbellekli uygulama bilgisini yeniden kullanır.
  - *Uygulamalardan çıkış (Quit/Exit) düzeltmesi:* Electron (`Chrome_WidgetWin_*`), WPF, WinForms, WinUI 3 ve Qt menülerinde ayrılmış `tryInvokeAsync` iş parçacığının `stopTraySync()` → `dismissPopupMenu()` (`WM_CANCELMODE` + `VK_ESCAPE`) tarafından komutu çalıştıramadan iptal edilmesi hatası giderildi. Yürütme artık sınırlı süreli eşzamanlı UIA `Invoke` → MSAA → ekran dışı koordinat çevrimli istemci tıklaması (boş GDI bölgesi kaldırılarak) → odak/ok tuşu + `Enter` zinciriyle doğrulanır; Win32 `#32768` menülerinde senkron `MN_SELECTITEM` + `MN_BUTTONDOWN` + `MN_BUTTONUP` → sahip pencereye `VK_RETURN` → `WM_COMMAND` yedeği uygulanır ve başarılı yürütmede `preserveExecutedPopup` ile açılır menü asla iptal edilmez.
- **Claude canlı limitleri için güncel Windows veri klasörü desteği:** Claude Desktop’ın yeni Windows kurulumlarında kullandığı `%LOCALAPPDATA%\Claude-Data\<profil>\plan-usage-history.json` (ve `%LOCALAPPDATA%\Claude\`) konumu otomatik taranacak şekilde eklendi; klasör taramasındaki paylaşılan `std::error_code` erken çıkış hatası giderildi ve dosya boyutu üst sınırı 4 MB’a yükseltildi. Böylece dock üzerindeki AI Limitleri ve Claude kartları yerel token sayacı (`t`) yerine canlı 5 saatlik ve haftalık kalan yüzdeleri ilerleme çubuğuyla gösterir.

### 2026-11-26
- **Gizli simgeler hızlandırması, imleç sabitleme ve sıfır titremeli özel sağ tık menüleri:** Arka plan başlangıç ön ısıtması çalışan sistem tepsisi uygulamalarının HD simgelerini önceden önbelleğe alır, `NotifyIconSettings` kayıt defteri taraması 100+ ikili PNG bloğunu peşin kopyalamak yerine yalnızca eşleşen simgeler için tembel (lazy) okur ve XAML taşma sorguları doğrudan `DesktopWindowContentBridge` üzerinden tek geçişte çalışır. Sağ tıkta Windows 11 `VK_APPS` uyumluluk katmanının ekran dışı taşma penceresi nedeniyle fare imlecini sol üst köşeye `(0, 0)` taşıması `ClipCursor` kilidi ve imleç korumasıyla tamamen giderildi; menü oluşturma anındaki (`EVENT_OBJECT_CREATE`) boş dikdörtgen kaynaklı algılama hatası (PowerToys vb. `#32768` ve özel menülerde `"Menü yükleniyor…"` takılması), ekran içi taşma penceresi yedek tıklama parlaması ve `SessionTimerTick` (`12`) zamanlayıcı çakışması düzeltildi. Alt menü genişletme ve komut yürütme işlemleri artık fiziksel fare imlecini hiç hareket ettirmeden çalışır; menü paneli genişliği seçenek uzunluğuna göre dinamik ölçeklenir.
- **Tüm uygulamalar için canlı DWM pencere önizlemesi:** Hover pencere önizleme sistemi dock üzerindeki tüm açık uygulamalara (Chrome, Netflix, Outlook, Dosya Gezgini, Claude, ChatGPT, Antigravity ve sabitlenmemiş tüm pencereler) genelleştirildi ve gerçek GPU hızlandırmalı Windows DWM canlı küçük resimleri (`DwmRegisterThumbnail`) ile güçlendirildi. Küçültülmüş pencereler de artık "Küçültüldü" yazısı yerine gerçek pencere içeriğini canlı gösterir; Netflix gibi sabitli uygulamalarda kart başlığı simgesi dock simgesiyle eşlenir, uygulamalar arasında gezerken önizleme beklemeden geçiş yapar ve her kartta pencere kapatma (`×`) düğmesi bulunur.
- **Hızlı pencere küçültme ve pencere boyutu koruma:** Dock üzerindeki etkin bir uygulamaya tekrar tıklandığında gecikmeli `ShowWindowAsync(SW_MINIMIZE)` yerine doğrudan `WM_SYSCOMMAND (SC_MINIMIZE)` ile anında küçültülür ve dock etkin göstergesi beklemeden güncellenir (UWP/sahip olunan pencereler ve tek pencereli Chrome doğrudan tıklama geçişi dahil). Küçültülmüş pencereleri geri getirirken `ShowWindow(SW_RESTORE)` ve `SwitchToThisWindow` kaynaklı Snap/boyut bozulmaları giderildi: artık `WM_SYSCOMMAND (SC_RESTORE)` kullanılır, küçültme öncesi konum/boyut doğrulama korumasıyla Chrome ve diğer uygulamalar açıldıkları boyutta kalır, odak yedeği ise pencere boyutuna dokunmadan (`SWP_NOMOVE | SWP_NOSIZE`) çalışır.
- **AI Limitleri tek kartta üçlü görünüm ve Claude canlı takibi:** **AI Limitleri** kartına ve paneline **Claude + Codex + Antigravity** (üçü birlikte) modu eklendi ve varsayılan yapıldı (`dock.dat` içinde `aiPair` satırında saklanır); kullanıcı panelden dilediği zaman ikili görünümlere veya **Diğer planlar** seçimine dönebilir. Claude kartları (AI Limitleri ikili/üçlü, Claude Kullanımı ve Claude Plan) artık yerel token sayacı (`0 t`) yerine Codex ile aynı biçimde kalan yüzde ve renkli ilerleme çubuğu gösterir; Claude Desktop’ın `plan-usage-history.json` (MSIX ve standart kurulumlar, 5 sn `mtime` kontrollü) dosyası ile geçerli oturum varsa Claude Code OAuth kullanım uç noktası (`api.anthropic.com/api/oauth/usage`, 429 geri çekilmeli) otomatik okunur, ikisi de yoksa `~/.claude/projects` token yedeğine düşer.
- **Gizli simgeler eksiksiz listeleme ve genişleyen ızgara:** Sistem tepsisi yakalaması artık XAML taşma penceresinin yerleşimini bekler, kaydırılabilir taşma satırlarını tarar, boş araç ipuçlu simgeleri kaybetmez ve Windows görev çubuğuna sabitlenmiş bildirim simgelerini de listeye ekler. Sabit 5 sütun / 4 satır sınırı kaldırılarak simge sayısına göre ekran sınırları içinde yatay ve dikey olarak dinamik büyüyen ızgara düzenine geçildi.
- **Sağ tık yerel menü titremesi giderildi:** Taşma penceresini ekran dışına sabit tutup önce klavye bağlam menüsü (`VK_APPS`) ile tetikleme, açılan yerel menü ve `SysShadow` pencerelerini `EVENT_OBJECT_CREATE`/`SHOW` anında ve kare-altı taramayla `alpha=0` + ekran dışına alma (`WS_EX_NOREDIRECTIONBITMAP` pencereleri dahil), kapatma tamamlanmadan gizlemeyi asla kaldırmama (ertelenmiş geri yükleme) ve geçici görev çubuğu erişimini saydam yapma mekanizmaları eklendi.

### 2026-11-25
- **Dock akıcılığı:** Mikrofon durumu ve kayıt oturumları arka planda okunur. Tekrarlanan metin yerleşimleri önbellekte tutulur ve ölçer animasyonları sırasında yalnızca ilgili ölçerin göründüğü dock’lar yeniden çizilir. Sürükle-bırak hedefi tek geçişte hesaplanır.
- **Dock göstergelerinin görünümü:** Durum simgeleri, **Denetim Merkezi**, **Gizli simgeler** ve **Masaüstü şeridi** doğrudan ortak dock yüzeyinde çizilir. Üzerine gelme ve açık panel durumunda simge rengi değişir.
- **Chrome önizleme sırası:** Vetra çalışırken açılan Chrome pencereleri açılış sırasına göre sağa eklenir. Öne alınan, küçültülen veya geçici olarak gizlenip dönen pencereler yerlerini korur. Vetra’dan önce açık pencerelerin tam açılış sırası Windows tarafından sağlanmadığı için ilk sıra başlangıç anındaki dizilimden belirlenir.
- **Taşınabilir durum öğeleri:** Yedi durum göstergesi, **Gizli simgeler** ve **Masaüstü şeridi**, profilde saklanan dokuz ayrı katalog öğesine dönüştürüldü. Mevcut durum alanı anahtarları ve mikrofonun kullanımda görünmesi ayarı eski profillerden aktarılır. Sığmayan etkin öğeler **…** menüsünden açılır.
- **Windows Durum Alanı dock’a eklendi:** Dock’un sağ ucuna (Gizli simgeler `^` ile Masaüstünü göster `|` arasına) **Mikrofon** (aktif kayıt yapan uygulamayı Core Audio `IAudioSessionManager2` ile canlı algılama ve turkuaz gösterge), **Klavye dili** (`TR`/`EN` canlı takip ve yerel seçici panel), **İnternet bağlantısı** (Ethernet / Wi-Fi / Uçak modu / Çevrimdışı), **Ses seviyesi** (sağ tık susturma + fare tekerleği), **Pil ve şarj durumu** (canlı yeşil şarj simgesi ve pil yoksa otomatik gizleme), **Saat ve tarih** (iki satırlı Windows biçimi) ve **Bildirimler** (`Win + N`) eklendi.
- **Geliştirilmiş Mikrofon ve yeni Klavye dili panelleri:** Mikrofon paneline aktif kayıt yapan uygulama bilgisi, giriş aygıtı (`eCapture`) seçici ve Windows mikrofon gizlilik ayarları kısayolu; Klavye dili paneline yüklü Windows klavye düzenleri listesi ve tek tık geçiş eklendi.
- **Ayarlar → Durum alanı sekmesi:** Durum alanının genel anahtarı, tüm öğelerin tek tek açılıp kapatılması ve **Mikrofonu yalnızca kullanımda göster** seçeneği eklenip `dock.dat` içine kalıcı olarak bağlandı.
- **Güvenli görev çubuğu geri yükleme ve derleme akışı:** Vetra çalışırken Windows görev çubuğunu gizler (isteğe bağlı olarak **Ayarlar → Görünüm → Windows görev çubuğunu gizle** ile kapatılabilir); kapandığında veya zorla sonlandırıldığında görev çubuğunu Vetra açılmadan önceki son ayarına (`Vetra.OrigTaskbarState.v1` + iptal olaylı `--restore-taskbar` izleyicisi) yarış durumu olmadan geri döndürür. `build.ps1` derleme öncesi yalnızca ana süreci kapatıp izleyicinin geri yüklemeyi bitirmesini bekler ve derleme sonunda `build\Vetra.exe` dosyasını otomatik yeniden başlatır.
- **Vetra yerel Bildirim Merkezi, ayrı İnternet ve Ses panelleri:** Durum alanındaki bildirim ziline, saat/tarih bloğuna veya Denetim Merkezi’ndeki **Bildirimler** kutucuğuna tıklandığında Windows’un yerel paneli yerine Vetra temalı **Bildirim Merkezi** (`wpndatabase.db`, Rahatsız Etmeyin, Mini Takvim, Odaklanma çubuğu) açılır. Durum alanındaki **İnternet** simgesi artık yalnızca özel **İnternet** panelini (Ethernet/Wi-Fi), **Ses** simgesi ise yalnızca sürüklenebilir kaydırıcılı ve çıkış aygıtı seçicili özel **Ses** panelini açar; internet ve hoparlör vektör simgeleri daha net çizilecek şekilde yenilendi.
