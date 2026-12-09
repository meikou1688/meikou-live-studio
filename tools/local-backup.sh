#!/usr/bin/env bash
# Meikou Live Studio 全系統本機備份（CLAUDE.md 規則五）
#
# 每次功能更新正式發布後執行，在使用者電腦的備份資料夾建立一份完整備份，只保留最新兩份。
# 內容：
#   原始碼/   全部分支與完整歷史（git bundle，可直接 git clone）＋ 這一版的原始碼 zip
#   安裝檔/   這一版 Release 的全部檔案（Windows Setup.exe、免安裝 zip、macOS .pkg、macOS zip、兩份巡檢報告），逐一核對 SHA-256
#   MANIFEST.txt  版本、commit、OBS 子模組版本、每個檔案的 SHA-256
#   還原說明.txt
#
# 用法：tools/local-backup.sh <版本，例如 2.0.0-m2.86> <備份資料夾> [額外要放進去的檔案…]
#
# 寫進使用者資料夾比較慢（約 1 MB/秒），一次呼叫約 90 秒就先停：
#   結束碼 0 ＝ 完成；2 ＝ 還沒複製完，再執行一次同樣的指令就會接著做；
#   3 ＝ 完成了，但舊備份要刪除、沒有刪除權限（向使用者申請後再執行一次）；其他 ＝ 失敗。
set -euo pipefail

REPO="meikou1688/meikou-live-studio"
VERSION="${1:?需要版本，例如 2.0.0-m2.86}"
ROOT="${2:?需要備份資料夾}"
shift 2
EXTRA=("$@")
KEEP=2
BUDGET="${MEIKOU_BACKUP_BUDGET:-90}"
TAG="v${VERSION}"
START=$SECONDS

STAGE_BASE="$HOME/.meikou-backup-stage"
mkdir -p "$STAGE_BASE"
# 同一版本沿用同一個名稱（日期取第一次建立的那天）
if [ -f "$STAGE_BASE/$VERSION.name" ]; then
  NAME="$(cat "$STAGE_BASE/$VERSION.name")"
else
  NAME="MeikouLiveStudio-備份-${VERSION}-$(date +%Y%m%d)"
  echo "$NAME" > "$STAGE_BASE/$VERSION.name"
fi
STAGE="$STAGE_BASE/$NAME"
DEST="$ROOT/$NAME"
PART="$ROOT/.${NAME}.partial"

# ---------------------------------------------------------------- 1. 在暫存區準備好整份備份（快）
# 下載也可能超過一次呼叫的時間：已經下載好、核對過的檔案會留著，下次接著做
if [ ! -f "$STAGE/.ready" ]; then
  mkdir -p "$STAGE/原始碼" "$STAGE/安裝檔"
  WORK="$STAGE_BASE/$VERSION.work"
  mkdir -p "$WORK"

  echo "== 讀取 Release ${TAG}"
  [ -s "$WORK/release.json" ] || curl -sSfL "https://api.github.com/repos/${REPO}/releases/tags/${TAG}" -o "$WORK/release.json"
  python3 - "$WORK/release.json" > "$WORK/assets.tsv" <<'PY'
import json, sys
r = json.load(open(sys.argv[1], encoding="utf-8"))
if r.get("draft"):
    sys.exit("這個 Release 還是草稿")
for a in r["assets"]:
    print("\t".join([a["name"], a["browser_download_url"], (a.get("digest") or "").replace("sha256:", "")]))
with open(sys.argv[1] + ".sizes", "w") as f:
    for a in r["assets"]:
        f.write(a["name"] + "\t" + str(a["size"]) + "\n")
PY
  mv "$WORK/release.json.sizes" "$WORK/sizes.tsv"
  # 兩個平台的安裝檔都要在（規則一）
  for need in "Windows-x64-Setup.exe" "Windows-x64-portable.zip" "macOS-AppleSilicon.pkg" "macOS-AppleSilicon.zip"; do
    grep -q -- "$need" "$WORK/assets.tsv" || { echo "Release 少了 *$need，不備份"; exit 1; }
  done

  echo "== 下載安裝檔並核對 SHA-256"
  while IFS=$'\t' read -r name url digest; do
    f="$STAGE/安裝檔/$name"
    if grep -qxF -- "$name" "$WORK/verified" 2>/dev/null; then
      continue
    fi
    if (( SECONDS - START > BUDGET )); then
      echo "還在下載（已完成 $(wc -l < "$WORK/verified" 2>/dev/null || echo 0) 個檔案），請再執行一次同樣的指令"
      exit 2
    fi
    # 用 -C - 接著上次沒下載完的部分；最多下載到時間預算用完
    left=$(( BUDGET - (SECONDS - START) + 20 ))
    curl -sSfL -C - --max-time "$left" -o "$f" "$url" || true
    got="$(sha256sum "$f" | cut -d' ' -f1)"
    if [ -n "$digest" ] && [ "$got" != "$digest" ]; then
      size=$(stat -c %s "$f" 2>/dev/null || echo 0)
      want=$(grep -F "$name" "$WORK/sizes.tsv" | cut -f2)
      if [ -n "$want" ] && [ "$size" -lt "$want" ]; then
        echo "還在下載 $name（$((size / 1048576))／$((want / 1048576)) MB），請再執行一次同樣的指令"
        exit 2
      fi
      rm -f "$f"
      echo "SHA-256 不符：$name（已刪掉，請再執行一次）"; exit 1
    fi
    echo "$name" >> "$WORK/verified"
    echo "  $name OK"
  done < "$WORK/assets.tsv"

  echo "== 原始碼（全部分支、完整歷史）"
  rm -rf "$WORK/mirror.git"
  git clone -q --mirror "https://github.com/${REPO}.git" "$WORK/mirror.git"
  git -C "$WORK/mirror.git" bundle create "$STAGE/原始碼/meikou-live-studio.bundle" --all 2>/dev/null
  git -C "$WORK/mirror.git" bundle verify "$STAGE/原始碼/meikou-live-studio.bundle" >/dev/null 2>&1
  COMMIT="$(git -C "$WORK/mirror.git" rev-parse "${TAG}^{commit}")"
  git -C "$WORK/mirror.git" archive --format=zip --prefix="meikou-live-studio-${VERSION}/" \
    -o "$STAGE/原始碼/meikou-live-studio-${VERSION}-source.zip" "$COMMIT"
  OBS_SHA="$(git -C "$WORK/mirror.git" ls-tree "$COMMIT" obs-studio | awk '{print $3}')"
  OBS_VER="$(git -C "$WORK/mirror.git" show "$COMMIT:obs-version.txt" 2>/dev/null | head -1 || true)"
  BRANCHES="$(git -C "$WORK/mirror.git" for-each-ref --format='%(refname:short)' refs/heads | tr '\n' ' ')"

  for f in "${EXTRA[@]}"; do
    [ -f "$f" ] && cp "$f" "$STAGE/"
  done

  cat > "$STAGE/還原說明.txt" <<EOF
Meikou Live Studio 全系統備份 ${VERSION}

還原原始碼（含全部分支與歷史）：
  git clone 原始碼/meikou-live-studio.bundle meikou-live-studio
  cd meikou-live-studio
  git remote set-url origin https://github.com/${REPO}.git
  git submodule update --init --recursive   （OBS 核心 ${OBS_VER}，commit ${OBS_SHA}，從 OBS 官方取得）

安裝：
  Windows：安裝檔/MeikouLiveStudio-${VERSION}-Windows-x64-Setup.exe
  macOS：  安裝檔/MeikouLiveStudio-${VERSION}-macOS-AppleSilicon.pkg

檔案完整性：MANIFEST.txt 列出每個檔案的 SHA-256。
EOF
  {
    echo "版本: ${VERSION}"
    echo "建立: $(date '+%Y-%m-%d %H:%M %Z')"
    echo "Release: https://github.com/${REPO}/releases/tag/${TAG}"
    echo "commit: ${COMMIT}"
    echo "OBS 子模組: ${OBS_VER} ${OBS_SHA}"
    echo "分支: ${BRANCHES}"
    echo
    echo "SHA-256:"
    (cd "$STAGE" && find . -type f ! -name MANIFEST.txt ! -name '.*' -print0 | sort -z | xargs -0 sha256sum)
  } > "$STAGE/MANIFEST.txt"
  rm -rf "$WORK"
  touch "$STAGE/.ready"
  echo "== 暫存區準備好了：$STAGE"
fi

# ---------------------------------------------------------------- 2. 複製到備份資料夾（慢，可以分幾次）
if [ ! -d "$DEST" ]; then
  mkdir -p "$PART"
  touch "$STAGE/.copied"
  while IFS= read -r -d '' rel; do
    rel="${rel#./}"
    if grep -qxF -- "$rel" "$STAGE/.copied"; then
      continue
    fi
    if (( SECONDS - START > BUDGET )); then
      echo "還沒複製完（已完成 $(wc -l < "$STAGE/.copied") 個檔案），請再執行一次同樣的指令"
      exit 2
    fi
    mkdir -p "$PART/$(dirname "$rel")"
    # 直接覆寫（使用者資料夾預設不能刪檔或改名蓋過既有檔案）；複製完核對 SHA-256 才算數
    cp "$STAGE/$rel" "$PART/$rel"
    a="$(sha256sum "$STAGE/$rel" | cut -d' ' -f1)"
    b="$(sha256sum "$PART/$rel" | cut -d' ' -f1)"
    if [ "$a" != "$b" ]; then
      echo "複製後 SHA-256 不符：$rel"; exit 1
    fi
    echo "$rel" >> "$STAGE/.copied"
    echo "  已複製：$rel"
  done < <(cd "$STAGE" && find . -type f ! -name '.*' -print0 | sort -z)
  mv "$PART" "$DEST"
  echo "== 完成：$DEST"
fi

# ---------------------------------------------------------------- 3. 只保留最新兩份
mapfile -t ALL < <(find "$ROOT" -mindepth 1 -maxdepth 1 -type d -name 'MeikouLiveStudio-備份-*' -printf '%T@\t%p\n' | sort -rn | cut -f2)
LEFT=()
for ((i = KEEP; i < ${#ALL[@]}; i++)); do
  if rm -rf "${ALL[$i]}" 2>/dev/null && [ ! -e "${ALL[$i]}" ]; then
    echo "  已刪除舊備份：$(basename "${ALL[$i]}")"
  else
    LEFT+=("${ALL[$i]}")
  fi
done
# 中斷留下的暫存資料夾也清掉
find "$ROOT" -mindepth 1 -maxdepth 1 -name '.MeikouLiveStudio-備份-*' ! -name ".${NAME}.partial" -exec rm -rf {} + 2>/dev/null || true
echo "目前的備份："
find "$ROOT" -mindepth 1 -maxdepth 1 -type d -name 'MeikouLiveStudio-備份-*' -printf '  %f\n' | sort
if [ ${#LEFT[@]} -gt 0 ]; then
  echo "NEED_DELETE_PERMISSION：下列舊備份要刪除，但沒有刪除權限："
  printf '  %s\n' "${LEFT[@]}"
  exit 3
fi
rm -rf "$STAGE" "$STAGE_BASE/$VERSION.name" "$STAGE_BASE/$VERSION.work"
exit 0
