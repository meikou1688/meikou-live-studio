#!/usr/bin/env bash
# 試用一個上游更新（OBS 核心、NDI SDK、GitHub Actions 版本……）並決定能不能發布。
#
# 用法：tools/try-upstream.sh <分支> <標題> <說明>
#   呼叫前，更新內容已經 commit 並推到 <分支>。
#
# 流程（規則見 CLAUDE.md「規則四」）：
#   1. 開合併請求（倉庫不允許 Actions 開合併請求時，改用直接合併）
#   2. 在 Windows 與 macOS 編譯，跑完整自動巡檢（這一步只編譯，不發布）
#   3. 兩個平台都通過 → 自動合併到 main，啟動正式發布（發布前還會再檢查一次兩版是否齊全）
#      沒通過 → 開問題單「需要修正：…」，不發布；分支保留，給修正用
set -euo pipefail

BRANCH="$1"
TITLE="$2"
BODY="$3"
: "${GH_REPO:?}"

pr=""
if url=$(gh pr create --base main --head "$BRANCH" --title "$TITLE" --body "$BODY" 2>&1); then
	pr="$url"
	echo "合併請求：$pr" | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
else
	echo "無法開合併請求（改用直接合併）：$url"
fi

gh workflow run build.yml --ref "$BRANCH"
run=""
for _ in $(seq 1 30); do
	sleep 10
	run=$(gh run list --workflow build.yml --branch "$BRANCH" --event workflow_dispatch --limit 1 \
		--json databaseId --jq '.[0].databaseId')
	[ -n "$run" ] && break
done
if [ -z "$run" ]; then
	gh issue create --title "需要修正：$TITLE" --body "找不到 $BRANCH 的編譯紀錄，請手動檢查。"
	exit 0
fi
runurl="https://github.com/$GH_REPO/actions/runs/$run"
echo "編譯與巡檢：$runurl" | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
gh run watch "$run" --interval 60 >/dev/null || true
gate=$(gh run view "$run" --json jobs --jq '.jobs[] | select(.name == "Self-test gate") | .conclusion')
echo "巡檢結果：$gate" | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"

if [ "$gate" != success ]; then
	msg="$TITLE：Windows 或 macOS 的編譯或自動巡檢沒有通過，所以暫不發布。
依規則（CLAUDE.md 規則四），要盡快在分支 \`$BRANCH\` 上修正，Windows 與 macOS 兩版一起修。兩邊都通過才會發布。
- 編譯與巡檢紀錄：$runurl
- 變更內容：https://github.com/$GH_REPO/compare/main...$BRANCH"
	[ -n "$pr" ] && gh pr comment "$pr" --body "$msg"
	gh issue create --title "需要修正：$TITLE" --body "$msg"
	exit 0
fi

if [ -n "$pr" ]; then
	gh pr merge "$pr" --squash --delete-branch
else
	git fetch -q origin main "$BRANCH"
	git checkout -q -B main origin/main
	git merge -q --no-edit "origin/$BRANCH"
	git push -q origin main
	git push -q origin --delete "$BRANCH" || true
fi
# 用 GitHub 內建權杖推上 main 不會自動觸發編譯，所以手動啟動正式發布
gh workflow run build.yml --ref main
echo "$TITLE：兩個平台都通過，已合併，正在發布新版。" | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
