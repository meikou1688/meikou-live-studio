#pragma once

#include <QString>

// Microsoft Store 版：同一份程式，用 MSIX 套件安裝（Windows 會給它「套件身分」），執行時才判斷。
// 商店版的差別（原因見 docs/store/README.md）：
// - 更新由 Microsoft Store 負責，不檢查也不下載 GitHub 的安裝檔
// - 不下載 yt-dlp／Deno，所以不能直接貼 YouTube、Facebook 的網頁網址
// - 套件裡沒有虛擬攝影機元件（要用系統管理員權限寫入系統、解除安裝清不掉），會議模式用 NDI
// macOS 與一般的 Windows 安裝檔、免安裝版完全不受影響（IsStoreEdition() 一律是 false）。
namespace meikou {

bool IsStoreEdition();

// 給「檔案總管」等其他程式開啟的路徑。商店版寫到 AppData 的檔案，Windows 實際上放在套件自己的資料夾，
// 本程式看得到、檔案總管卻找不到，所以要換成真正的位置。其他版本原樣傳回。
QString ShellPath(const QString &path);

} // namespace meikou
