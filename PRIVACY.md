# Privacy policy（隱私權政策）

**This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.**

Meikou Live Studio 不收集、不上傳任何使用資料或個人資料，沒有廣告，也沒有使用統計（telemetry）。程式只在你使用下列功能時連線，每一項都可以不用或關閉。

最後更新 Last updated：2027-01-01。適用 Windows（含 Microsoft Store 版）與 macOS 版。

**English summary.** Meikou Live Studio does not collect, sell or share personal information, and has no ads, accounts or telemetry. Camera, microphone, screen and audio are processed only on your computer; they leave it only when you start a stream, NDI output or virtual camera, and only to the destination you chose. Stream keys, settings and logs stay on your computer and are never sent to us. You can delete them at any time (see below), and uninstalling the Microsoft Store edition removes them. The table below lists every network connection the program can make and how to turn it off.

## Camera, microphone and screen（攝影機、麥克風與螢幕）

- 程式會使用你選擇的攝影機、麥克風、系統聲音、螢幕或視窗，用來導播、錄影與直播。
- 畫面與聲音只在你的電腦處理。只有你按「開始推流」、開啟 NDI 輸出或虛擬攝影機時，才會送到你指定的地方；錄影檔存在你電腦的「影片」資料夾。
- 我們（開發者）收不到、也看不到這些畫面與聲音。

## Microsoft Store edition（Microsoft Store 版的差別）

- 由 Microsoft Store 更新：不會連到 GitHub 檢查或下載更新。
- 不會下載 yt-dlp 與 Deno，也不能播放 YouTube、Facebook 等網頁網址。
- 不含虛擬攝影機。
- 從 Microsoft Store 下載、更新與評論時，適用 [Microsoft 隱私權聲明](https://privacy.microsoft.com/privacystatement)。

## Network connections the program can make（程式可能的連線）

| 功能 Feature | 連到哪裡 Where | 什麼時候 When | 怎麼關閉 How to turn off |
| --- | --- | --- | --- |
| 檢查更新 Update check | `api.github.com`（本專案的 GitHub Releases） | 啟動時，或按「說明 → 檢查更新」 | 「說明 → 啟動時自動檢查更新」取消勾選；不按「檢查更新」就不會連線 |
| 下載更新 Update download | `github.com`（本專案的 Releases） | 只有你在更新視窗按「下載並安裝」 | 不按就不會下載 |
| 推流 Streaming | 你自己填的推流網址（YouTube、Facebook、Twitch 或其他 RTMP／SRT／WHIP 伺服器） | 按「開始推流」 | 不推流就不會連線 |
| 網路影片 Web video | 你貼上的網址（YouTube、Facebook 等）；第一次使用時從 `github.com` 下載開源工具 yt-dlp 與 Deno（核對 SHA-256） | 只有你新增「網路影片」訊號源 | 不使用這個訊號源 |
| 網路串流訊號源 Network sources | 你填的 RTMP／SRT／RTSP／HLS 位址 | 只有你新增這類訊號源 | 刪除訊號源 |
| NDI | 區域網路內的 NDI 裝置（使用你自行安裝的官方 NDI Runtime） | 只有你使用 NDI 訊號源或開啟 NDI 輸出 | 不使用 NDI |
| 手機攝影機 Phone camera | 區域網路內的 Meikou Live Mobile（UDP 47800、TCP 47801、SRT 9001 起，畫面以 AES-128 加密） | 只有你新增「手機攝影機」訊號源 | 刪除訊號源 |
| 外網連線 Remote access | 你家裡的路由器（UPnP，請它開啟上列連接埠並查詢對外 IP） | 只有你在手機攝影機視窗勾選「外網連線」 | 取消勾選，程式會刪除開啟的連接埠 |
| 內建 Tailscale Built-in Tailscale | Tailscale 官方的協調伺服器與中繼伺服器（`controlplane.tailscale.com`、DERP），或你自己填的 Headscale 伺服器；登入資料存在這台電腦的應用程式資料夾 `tailnet`；不上傳除錯記錄 | 只有你在手機攝影機視窗勾選「內建 Tailscale」 | 取消勾選；按「登出」會清除這台電腦在 tailnet 的登入 |
| 內建虛擬攝影機 Virtual camera（Windows） | 不連網路，只在這台電腦提供攝影機畫面給會議軟體 | 只有你在「會議模式」開啟 | 關閉，或「移除虛擬攝影機」 |

## Data stored on your computer（存在你電腦上的資料）

- 專案設定、串流金鑰、紀錄檔都只存在你的電腦（Windows：`%APPDATA%\Meikou\Meikou Live Studio`；macOS：`~/Library/Application Support/Meikou/Meikou Live Studio`）。
- 串流金鑰不會寫進專案匯出檔，紀錄檔裡也會遮蔽。
- 「匯出問題報告」只會把最近的紀錄檔與系統資訊存成檔案放到桌面，不會自動上傳；要不要傳給別人由你決定。

- Microsoft Store 版的資料放在套件自己的資料夾（`%LOCALAPPDATA%\Packages\` 底下），解除安裝時 Windows 會一起刪除；錄影檔與匯出的問題報告會留下。
- 刪除資料：關閉程式後刪掉上面的資料夾，專案、串流金鑰與紀錄檔就全部清除。

## Third-party services（第三方服務）

連到下列服務時，適用它們自己的隱私權政策：

- GitHub（檢查與下載更新、下載 yt-dlp／Deno）：<https://docs.github.com/site-policy/privacy-policies/github-general-privacy-statement>
- 你選擇推流或播放的平台，例如 YouTube／Google：<https://policies.google.com/privacy>、Facebook／Meta：<https://www.facebook.com/privacy/policy>、Twitch：<https://www.twitch.tv/p/legal/privacy-notice/>
- NDI（Vizrt）：<https://ndi.video/>

## Contact

- Email：<meikou.tw@gmail.com>
- <https://github.com/meikou1688/meikou-live-studio/issues>（公開，請不要貼上串流金鑰或個人資料 / public; please do not post stream keys or personal information）
