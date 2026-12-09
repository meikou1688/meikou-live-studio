# Code signing policy（程式碼簽章政策）

Free code signing provided by [SignPath.io](https://about.signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

Meikou Live Studio 的 Windows 版正在申請 SignPath Foundation 的開源專案免費程式碼簽章。核准後，Windows 的正式版安裝檔與主程式會由 SignPath Foundation 的憑證簽章，發行者顯示為「SignPath Foundation」。

## What is signed（簽章範圍）

Only binaries built by this project from this repository are signed:

- `MeikouLiveStudio-<version>-Windows-x64-Setup.exe` (installer, NSIS)
- `bin/64bit/meikou-live-studio.exe` (main program)

All of them are built from the source code in this repository by GitHub Actions ([`.github/workflows/build.yml`](.github/workflows/build.yml)) on GitHub-hosted runners. Nothing is built or signed on a personal computer. A release is only published after the Windows and macOS builds both pass the automated self-test (see [CLAUDE.md](CLAUDE.md), rules 1–3).

Third-party components that are included unchanged or built from their upstream source (OBS Studio / libobs, Qt, FFmpeg, x264 and others listed in the [README](README.md#授權)) are not signed with this certificate.

macOS packages are not part of this program (Apple requires its own Developer ID).

## Team roles（團隊角色）

| Role | Members |
| --- | --- |
| Committers and reviewers | [meikou1688](https://github.com/meikou1688) |
| Approvers | [meikou1688](https://github.com/meikou1688) |

- Only the project owner can push to this repository. Contributions from anyone else come in as pull requests and are reviewed by the owner before merging.
- Some changes are prepared with an AI coding assistant (Claude by Anthropic) and committed from the owner's account; they go through the same automated build and self-test.
- Every signing request is approved manually by an approver in SignPath.
- Multi-factor authentication is required for GitHub and SignPath accounts of all team members.

## Privacy（隱私）

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

Details, including every network connection the program can make and how to turn each one off: [PRIVACY.md](PRIVACY.md).

## Reporting a problem

If you think a signed binary of this project is malicious or was not built from this repository, please open an issue at <https://github.com/meikou1688/meikou-live-studio/issues> or contact SignPath Foundation: <https://signpath.org/>.
