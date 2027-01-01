#pragma once

#include <QString>
#include <QStringList>

#include <functional>

class QWidget;
class QMenu;

namespace meikou {

class Engine;
class MainWindow;

// 介面檢查：文字被切掉、元件互相蓋住、超出外框、被擠扁、按鈕空白、選單放不進螢幕
QStringList AuditWidget(QWidget *top, const QString &where);
QStringList AuditMenu(QMenu *menu, const QString &where);

// 把主視窗（各種大小、每個分頁、清單與表格）、每個對話視窗、每個選單都打開檢查一遍。
// 自己建立的測試場景與疊加，檢查完會移除。report(項目, 通過, 說明)
void RunUiAudit(Engine &engine, MainWindow *window, const QString &shotsDir,
		const std::function<void(const QString &, bool, const QString &)> &report);

// 只做介面檢查（--uicheck，改版面時快速確認用；正式巡檢 --selftest 也會做同樣的檢查）。回傳沒通過的項目數
int RunUiCheck(const QString &configDir, const QString &shotsDir);

} // namespace meikou
