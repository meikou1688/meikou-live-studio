#!/usr/bin/env python3
"""巡檢在 Mac 上當掉時，把系統的當機報告複製到指定資料夾，並印出當掉那條執行緒的呼叫堆疊。"""
import glob
import json
import os
import shutil
import sys
import time

FOLDERS = (os.path.expanduser("~/Library/Logs/DiagnosticReports"), "/Library/Logs/DiagnosticReports")

reports = []
for _ in range(30):  # 系統要過幾秒才寫好報告
    reports = [f for d in FOLDERS for f in glob.glob(d + "/Meikou*.ips") if time.time() - os.path.getmtime(f) < 120]
    if reports:
        break
    time.sleep(1)
if not reports:
    sys.exit("no crash report")

path = max(reports, key=os.path.getmtime)
time.sleep(1)
shutil.copy(path, os.path.join(sys.argv[1], "crash.ips"))
with open(path, encoding="utf-8") as f:
    f.readline()  # 第一行是另一個 JSON（摘要）
    r = json.load(f)
print("crash:", r.get("exception"), r.get("termination"))
images = r.get("usedImages", [])
for t in r.get("threads", []):
    if not t.get("triggered"):
        continue
    print("thread:", t.get("name") or t.get("queue") or t.get("id"))
    for fr in t.get("frames", []):
        i = fr.get("imageIndex", -1)
        name = images[i].get("name") if 0 <= i < len(images) else "?"
        print(f"  {name}  {fr.get('symbol', '?')} + {fr.get('symbolLocation', fr.get('imageOffset'))}")
