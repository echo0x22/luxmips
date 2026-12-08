# LuxLink: the Android companion of the VF320 (0.4.0)

One app for the phone and the projector: the screen and its sound on the wall at 60 fps, the
projector's remote with a real air mouse, and one list of every receiver nearby with the best way
to reach each. Kotlin; dependencies: Kotlin stdlib, CameraX (camera only) and zxing-cpp (QR
decoding). In the projector's 26 languages, following the phone's language (English when the phone's
is not one of them; any of them can be chosen in Settings). Package `org.luxmips.link`, GPL-2.0.

| Module | What |
|---|---|
| `proto/` | pure Kotlin/JVM: every wire protocol, the air mouse and the bitrate control, unit-tested on the laptop (59 tests) |
| `app/` | the Android app (minSdk 26, targetSdk/compileSdk 37) |
| `tools/qa/` | `ui.py` (drive the app over adb, check for crashes, ANRs and stray windows), `crashhunt.sh`, `qrdecode_test.py`, `fakeprojector.sh` (luxremote and luxmiracast host builds as a projector on the laptop) |
| `tools/` | `luxlink-tool`: the same protocol code from the command line, against the real projector |
| `tools/it/*.sh` | the hardware integration tests (under `scratchpad/device/screen.lock`) |
| `server-patches/` | a proposed luxmiracast change (not installed) |
| `build-release.sh` | tests, debug APK, release APK (signed only with a keystore you pass) |

## What it does, and how far each part is verified

"Hardware" = run against the real projector (10.20.90.4, luxmiracast/luxremote as installed),
from the laptop JVM with this code; "unit" = laptop tests against fakes that follow the receivers'
source or specification; "built" = compiled into the APK, not run on a phone (none was available).

| Feature | Code | Status |
|---|---|---|
| Miracast over the LAN: MS-MICE SOURCE_READY, RTSP source M1–M7 + keep-alive + IDR requests + TEARDOWN, MPEG-TS, RTP | `proto/.../wfd/`, `ts/` | **hardware**: 720p60 CHP, 2400/2400 frames shown, 0 lost, 60.0 fps, sink latency 6–7 ms (AAC and LPCM) |
| WFD LPCM audio (first real sender for luxmiracast's LPCM path) | `TsMuxer` | **hardware**: 2400/2400 frames, PCM frames advancing at 48 kHz |
| One-tap cast on LuxMIPS: the paired remote opens Apps › Miracast and presses OK | `wfd/LuxMipsAssist.kt` | **hardware**: PLAY 1.66 s after the tap, 1196/1200 and 900/900 frames, the app closed again afterwards |
| Screen capture: MediaProjection → VirtualDisplay 1280×720 → MediaCodec H.264 60 fps, low-latency keys, CBR, repeat-previous-frame, SPS/PPS on every IDR, IDR on request, live bitrate | `app/.../ScreenEncoder.kt` | built |
| Playback sound: AudioPlaybackCapture → AAC (ADTS) or LPCM, same clock as video | `app/.../AudioCapture.kt` | built (needs Android 10+) |
| Frame pacing measured and logged (fps, interval p50/p95/max, late frames, encoder latency) | `util/Pacing.kt` | unit; on the laptop sender: 60.0 fps, p50/p95/max 16.7 ms |
| Automatic bitrate from the network (0.2.0): start at ¼ of the Wi-Fi link rate, cap ½ of it (≤ 12 Mbit/s), −30 % on loss (the sink's IDR request; two late remote pings in a row), +8 % every 2 s after 4 s calm; the cap follows the link rate every second; "Up to a limit" keeps the same control under a manual cap | `util/AutoBitrate.kt`, `CastService` | unit (2 tests); not yet run in a real cast |
| Native remote: pairing (QR or link), keys held as the finger holds them + heartbeat, D-pad lens (tap edge / swipe / hold), Back/Source (hold = home)/Play/Settings/Menu/Home/Power, volume rail + steps + mute, now-playing card (pause, ±10/±60 s, stop), live and line typing, PC keys and chords, touchpad (accel, tap, 2-finger right click and scroll, long-press drag), apps list and launch, close what is in front, photo to the wall (decoded and letterboxed on the phone), video upload and play, unpair this / unpair others (rotated token decrypted) | `remote/`, `app/.../Remote*.kt` | protocol **hardware** (pairing 162 ms, RTT median 5 ms, state, apps, keys, held key with heartbeat, laser over the menu, volume echo); unit against a server that checks MACs and sequence numbers; UI built |
| Air mouse: game rotation vector + gyroscope at the fastest rate, Laser (absolute dot, 1€ smoothing setting, edges) and Pointer (dead zone, speed gain, tap = click), recentre, speed, latch | `air/AirMouse.kt`, `app/.../AirController.kt` | geometry unit-tested (turn, tilt, twist, edges, landscape, dead zone, throttling); laser messages **hardware** (simulated hand, `where=menu`); sensors built |
| Hardware volume keys → projector volume while the remote is open | `RemoteActivity.onKeyDown` | built |
| Discovery: mDNS `_display._tcp` + `luxmips.local`, luxremote `/whoami`, LXC2 (luxcastd), HiChip multicast (with MulticastLock), SSDP renderers, Wi-Fi Direct WFD sinks, typed addresses, stored pairings — one merged list | `discovery/`, `app/.../Discovery.kt` | **hardware** (laptop): luxmips.local, whoami, LXC2 v2 reply; no HiChip/SSDP devices were on the network |
| Transport choice per device, shown with its reason, overridable per device | `select/Transport.kt` | unit |
| HiChip ("HCLink" protocol) sender: discovery, SETR (check 1) ×4 / SETV, PING both ways and the 10 s timeout, SINF, VID (config first, then one AU each), AUD PCM, STOP/PAUS/RESM, SETS/SETC/SETF echo, LOCK, INTE; packets written as the stock phone writes them (one write each), a length-framed reader for the receiver's packets (the stock one-read-one-packet trap avoided); QR (`m=ap/p2p/def`) and password de-obfuscation | `hclink/` | unit against a stock-receiver fake (PROTOCOL.md 9.1); no HiChip receiver exists here |
| Better than the stock sender on the same wire: listeners accept only the receiver's address, SPS/PPS before every key frame, a 3-frame/120 ms queue with drop-to-key-frame and −25 % bitrate on congestion, stale audio dropped | `HcLinkSender` | unit |
| Wi-Fi Direct: WFD-sink peers (Android 11+), connect (GO intent 0 for luxmiracast, which wants to be owner), RTSP on the group; HiChip P2P with the phone as owner and the multicast peer finder | `app/.../P2p.kt` | built (the projector's P2P interface is not enabled) |
| DLNA: push a link to luxdlna (opens Apps › DLNA video through the remote, SetAVTransportURI + Play, OK for its question) | `dlna/Dlna.kt` | protocol **hardware**: renderer found 4.9 s after the tap, PLAYING at 6.4 s, Stop, renderer closed; the app's button (Apps › Play a web video link) built |
| Quick-settings tile (cast to the last projector / stop), floating remote bubble | `app/.../Extras.kt` | built |

## 0.4.0: Wi-Fi Direct from the phone, the phone kept silent

Verified on 5 December 2026 with a Android phone (Android 17) and the VF320 (8733bu driver with the P2P patch):

- **Wi-Fi Direct works, hands-free.** From the projector's menu: the paired remote opens Miracast, the phone finds the
  projector in 3-4 s, the remote presses OK, picture after about 13 s in all; 720p60 + sound, 60 fps, 0 lost, 5 ms in
  the projector. Before, the search never found anything: the cast took the low-latency Wi-Fi lock first, and in that
  mode the phone's radio does not leave its channel to search (Settings > Wi-Fi Direct, without the lock, found the
  projector in 5 s). The lock is now taken once the group is up (`CastService.wifiLock`); the search also waits for
  Wi-Fi Direct to be enabled and restarts every 8 s.
- **The projector's Wi-Fi Direct address is remembered** (`Prefs.p2pMacFor`): luxmiracast announces it only while
  Miracast is open, so after an app restart a chosen "Wi-Fi Direct" silently fell back to the LAN.
- **"Mute the phone" holds.** The media stream is muted (not set to 0) and stays muted: Android unmutes it on the first
  volume-up press, so during a cast the volume keys now step the projector's volume through the remote (single steps
  only: the system volume dialog sometimes restores a level in one jump) and the phone is muted again within ~40 ms.
  Playback capture is unaffected (Android records the remote submix at full level). The phone's level and mute come
  back when the cast ends.
- Android 8-12 need Location on to find Wi-Fi Direct peers: the cast now says so (`cast_p2p_location`, 26 languages).
- Fixed on the way: the first volume-key forwarding ran on the main thread and crashed the app (NetworkOnMainThread).
- After an app update Android asks for screen sharing again and offers "Share one app" first; "Share entire screen"
  is the choice for a projector.

## 0.3.0: wording, tablet layout, and a full pass on a tablet

Tested on a Android tablet (Android 17) with every runtime permission granted, denied and revoked
(root `pm grant/revoke`, `appops` for screen capture and the overlay), against a projector made of
the host builds on the laptop (`tools/qa/fakeprojector.sh`: luxremote and luxmiracast, auto-accept),
over the same Wi-Fi. The real projector was not used.

- **Wording**: every Russian and English text rewritten short and plain, in the projector menu's
  vocabulary (*Link phone* (*Привязать телефон*), *Unlink phone* (*Отвязать телефон*), *Source*
  (*Источник*), *Network details & phone QR* (*Детали сети и QR пульта*), *Show screen*
  (*Показать экран*)). No protocol names on normal screens (they remain under *Details*); the
  optional pointer modes are named by what they do (*Laser: From the center*, *Mouse: Acceleration*).
- **Design**: settings are rows with the value on the right and an option sheet; the remote in two
  columns on a tablet held sideways, other pages in one readable column; the scanner has a
  "no camera" state with *Allow camera*; an empty apps list says so; the remote shows a
  green point when connected instead of a round-trip time; text links and status are 48 dp
  targets; TalkBack descriptions follow toggled values; the casting lens animation rests after
  three breaths; the mini remote's Back is an arrow.
- **Fixed after testing on the tablet**:
  1. A cast ended after 30 s on busy Wi-Fi: the projector-to-phone TCP direction stalled for
     tens of seconds (retransmit backoff 6, RTO 13 s) while the picture flowed, so the keep-alive
     answer arrived too late. The keep-alive deadline is now 25 s after the request.
  2. The tablet's encoder (Exynos) sent 64–80 frames/s: the repeat-previous-frame interval of one
     frame period added a repeat just before each real frame. Now 1.5 periods: at most 60.
  3. After one "no" to sound capture or notifications, they were asked again before every cast.
     Now asked once; a cast without sound says so.
  4. The mini remote's notification was minimised (folded at the bottom of the shade). Now a
     normal silent notification; tapping it hides the mini remote.
  5. The air tab redrew 30 times a second with nothing moving, and the casting animation never
     stopped: battery, and accessibility services never saw the screen idle.
  6. Raw internal reasons ("keep-alive failed: …") could reach the user; they are now plain
     messages and the reason goes to the log.
- **Measured on the tablet against the host luxmiracast** (Wi-Fi, 720p60, AAC): 8121 frames shown
  in 2 min 15 s, 0 decode errors, 3 RTP packets lost, clean stop (MICE stop + RTSP TEARDOWN); the
  automatic bitrate started at 12 Mbit/s, fell to 8.4 on the sink's key-frame request and was
  back at 12 within 12 s.
- **QA pass on the tablet** (crash log and ANR list checked after every step, no stray windows):
  local network permission denied once, twice (settings path) and granted in system settings;
  revoked with the app running (process killed, the explanation screen after reopening);
  camera denied (new state) and allowed from settings; sound capture and notifications denied
  (the cast runs, no second question); linking by typed link; every remote key, typing, touchpad,
  laser and mouse switch, recentre, latch; every pointer option and reset; every settings picker
  and toggle; English and back to Russian; portrait and landscape; process death in the background
  and restore; Wi-Fi off and on; the quick-settings tile; the mini remote (overlay settings path,
  shown, OK reaches the projector, dragged onto the close target, hidden from its notification);
  casting with the consent dialog (cancel and accept), three start/stop cycles, and once with the
  minified release build. No crash, no ANR. Screenshots before and after:
  `scratchpad/luxlink-20261127/design-v3/` (`before-*`, `after-*`, `after-en-*`).
- **Scanner on the device**: the debug build reads a picture from its own files
  (`--es qa_image NAME`, for testing without the photo picker); the pairing code rendered plain,
  2-px small, inverted, low contrast, in perspective, through moiré, as a poor JPEG and turned:
  9 of 9 decoded on the tablet.

## 0.2.0: onboarding, Prism design, local network permission, scanner, pointer modes

Tested on a Pixel phone (Android 17) and, at the end, on a Android tablet (Android 17, clean
install). Every system permission dialog was tapped by hand; nothing was granted with `pm grant`.

- **Onboarding first.** Unpaired: one thing to do, pair (the QR is in the projector's
  *Settings › Network › Network details & phone QR*; the scanner can also ask the projector to show it,
  luxremote's unauthenticated `showcode`). Casting without the remote is a second, explained choice.
  Technical details (transport, addresses, reason) wait behind *Details*.
- **Design: the projector's Prism language** (`docs/linux/ui/LUXMENU_DESIGN.md`): Wall, Ink, Lux,
  Amber only for what is active, spectrum colours per destination, Inter and Adwaita Mono, rows
  on hairlines, the lens throwing its light to the right. Settings are rows with the value on the
  right; a tap opens the options, each on its own line with what it does (no squeezed labels).
  Remote keys say what they do in Russian. The web remote (`luxremote/web/index.html`) got the
  same palette; its protocol and pairing script are unchanged (`make test`, `qr-test`,
  `page-test` pass); not installed on the projector.
- **Russian by default**, from the very first start (a fresh install opened in English once
  before: the per-app locale applies only after a configuration change, so `BaseActivity` wraps
  the context until a language is chosen).
- **Android 17 local network permission** (`ACCESS_LOCAL_NETWORK`, in the Nearby devices group):
  required when targeting API 37; asked once before the first search, after a screen saying why;
  denial and "don't ask again" lead to the app's settings page; Android 16 and older need no
  prompt. Sources: https://developer.android.com/privacy-and-security/local-network-permission
  and https://developer.android.com/about/versions/17/behavior-changes-17. Note: declaring the
  permission while still targeting 36 *revokes* the implicit grant (multicast fails with EPERM),
  which is why 0.2.0 targets 37.
- **Scanner**: CameraX (preview + analysis at up to 1280×720, continuous autofocus, auto-zoom
  towards a small code, torch) and zxing-cpp 3.2 (`tryHarder`, `tryInvert` for the menu's light-on-dark
  code, `tryDenoise`, `tryDownscale`). Chosen over ML Kit: open source (Apache-2.0), no Play
  services and no telemetry, and it reads inverted codes. Every camera error ends in the manual
  path (scan from a screenshot or photo, share an image to LuxLink, or type the link); it says
  what it found (pairing link, HiChip receiver code, something else), vibrates and closes.
  `tools/qa/qrdecode_test.py`: 15 of 15 bad photos decoded (2-px modules, blur, inverted, low
  contrast, perspective, moiré, noise, JPEG q18, glare over data modules, mirrored). A glare spot
  over the alignment pattern or a finder pattern is not decodable (by any reader).
- **Pointer and mouse** (*Remote › Pointer › Pointer and mouse*, also from Settings): the LuxLink laser and
  air mouse stay the defaults. Optional modes modelled on KDE Connect's behaviour (its source read
  only, no code copied), named in the app by what they do: *Laser: From the center* (relative: dx = −ωz·s,
  dy = −ωx·s·W/H per 20 ms, s = 0.036 at speed 16, from the middle on each press, clamped at the
  edges) and *Mouse: Acceleration* (−ω·70·g px per 20 ms, 0.25 px dead zone, then ×g again). Also:
  speed, stabilisation (off / light, the default / strong: a 1€ filter on the dot or on the
  rates plus an adaptive dead zone; no felt lag: the light filter's lag on a 30°/s sweep is under
  a frame), dead zone, recentre on press, at the edge follow/hold, hand mode auto (gravity
  referenced, any grip) / portrait / landscape (the phone's own axes, as KDE), reset to defaults.
  Unit tests for both curves on flat, upright, landscape and twisted traces.
- **Crashes found and fixed** (each at its cause; regression tests where the logic is in `proto`):
  1. `CameraAccessException` (Camera2 `createCaptureRequest` template −38) in the old scanner:
     scanner rewritten on CameraX; every camera error now ends in the manual path.
  2. `NetworkOnMainThreadException` switching Laser/Pointer while a press was active (the air
     mouse flushed a move from the UI thread): every air-mouse output now goes through the
     remote's I/O thread.
  3. `NoSuchMethodError` waiting on Android 8 (`Context.getMainExecutor` is API 28) in the scanner:
     found by lint, replaced by a Handler executor.
  4. Not a crash but a dead end: the remote stayed "not answering" when the phone's resolver could
     not resolve `luxmips.local` (the menu's QR link): the remote now connects to the address
     discovery found for that name and retries as soon as discovery sees it.
  5. Two list entries for one projector (pairing by name + LXC2 by address): merged.
  What the crash hunt really exercised on the Pixel (`tools/qa/crashhunt.sh` + `tools/qa/ui.py`,
  `logcat -b crash` and the ANR list checked after every step): home, settings, the pointer page,
  all five remote tabs, Laser/Pointer switching, rotation of the remote and the scanner, closing and
  reopening the remote three times, background, `am kill` in the background and restore, the
  scanner with the torch on and off, the typed-link and address sheets, the details sheet, Wi-Fi
  off and on at once, the tile click. Nothing crashed and no ANR. **Not exercised** (the script's
  taps missed them; the 0.2.0 driver now scrolls to find a row): the cast consent path, the bubble
  (show, drag to the close target, hide from the notification), and permission revocation with
  `pm revoke`. On the Android tablet only the clean first start (Russian, LAN permission screen),
  settings and the pointer page ran so far.

### How to check (0.3.0)

Labels as the English app shows them; the same labels in every language are in the table under
"Languages" below.

1. First start: "Allow network search" → "Allow" → "Allow" in the system dialog.
2. "Link phone" → point the camera at the code in *Settings › Network › Network details & phone QR*.
   Without a camera: "Code from an image" or "Enter link".
3. "Remote" → "Pointer": "Laser": hold the field and aim the phone; "Mouse": drag, a tap clicks.
4. "Pointer and mouse": "Laser: From the center", "Mouse: Acceleration", "Smoothing", "Reset settings".
5. "Show screen" → "Entire screen" in the system dialog → "Start". To stop: "Stop showing".
6. "More" → "Mini remote" (needs the "Display over other apps" permission). To remove it: drag it
   onto the close mark or tap its notification.

## Languages

The app speaks the 26 languages LuxMenu offers (`python3 luxmips/tools/luxi18n.py langs`), English
first: `app/src/main/res/values/strings.xml` is the source (296 texts), and every other language
has the same keys in `values-<qualifier>/strings.xml`: `ru uk de ja ko zh-rCN zh-rTW ar es fr it
pt pl nl da nb sv fi ro tr el in ms vi th` (Indonesian is `values-in`: Android looks resources up
with the legacy code, and lint matches `in` in `xml/locales_config.xml`). `./gradlew --offline
:app:lintDebug` reports a missing translation or a changed format argument (`%1$s`, `%1$d`, ...).

- **Choosing**: "System default" follows the phone; Settings › Language lists the 26 languages in
  their own names (`LuxLang.NATIVE`, the endonyms of LuxMenu's `@name`). From Android 13 the
  choice is the per-app locale (also in the system's app settings, from `locales_config.xml`);
  before 13 `BaseActivity` wraps the context.
- **The projector's app list**: luxremote sends `names` and `comments` objects (`{code: text}`,
  LuxMenu codes) next to `name`/`name_ru`. The More page shows the app's own language
  (`proto/.../remote/LuxLang.kt`: zh-Hans/zh-CN/zh-SG → zh-CN, zh-Hant/zh-TW/zh-HK/zh-MO → zh-TW,
  nb/no/nn → nb, in/id → id, pt-BR/pt-PT → pt), then `name_ru` for Russian from an older
  projector, then English. Category headers (Games, Apps, Phone & sound, System) are translated
  here.
- **Right to left (Arabic)**: `android:supportsRtl`; rows, chevrons, the lit line, the tab strip,
  the key rows and the volume slider mirror; text paragraphs follow the app language's direction
  (`TEXT_DIRECTION_LOCALE`), so a Latin name starts at the right like the words around it. The
  D-pad, touchpad and air mouse keep their physical directions; the "luxlink" wordmark stays LTR.
- **Fitting**: tab names shrink to 10 sp before they are cut, remote key names to 9 dp (as before,
  then an ellipsis); every one-line label fits a 384 dp wide phone in every language.
- Keyboard key caps on the Text page (ESC, TAB, ENTER, HOME, END, SPACE, CTRL+C, ALT+TAB) stay the
  names printed on a PC keyboard.

The labels of "How to check" in every language:

| Language (folder) | Allow network search | Link phone | Remote | Pointer | Pointer and mouse | Show screen | Stop showing | More | Mini remote |
|---|---|---|---|---|---|---|---|---|---|
| en (`values`) | Allow network search | Link phone | Remote | Pointer | Pointer and mouse | Show screen | Stop showing | More | Mini remote |
| ru (`values-ru`) | Разрешите поиск в сети | Привязать телефон | Пульт | Указка | Указка и мышь | Показать экран | Остановить показ | Ещё | Мини-пульт |
| uk (`values-uk`) | Дозволити пошук у мережі | Прив’язати телефон | Пульт | Вказівка | Вказівка й миша | Показати екран | Зупинити показ | Ще | Міні-пульт |
| de (`values-de`) | Netzwerksuche erlauben | Handy verbinden | Fernbedienung | Zeiger | Zeiger und Maus | Bildschirm zeigen | Anzeige beenden | Mehr | Mini-Fernbedienung |
| ja (`values-ja`) | ネットワーク検索を許可 | スマホをリンク | リモコン | ポインター | ポインターとマウス | 画面を映す | 映すのをやめる | その他 | ミニリモコン |
| ko (`values-ko`) | 네트워크 검색 허용 | 휴대폰 연결 | 리모컨 | 포인터 | 포인터와 마우스 | 화면 띄우기 | 띄우기 중지 | 더보기 | 미니 리모컨 |
| zh-CN (`values-zh-rCN`) | 允许网络搜索 | 关联手机 | 遥控器 | 指针 | 指针和鼠标 | 投屏 | 停止投屏 | 更多 | 迷你遥控器 |
| zh-TW (`values-zh-rTW`) | 允許網路搜尋 | 連結手機 | 遙控器 | 指標 | 指標和滑鼠 | 投放畫面 | 停止投放 | 更多 | 迷你遙控器 |
| ar (`values-ar`) | السماح بالبحث في الشبكة | ربط الهاتف | جهاز التحكم | المؤشر | المؤشر والماوس | عرض الشاشة | إيقاف العرض | المزيد | جهاز تحكم مصغّر |
| es (`values-es`) | Permitir la búsqueda en la red | Vincular móvil | Mando | Puntero | Puntero y ratón | Mostrar pantalla | Dejar de mostrar | Más | Minimando |
| fr (`values-fr`) | Autoriser la recherche réseau | Associer le téléphone | Télécommande | Pointeur | Pointeur et souris | Afficher l’écran | Arrêter l’affichage | Plus | Mini télécommande |
| it (`values-it`) | Consenti la ricerca in rete | Collega telefono | Telecomando | Puntatore | Puntatore e mouse | Mostra schermo | Interrompi | Altro | Mini telecomando |
| pt (`values-pt`) | Permitir a busca na rede | Vincular celular | Controle | Ponteiro | Ponteiro e mouse | Mostrar tela | Parar de mostrar | Mais | Minicontrole |
| pl (`values-pl`) | Zezwól na wyszukiwanie w sieci | Połącz telefon | Pilot | Wskaźnik | Wskaźnik i mysz | Pokaż ekran | Przestań pokazywać | Więcej | Minipilot |
| nl (`values-nl`) | Zoeken in het netwerk toestaan | Telefoon koppelen | Afstandsbediening | Aanwijzer | Aanwijzer en muis | Scherm tonen | Stoppen met tonen | Meer | Mini-afstandsbediening |
| da (`values-da`) | Tillad netværkssøgning | Forbind telefon | Fjernbetjening | Markør | Markør og mus | Vis skærm | Stop visning | Mere | Minifjernbetjening |
| nb (`values-nb`) | Tillat nettverkssøk | Koble til telefon | Fjernkontroll | Peker | Peker og mus | Vis skjerm | Slutt å vise | Mer | Minifjernkontroll |
| sv (`values-sv`) | Tillåt nätverkssökning | Koppla telefon | Fjärrkontroll | Pekare | Pekare och mus | Visa skärm | Sluta visa | Mer | Minifjärrkontroll |
| fi (`values-fi`) | Salli verkkohaku | Yhdistä puhelin | Kaukosäädin | Osoitin | Osoitin ja hiiri | Näytä näyttö | Lopeta näyttäminen | Lisää | Minikaukosäädin |
| ro (`values-ro`) | Permite căutarea în rețea | Conectează telefonul | Telecomandă | Indicator | Indicator și mouse | Afișează ecranul | Oprește afișarea | Mai mult | Minitelecomandă |
| tr (`values-tr`) | Ağda aramaya izin ver | Telefonu bağla | Kumanda | İşaretçi | İşaretçi ve fare | Ekranı göster | Göstermeyi durdur | Diğer | Mini kumanda |
| el (`values-el`) | Να επιτρέπεται η αναζήτηση στο δίκτυο | Σύνδεση κινητού | Τηλεχειριστήριο | Δείκτης | Δείκτης και ποντίκι | Προβολή οθόνης | Διακοπή προβολής | Άλλα | Μίνι τηλεχειριστήριο |
| id (`values-in`) | Izinkan pencarian jaringan | Tautkan ponsel | Remote | Penunjuk | Penunjuk dan mouse | Tampilkan layar | Berhenti menampilkan | Lainnya | Remote mini |
| ms (`values-ms`) | Benarkan carian rangkaian | Pautkan telefon | Alat kawalan | Penuding | Penuding dan tetikus | Paparkan skrin | Henti paparan | Lagi | Alat kawalan mini |
| vi (`values-vi`) | Cho phép tìm trong mạng | Liên kết điện thoại | Điều khiển | Con trỏ | Con trỏ và chuột | Chiếu màn hình | Dừng chiếu | Thêm | Điều khiển mini |
| th (`values-th`) | อนุญาตการค้นหาในเครือข่าย | เชื่อมโทรศัพท์ | รีโมต | ตัวชี้ | ตัวชี้และเมาส์ | แสดงหน้าจอ | หยุดแสดง | เพิ่มเติม | รีโมตขนาดเล็ก |

## The transport choice (`select/Transport.kt`)

For each device, in this order, the first possible one wins; the user can pin another per device
(it is used only while possible):

1. **LuxMIPS projector on the same network → Miracast over Wi-Fi.** UDP, so a lost packet costs
   frames only until the next key frame (asked for at once), never a TCP stall; 60 fps measured.
   luxmiracast is an app: with a paired remote LuxLink opens it and presses OK itself; without, the
   card says "open Apps › Miracast on the projector".
2. **Stock HiChip receiver on the network → HiChip protocol** (TCP 8980/8981/8982).
3. **HiChip QR code asking for Wi-Fi Direct → HiChip over Wi-Fi Direct** (phone = group owner).
4. **A Wi-Fi Display sink without a shared network → Miracast over Wi-Fi Direct.**

LuxCast (luxcastd, LXC2) is detected and shown but not used for casting: it is the only encrypted
path, but it runs over TCP (the shared Wi-Fi's stalls showed in its 250 ms rows) and a separate
Android sender already exists (`luxmips/android/luxcast`, API 33+). It is the natural fifth
transport ("private") when the app gets X25519/ChaCha20 for API 26.

## Differences from the stock HiChip sender

Its weaknesses are listed in `docs/hclink/PROTOCOL.md` 9.2; what LuxLink does instead:

- Miracast path: the tail of every frame leaves at once (each PES ends an RTP datagram; GStreamer
  held it ~24 ms), the PES length is set whenever it fits so the sink completes a frame with its
  last byte, and an unbounded PES always ends in a stuffing packet (sink latency 6–7 ms instead of
  25 ms with the GStreamer sender); low-latency and real-time encoder keys; repeat-previous-frame
  instead of an overlay hack; IDR with SPS/PPS on request; PTS/PCR on one clock with the sound.
- Security on the remote: HMAC session per luxremote's design; the pairing token never leaves the
  phone. The HiChip listeners accept only the receiver.
- One list, automatic choice with its reason, one tap. Wi-Fi lock in low-latency mode and a wake
  lock while casting; the phone's own speaker silenced (restored afterwards, even after a crash).

## Android versions

- minSdk 26. **Sound capture needs Android 10 (API 29)**; before that the cast is silent.
  `KEY_LOW_LATENCY` needs 30; `KEY_MAX_FPS_TO_ENCODER`, `KEY_PREPEND_HEADER_TO_SYNC_FRAMES`,
  `KEY_MAX_B_FRAMES` need 29 (SPS/PPS are prepended by hand on older ones); Wi-Fi Direct sink
  filtering by WFD info needs 30 (older phones list every peer).
- Current Android practice (16/17) followed: edge to edge everywhere with insets for bars, cutout
  and keyboard (enforced for targetSdk 35+, no opt-out from 16); predictive back on
  (`enableOnBackInvokedCallback`); no orientation lock, content limited to a readable width on
  tablets, foldables and desktop windows (Android 16+ ignores orientation/resizability limits at
  ≥ 600 dp, and Android 17 removes the opt-out); camera preview sized from the window, not the
  screen; system haptics (`performHapticFeedback`, VibratorManager, predefined effects); themed
  monochrome icon; Android 12 splash in the app's colours; per-app language (`localeConfig`);
  `mediaProjection` foreground service with a Stop action and an Android 16 Live Update request
  (status chip with the frame rate); notification permission asked before casting; TalkBack
  actions on the D-pad.

## Build and test

The published source does not carry the Gradle wrapper jar (a binary). Use an installed Gradle, or run `gradle wrapper` once to recreate `gradle/wrapper/gradle-wrapper.jar` and use `./gradlew`.

```sh
cd luxmips/src/luxlink-android
export JAVA_HOME=/usr/lib/jvm/java-21-openjdk      # AGP 9.5 needs JDK 17-21
gradle :proto:test                                 # 47 tests: muxer vs a luxmiracast-like demuxer, RTSP/MICE session on loopback,
                                                   # remote vs a MAC-checking server, air mouse geometry, stabilisation and the KDE
                                                   # curves, automatic bitrate, HiChip vs a stock receiver, DNS, selection
gradle :app:lintDebug                              # 0 errors
tools/qa/crashhunt.sh                              # on a connected phone (adb); screenshots into $QA_OUT
gradle :tools:installDist                          # tools/build/install/luxlink-tool/bin/luxlink-tool
./build-release.sh ../../../images/releases/2026-11-27-luxlink
```

Hardware tests (from `workspace/`, each under the device lock, each leaves the menu in front):

```sh
M=/path/to/media    # t720p60_high.h264, t720p60_baseline.h264, tone440.aac (ffmpeg commands in tools/it/mira-it.sh's comments)
flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/mira-it.sh $M aac 40       # MICE, temporary auto-accept app
CONNECT=1 flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/mira-it.sh $M lpcm 40   # sink connects directly
flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/mira-auto-it.sh $M 20       # the one-tap flow through the remote
flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/remote-it.sh
flock -w 600 scratchpad/device/screen.lock luxmips/src/luxlink-android/tools/it/dlna-it.sh CLIP.mp4
```

Test media: `ffmpeg -f lavfi -i testsrc2=size=1280x720:rate=60 -t 45 -c:v libx264 -profile:v high
-preset veryfast -tune zerolatency -bf 0 -refs 1 -g 120 -sc_threshold 0 -b:v 8M -maxrate 8M
-bufsize 1600k -x264-params repeat-headers=1 -f h264 t720p60_high.h264`, and a quiet AAC tone
(`sine=frequency=440,volume=0.06`, `-f adts`).

## Measured on the projector (27 November 2026, laptop on the same Wi-Fi as a stand-in for the phone)

| Run | Shown / sent | Lost | fps | Sink latency (first packet → flip) |
|---|---|---|---|---|
| MICE, 720p60 CHP 8 Mbit/s + AAC, 40 s | 2400 / 2400, 0 dropped, 0 decode errors | 0 | 60.0 (59.0–61.0 per second) | 6–7 ms |
| direct, 720p60 CHP + LPCM, 40 s | 2400 / 2400 | 0 | 60.0 | 6–7 ms |
| direct, 720p60 CHP + AAC, 40 s | 2349 / 2400 (51 dropped after 3 lost packets, waiting for the file's next key frame; an encoder answers the IDR request at once) | 3 | 60.0 | 7 ms (14 ms in the loss second) |
| one-tap flow (remote opens Miracast, OK), 20 s + 15 s | 1196 / 1200, 900 / 900 | 0 | 60.0 | 6–7 ms |
| MICE + LuxLink source-address TLV, LPCM, 20 s | 1200 / 1200 | 0 | 59.7–59.9 | 6 ms |

Sender side: send interval p50/p95/max 16.7 ms, no late frames, 7.95 Mbit/s. luxmiracast CPU
17.6–23.6 % of one core. Logs: `scratchpad/luxlink-20261127/`.

## Not done / still to verify on the phone

- Since 0.2.0 the UI, discovery, pairing, the remote and the air mouse were used on a Pixel
  phone. Not yet run on a phone in a scripted test: a full cast (MediaProjection consent needs a
  tap by hand) with its real encoder latency, the automatic bitrate under loss,
  AudioPlaybackCapture, the bubble, and Wi-Fi Direct.
- **Networks that rewrite client-to-client addresses** (seen once tonight: the projector saw
  10.20.88.1 for the laptop and could not connect back for RTSP). MS-MICE has no field for the
  source's address; LuxLink sends one as TLV 0x80 (ignored by today's luxmiracast, verified), and
  `server-patches/luxmiracast-source-ipv4.patch` makes luxmiracast try it on every other connect
  attempt. Not installed.
- DLNA pushes links only (the renderer fetches them); a local video goes to the wall through the
  remote's upload (Apps › Video), which plays it at once.
- HiChip: no stock receiver to test against; HCLink's JPEG mode (codec 1) is not implemented
  (the sender always uses H.264; a receiver that asks for JPEG gets H.264).
- Wi-Fi Direct: an ordinary app cannot set its own WFD information element (Android reserves
  `setWfdInfo` for system apps), so sinks see no RTSP port and must use the default 7236.
- LuxCast (LXC2) as a transport, Opus, UIBC (sink input back to the phone), HDCP.
