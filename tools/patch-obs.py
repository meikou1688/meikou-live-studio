#!/usr/bin/env python3
"""編譯前對 OBS 原始碼做的小修改（Windows 與 macOS 的 CI 都會執行，從儲存庫根目錄執行）。

obs-studio 是官方原始碼的子模組，不直接改它；要改的地方集中在這裡。
找不到要改的那一行就讓編譯失敗：OBS 改版時要回來確認，不能默默用沒改過的版本。
"""
import pathlib
import sys

PATCHES = [
    # 推流斷線後重試的間隔每次乘 1.5 倍，OBS 的上限是 15 分鐘：網路斷幾分鐘再恢復，可能又要空等好幾分鐘。
    # 改成最多等 10 秒（次數在 Engine.cpp 的 kReconnectTries）
    (
        "obs-studio/libobs/obs-output.c",
        "#define RECONNECT_RETRY_MAX_MSEC (15 * 60 * 1000)",
        "#define RECONNECT_RETRY_MAX_MSEC (10 * 1000)",
    ),
]

for name, old, new in PATCHES:
    path = pathlib.Path(name)
    data = path.read_bytes()
    if new.encode() in data:
        print(f"{name}: already patched")
        continue
    if data.count(old.encode()) != 1:
        sys.exit(f"{name}: expected exactly one '{old}'; check whether OBS changed it")
    path.write_bytes(data.replace(old.encode(), new.encode()))
    print(f"{name}: {new}")
