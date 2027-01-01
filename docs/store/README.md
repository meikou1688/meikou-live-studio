# Microsoft Store 版（MSIX）

查證日期：2027-01-01。規定會變，送審前請再看一次官方文件。

## 為什麼用 MSIX，不用現有的 Setup.exe

| | MSIX（採用） | 現有安裝檔（Setup.exe） |
| --- | --- | --- |
| 簽章 | 微軟免費簽 | 要自己買憑證（一年約 150～300 美元），安裝檔和裡面每個 exe、dll 都要簽 |
| 更新 | Microsoft Store 自動更新 | 每一版都要自己換網址重送 |
| 解除安裝 | Windows 整個清乾淨 | 由安裝程式負責 |

來源：[簽章選項](https://learn.microsoft.com/windows/apps/package-and-deploy/code-signing-options)、[MSI／EXE 要求](https://learn.microsoft.com/windows/apps/publish/publish-your-app/msi/app-package-requirements)、[商店政策 7.20](https://learn.microsoft.com/windows/apps/publish/store-policies)（2026-10-22 生效）。
Azure Artifact Signing 的個人帳號只開放美國與加拿大，台灣不能用。

## 跟一般 Windows 版的差別

同一次編譯、同一個 exe。`meikou/src/StoreEdition.cpp` 在執行時看有沒有「套件身分」，有就是商店版。

| 功能 | 商店版 | 原因 |
| --- | --- | --- |
| 檢查更新 | 拿掉，由商店更新 | 不能在套件外另外安裝自己的 Setup.exe |
| 虛擬攝影機 | 不含，會議模式用 NDI | 要用系統管理員權限寫入系統，解除安裝清不掉（政策 10.2.7） |
| 貼 YouTube／Facebook 網頁網址 | 不支援；RTMP／SRT／RTSP／HLS 照常 | 會下載並執行 yt-dlp、Deno（10.2.2），解析影片也有內容權利的疑慮（11.2） |

macOS 版不受影響（`IsStoreEdition()` 一律是 false）。

虛擬攝影機以後可以改用 Windows 11 的 `MFCreateVirtualCamera` 重做，就不需要系統管理員權限。

## 檔案

- `installer/store/identity.json`：Partner Center 的產品身分。2027-01-01 已填入正式的值（Store ID `9NSFBD7T9LVG`）。**不可以改**，改了就不能上傳到同一個產品。名稱要在 2027-04-01 前送審，不然會被釋出。
- `installer/store/AppxManifest.xml`：套件資訊、權限、防火牆規則。
- `installer/store/make-msix.ps1`：把免安裝版做成 MSIX。
- `installer/store/test-msix.ps1`：用臨時的測試憑證安裝、從套件啟動跑完整巡檢、移除。
- `tools/store-assets.py`：從 logo 產生圖示。

CI 的 `Microsoft Store package` 工作會做出 MSIX（Actions 的 `microsoft-store`，保留 90 天）、跑巡檢與 Windows App Certification Kit。它不影響發布，MSIX 也不放進 GitHub Release，因為沒有簽章的 MSIX 使用者裝不起來。

版本號：`2.0.0-m2.132` 對應 `2.0.132.0`，商店規定第四段一定是 0。

## 權限

- `runFullTrust`：一般桌面程式都需要。這是受限權限，送審時要填說明。
- `graphicsCaptureWithoutBorder`：擷取螢幕或視窗時不要出現黃色外框。

## 授權

- 本程式是 GPL-2.0-or-later。[開發者合約](https://query.prod.cms.rt.microsoft.com/cms/api/am/binary/RE4OG2b)允許上架開源軟體，由開發者負責遵守授權、提供原始碼，也可以用自己的授權條款。送審時在「其他授權條款」填 GPL 與原始碼網址，不要留白，留白會套用微軟的標準條款。
- 前例：[OBS Studio](https://apps.microsoft.com/detail/XPFFH613W8V6LV) 由 OBS Project 以 GPL 上架。
- NDI：只用 MIT 授權的標頭檔，NDI Runtime 由使用者自行安裝。商店說明第一次提到要寫「NDI®」並附 ndi.video，也要說明需要另外安裝（政策 10.2.4）。
- Tailscale（tsnet）是 BSD-3-Clause。說明文字只描述功能，不要讓人以為是 Tailscale 官方產品。
- 商店名稱、關鍵字不可以用 OBS、NDI、Tailscale、YouTube 等別人的產品名稱（政策 10.1.3）。
