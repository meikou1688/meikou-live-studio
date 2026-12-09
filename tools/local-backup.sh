#!/usr/bin/env bash
# Meikou Live Studio 全系統本機備份（CLAUDE.md 規則五）
#
# 每次功能更新正式發布後執行一次，在使用者電腦的備份資料夾建立一份完整備份，只保留最新兩份。
# 內容：
#   原始碼/   全部分支與完整歷史（git bundle，可直接 git clone）＋ 這一版的原始碼 zip
#   安裝檔/   這一版 Release 的全部檔案（Windows Setup.exe、免安裝 zip、macOS .pkg、macOS zip、兩份巡檢報告），逐一核對 SHA-256
#   MANIFEST.txt  版本、commit、OBS 子模組版本、每個檔案的 SHA-256
#   還原說明.txt
#
# 用法：tools/local-backup.sh <版本，例如 2.0.0-m2.86> <備份資料夾>
# 在 Claude 的裝置連線（device_bash）裡執行時，備份資料夾是 $HOME/mnt/文件/Meikou Live Studio 備份。
set -euo pipefail

REPO="meikou1688/meikou-live-studio"
VERSION="${1:?需要版本，例如 2.0.0-m2.86}"
ROOT="${2:?需要備份資料夾}"
KEEP=2
TAG="v${VERSION}"
STAMP="$(date +%Y%m%d)"
NAME="MeikouLiveStudio-備份-${VERSION}-${STAMP}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$ROOT"
DEST="$ROOT/$NAME"
PART="$ROOT/.${NAME}.partial"
rm -rf "$PART" 2>/dev/null || true
mkdir -p "$PART/原始碼" "$PART/安裝檔"

echo "== 讀取 Release ${TAG}"
curl -sSfL "https://api.github.com/repos/${REPO}/releases/tags/${TAG}" -o "$WORK/release.json"
python3 - "$WORK/release.json" > "$WORK/assets.tsv" <<'PY'
import json, sys
r = json.load(open(sys.argv[1], encoding="utf-8"))
if r.get("draft"):
    sys.exit("這個 Release 還是草稿")
for a in r["assets"]:
    print("\t".join([a["name"], a["browser_download_url"], (a.get("digest") or "").replace("sha256:", "")]))
PY
COMMIT_TAG="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["target_commitish"])' "$WORK/release.json")"

# 兩個平台的安裝檔都要在（規則一）
for need in "Windows-x64-Setup.exe" "Windows-x64-portable.zip" "macOS-AppleSilicon.pkg" "macOS-AppleSilicon.zip"; do
  grep -q -- "$need" "$WORK/assets.tsv" || { echo "Release 少了 *$need，不備份"; exit 1; }
done

echo "== 下載安裝檔並核對 SHA-256"
while IFS=$'\t' read -r name url digest; do
  curl -sSfL -o "$PART/安裝檔/$name" "$url"
  got="$(sha256sum "$PART/安裝檔/$name" | cut -d' ' -f1)"
  if [ -n "$digest" ] && [ "$got" != "$digest" ]; then
    echo "SHA-256 不符：$name"; exit 1
  fi
  echo "  $name OK"
done < "$WORK/assets.tsv"

echo "== 原始碼（全部分支、完整歷史）"
git clone -q --mirror "https://github.com/${REPO}.git" "$WORK/mirror.git"
git -C "$WORK/mirror.git" bundle create "$PART/原始碼/meikou-live-studio.bundle" --all 2>/dev/null
git -C "$WORK/mirror.git" bundle verify "$PART/原始碼/meikou-live-studio.bundle" >/dev/null
COMMIT="$(git -C "$WORK/mirror.git" rev-parse "${TAG}^{commit}" 2>/dev/null || git -C "$WORK/mirror.git" rev-parse "$COMMIT_TAG")"
git -C "$WORK/mirror.git" archive --format=zip --prefix="meikou-live-studio-${VERSION}/" -o "$PART/原始碼/meikou-live-studio-${VERSION}-source.zip" "$COMMIT"
OBS_SHA="$(git -C "$WORK/mirror.git" ls-tree "$COMMIT" obs-studio | awk '{print $3}')"
OBS_VER="$(git -C "$WORK/mirror.git" show "$COMMIT:obs-version.txt" 2>/dev/null | head -1 || true)"

cat > "$PART/還原說明.txt" <<EOF
Meikou Live Studio 全系統備份 ${VERSION}（${STAMP}）

還原原始碼（含全部分支與歷史）：
  git clone 原始碼/meikou-live-studio.bundle meikou-live-studio
  cd meikou-live-studio
  git remote set-url origin https://github.com/${REPO}.git
  git submodule update --init --recursive   （OBS 核心 ${OBS_VER} 從官方取得，commit ${OBS_SHA}）

安裝：
  Windows：安裝檔/MeikouLiveStudio-${VERSION}-Windows-x64-Setup.exe
  macOS：  安裝檔/MeikouLiveStudio-${VERSION}-macOS-AppleSilicon.pkg

檔案完整性：MANIFEST.txt 列出每個檔案的 SHA-256。
EOF

{
  echo "版本: ${VERSION}"
  echo "日期: $(date '+%Y-%m-%d %H:%M %Z')"
  echo "Release: https://github.com/${REPO}/releases/tag/${TAG}"
  echo "commit: ${COMMIT}"
  echo "OBS 子模組: ${OBS_VER} ${OBS_SHA}"
  echo "分支: $(git -C "$WORK/mirror.git" for-each-ref --format='%(refname:short)' refs/heads | tr '\n' ' ')"
  echo
  echo "SHA-256:"
  (cd "$PART" && find . -type f ! -name MANIFEST.txt -print0 | sort -z | xargs -0 sha256sum)
} > "$PART/MANIFEST.txt"

# 同一版重做時取代舊的那份
if [ -e "$DEST" ]; then
  mv "$DEST" "$ROOT/.${NAME}.old.$$"
fi
mv "$PART" "$DEST"
rm -rf "$ROOT/.${NAME}.old.$$" 2>/dev/null || true
echo "== 完成：$DEST"

echo "== 只保留最新 ${KEEP} 份"
mapfile -t ALL < <(find "$ROOT" -mindepth 1 -maxdepth 1 -type d -name 'MeikouLiveStudio-備份-*' -printf '%T@\t%p\n' | sort -rn | cut -f2)
LEFT=()
for ((i = KEEP; i < ${#ALL[@]}; i++)); do
  if rm -rf "${ALL[$i]}" 2>/dev/null && [ ! -e "${ALL[$i]}" ]; then
    echo "  已刪除舊備份：$(basename "${ALL[$i]}")"
  else
    LEFT+=("${ALL[$i]}")
  fi
done
if [ ${#LEFT[@]} -gt 0 ]; then
  echo "NEED_DELETE_PERMISSION：下列舊備份要刪除，但沒有刪除權限："
  printf '  %s\n' "${LEFT[@]}"
  exit 3
fi
ls -1 "$ROOT" | grep 'MeikouLiveStudio-備份-' || true
