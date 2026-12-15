# Meikou Live Studio：開發與發布規則（嚴格執行）

這份規則給所有在這個儲存庫工作的人與 Claude 工作階段。違反規則的變更不能發布。

## 規則一：Windows 與 macOS 兩版一起做、一起發布

1. **任何更新或除錯，都要同時做 Windows 與 macOS 兩版。** 不可以只修一個平台、另一個平台之後再補。
2. **只在一個平台出現的問題，也要檢查另一個平台。** 有同樣問題就一起修；確認沒有，要在 commit 說明寫清楚「另一平台已檢查、不受影響」與原因。
3. **平台專屬的程式碼**（`#ifdef _WIN32`、`#ifdef __APPLE__`、`installer/`、`meikou/cmake/macos/`、workflow 裡 Windows／macOS 各自的步驟）改了一邊，另一邊要有對應的修改，或在 commit 說明寫明為什麼不需要。
4. **兩個平台都編譯成功、自動巡檢都 0 項失敗，才可以發布與交付。** 只有一邊通過時一律不發布、不交付、不提供下載，也不能先給使用者其中一版。
5. **發布一定由 CI 完成。** 不可以手動建立 Release、手動上傳安裝檔或手動打 `v*` 標籤。

## 規則二：自動把關（程式裡已經強制）

- `.github/workflows/build.yml`
  - `Self-test gate`：兩個平台都要有巡檢報告，`failed == 0`，而且實際安裝測試（`install.json`）每一項都要通過。
  - `Publish pre-release`：只有 gate 成功才會執行。發布前，「Both platforms must be complete」步驟會再檢查一次：Windows Setup.exe、Windows 免安裝 zip、macOS .pkg、macOS zip 四個檔案都要在，兩份巡檢報告都要 0 失敗。少一樣就不發布。
- 程式內的自動更新（`meikou/src/Updater.cpp`）：同一個 Release 裡要同時有 Windows 與 macOS 安裝檔，才會被當成新版本。只有單一平台的 Release 不會推給任何使用者。
- **不可以為了讓發布通過，而放寬或拿掉上面任何一道檢查。** 巡檢失敗要修程式。如果確定是測試機環境造成的不穩定，要先把那項測試改穩，並在 commit 說明寫明原因。

## 規則三：交付流程

1. 在兩個平台實作、修改。
2. 在 `meikou/resources/CHANGELOG.md` 的「## 下一版」底下寫這次更新的內容，用繁體中文，寫給使用者看。
3. 推送前先 `git pull --rebase`，因為可能有其他工作階段也在推送。
4. 等 CI：Windows、macOS、Self-test gate 三個都通過，Release 才會自動建立。
5. 從這個 Release 下載兩個平台的安裝檔，核對 SHA-256，再一起交付給使用者：
   - Windows Setup.exe 壓縮成 zip；
   - macOS .pkg 壓縮成 zip；
   - 同時放一份到使用者的「文件\Meikou Live Studio 安裝檔」。
6. 交付後一定要做本機全系統備份（規則五）。

## 規則四：上游更新一定要跟（OBS、NDI 與其他影響本軟體的元件）

1. **只要上游有更新，我們就要一起更新。** 修正版、小改版、大改版都要跟，不可以停在舊版。
   上游包含：
   - OBS 核心（含 OBS 帶進來的 Qt、FFmpeg 等相依套件）；
   - NDI（SDK 標頭與 NDI Runtime）；
   - yt-dlp、Deno；
   - Tailscale（內建連線元件 `meikou/tailnet` 用的 tsnet；Dependabot 每週檢查，Go 版本跟著 go.mod）；
   - GitHub Actions 元件與測試機；
   - 其他之後加入、會影響本軟體功能的元件。
2. **自動化**：`.github/workflows/obs-core-update.yml`（Upstream updates）每週一、週四檢查。
   - OBS 正式版發布滿 3 天就跟（避開緊急修正版）。
   - NDI SDK、Actions 元件（Dependabot）也一起檢查。
   - 有更新就開分支，在 Windows 與 macOS 編譯並跑完整巡檢；兩個平台都通過，就自動合併並發布。
   - 另外每週用最新的 NDI Runtime、yt-dlp、Deno 與測試機，把整套程式重新巡檢一次。
3. **沒通過的更新不能放著不管。** 自動化會開問題單「需要修正：…」。看到這種問題單要優先處理：在該分支上修正，Windows 與 macOS 兩版一起修，通過後發布。不可以因為不好修就停在舊版。
4. **OBS 小改版或大改版合併後**，會另外開一張「評估 OBS x.y 新功能」的問題單。要逐項看 OBS 的新功能，把對直播穩定與多樣性有幫助的加進來，一樣兩版一起做。
5. **程式內也要跟著更新**：yt-dlp 每 7 天自動更新一次，Deno 每 30 天自動換成官方最新版，下載後都會核對 SHA-256。
6. 跟隨上游更新時，規則一到規則三一樣適用。

## 規則五：每次功能更新都要做本機全系統備份（使用者 2026-12-09 要求）

1. **每次功能更新正式發布後**（包含修正、上游更新；Release 由 CI 建立、兩個平台都通過之後），都要在使用者電腦做一次全系統備份。沒有備份就不算交付完成。
2. 位置：使用者的「文件\Meikou Live Studio 備份」，每份一個資料夾「MeikouLiveStudio-備份-<版本>-<日期>」。
3. 內容（由 `tools/local-backup.sh` 產生，不要手動拼湊）：
   - 原始碼：全部分支與完整歷史的 git bundle（可直接 `git clone`）＋該版原始碼 zip；
   - 安裝檔：該版 Release 的全部檔案（Windows Setup.exe、免安裝 zip、macOS .pkg、macOS zip、兩份巡檢報告），逐一核對 SHA-256；
   - MANIFEST.txt（版本、commit、OBS 子模組版本、每個檔案的 SHA-256）與「還原說明.txt」；
   - 另外放一份最新的規格決策文件（專案文件「Meikou-Live-Studio-規格決策.md」）。
4. **只保留最新兩份。** 腳本會刪掉更舊的；沒有刪除權限時（結束碼 3）要向使用者申請刪除權限再刪，不可以留著不管。
5. 執行方式：透過使用者電腦的連線（device_bash）執行 `tools/local-backup.sh <版本> "$HOME/mnt/文件/Meikou Live Studio 備份" <規格文件路徑>`。寫進使用者資料夾比較慢，結束碼 2 表示還沒複製完，重複執行同一個指令直到結束碼 0。使用者電腦沒有連線時，要告訴使用者備份還沒做，連線後立刻補做。
6. Release 少了任何一個平台的安裝檔，腳本會拒絕備份（規則一）。

## 其他固定規則

- 公開 GPL 儲存庫；每次變更都推送到這裡，也就是備份。
- 串流金鑰只存在使用者電腦，不可以進儲存庫，也不可以出現在記錄檔。
- 不使用付費服務。只用免費的 GitHub Actions 與免費元件。
- 不要在儲存庫根目錄執行 `git add -A`（`obs-studio` 是子模組），要逐一指定檔案。
- workflow 引用的 action 一律固定到完整的 commit SHA。
