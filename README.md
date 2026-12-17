<div align="center">

<br />

<img src="docs/assets/logo.png" width="88" height="88" alt="TailRemote" />

# TailRemote KDE

<sub>
<b><a href="#english">English</a></b> ·
<b><a href="#简体中文">简体中文</a></b>
</sub>

</div>

---

<a id="english"></a>

## English

### About This Fork

**TailRemote KDE** is an **unofficial, community-maintained fork** of [LewisOrton/tailremote](https://github.com/LewisOrton/tailremote) adding first-class **KDE Plasma 6 Wayland** support.

Upstream TailRemote's Linux host targets Hyprland / Omarchy (`wlroots` protocols) and does not work on KDE Plasma. I forked it so KDE Wayland users can enjoy the same ultra-low-latency, zero-client remote desktop experience over Tailscale & LAN (while keeping the original Hyprland/wlroots backend intact).

> For full feature details, WebRTC architecture, and performance benchmarks of TailRemote itself, please see the upstream repository: **[LewisOrton/tailremote](https://github.com/LewisOrton/tailremote)**.

### What's Added for KDE Plasma 6

> **Note:** KDE Plasma 6 **Wayland** sessions only (X11/Xorg is not supported).

- **XDG Portal + PipeWire DMA-BUF capture** — Zero-copy hardware encoding via VA-API (AMD / Intel) or NVENC (NVIDIA), with automatic SHM fallback and persistent `restore_token` (`~/.config/tailremote/portal.json`).
- **Two-tier input** — `/dev/uinput` priority (supports typing your password directly on the KDE lockscreen and virtual monitors), with automatic fallback to Portal `libei` / D-Bus input; mobile soft-keyboard text input works out of the box.
- **KDE desktop integration** — Native Plasma System Tray (`StatusNotifierItem` + context menu) and live `~/.config/kdeglobals` light/dark & accent theme sync for the Hub panel.
- **Multi-monitor & virtual displays** — `SelectSources(multiple=true)` display switching and Portal `VIRTUAL` virtual monitor creation/auto-cleanup.

### Installation

Download the package for your distro from **[Releases](https://github.com/LYB926/tailremote-kde/releases)**:

- **Arch / CachyOS / EndeavourOS / Manjaro (`x86_64`)**
  ```bash
  sudo pacman -U tailremote-kde-*.pkg.tar.zst
  ```
- **Ubuntu / Debian / Kubuntu / KDE Neon (`amd64` / `arm64`)**
  ```bash
  sudo apt install ./tailremote-kde_*.deb
  ```
- **Fedora KDE / Nobara / openSUSE (`x86_64` / `aarch64`)**
  ```bash
  sudo dnf install ./tailremote-kde-*.rpm
  ```
- **Universal Portable Tarball (`x86_64` / `aarch64`)**
  ```bash
  tar -xzf tailremote-kde-*-linux-*.tar.gz
  cd tailremote-kde-*-linux-*
  sudo ./install.sh
  ```

### First-Time Setup (KDE Plasma 6 Wayland)

Run these commands as your regular desktop user (without `sudo`):

```bash
# 1. Approve XDG RemoteDesktop/ScreenCast portal permission once (saves restore_token)
tailremote authorize

# 2. Enable and start the background host service
systemctl --user daemon-reload
systemctl --user enable --now tailremote-host.service
```

**Headless KDE** (alternative to the steps above, requires `busctl`): Before the first launch, run `tailremote authorize --headless` to grant persistent remote access. Ensure a Plasma Wayland session is running, then run `tailremote up --headless`.

Over SSH, check `WAYLAND_DISPLAY` and use the reported value instead of `wayland-1` in this example:

```bash
systemctl --user show-environment | grep '^WAYLAND_DISPLAY='
WAYLAND_DISPLAY=wayland-1 tailremote up --headless
```

**Optional (recommended for KDE lockscreen password unlock & virtual monitors via `/dev/uinput`):**

```bash
sudo install -Dm644 /usr/share/tailremote/99-tailremote-uinput.rules /etc/udev/rules.d/99-tailremote-uinput.rules
sudo udevadm control --reload-rules && sudo udevadm trigger /dev/uinput
sudo usermod -aG input "$USER"   # log out and back in for group change to take effect
```

### Tested Environment & Issues

So far, this fork has been tested on **Windows / Android browsers → CachyOS (KDE Plasma 6 Wayland, AMD GPU & Intel iGPU, including headless KDE)**. Other distributions (Ubuntu / Debian / Fedora), NVIDIA GPUs, and ARM64 builds are built in CI and lightly tested or untested — if you run into any bugs, please [open an issue](https://github.com/LYB926/tailremote-kde/issues) with logs or `tailremote status` output.

### Credits & License

- Upstream project: [LewisOrton/tailremote](https://github.com/LewisOrton/tailremote)
- KDE Wayland Portal / PipeWire / input design reference: [VallierDev/uu-remote-linux](https://github.com/VallierDev/uu-remote-linux)
- Licensed under **AGPL-3.0-only**, same as upstream.

---

<a id="简体中文"></a>

## 简体中文

### 项目简介

**TailRemote KDE** 是 [LewisOrton/tailremote](https://github.com/LewisOrton/tailremote) 的**非官方社区维护分支**，专门为 **KDE Plasma 6 Wayland** 提供原生支持。

由于上游 TailRemote 的 Linux 端仅面向 Hyprland / Omarchy（依赖 wlroots 私有协议）、无法在 KDE Plasma 下使用，因此我 fork 了一份并补齐了 KDE Wayland 后端（同时保留原有的 Hyprland/wlroots 后端）。

> 关于 TailRemote 本身的完整特性、WebRTC 架构与性能评测，请直接访问上游原项目：**[LewisOrton/tailremote](https://github.com/LewisOrton/tailremote)**。

### KDE Plasma 6 新增适配

> **说明：** 仅支持 KDE Plasma 6 **Wayland** 会话（不支持 X11/Xorg）。

- **XDG Portal + PipeWire DMA-BUF 零拷贝采集**：直接走 VA-API（AMD / Intel）或 NVENC（NVIDIA）硬件编码，不兼容时自动降级 SHM，支持持久化 `restore_token`（`~/.config/tailremote/portal.json`），首次授权后静默重连。
- **双层输入体系**：优先使用 `/dev/uinput`（支持 KDE 锁屏界面直接输密码解锁及虚拟屏操作），无权限时自动降级到 Portal `libei` / D-Bus 输入；手机端软键盘文本输入开箱即用。
- **KDE 桌面深度集成**：原生 Plasma 系统托盘（`StatusNotifierItem` + 右键菜单），以及 Hub 窗口实时跟随 `~/.config/kdeglobals` 亮暗主题与强调色切换。
- **多显示器与虚拟屏**：支持 `SelectSources(multiple=true)` 多屏切换，以及基于 Portal `VIRTUAL` 的虚拟扩展屏创建与断开自动回收。

### 安装方式

前往 **[Releases](https://github.com/LYB926/tailremote-kde/releases)** 下载对应发行版的安装包：

- **Arch / CachyOS / EndeavourOS / Manjaro（`x86_64`）**
  ```bash
  sudo pacman -U tailremote-kde-*.pkg.tar.zst
  ```
- **Ubuntu / Debian / Kubuntu / KDE Neon（`amd64` / `arm64`）**
  ```bash
  sudo apt install ./tailremote-kde_*.deb
  ```
- **Fedora KDE / Nobara / openSUSE（`x86_64` / `aarch64`）**
  ```bash
  sudo dnf install ./tailremote-kde-*.rpm
  ```
- **通用便携包（`x86_64` / `aarch64`）**
  ```bash
  tar -xzf tailremote-kde-*-linux-*.tar.gz
  cd tailremote-kde-*-linux-*
  sudo ./install.sh
  ```

### 首次配置（KDE Plasma 6 Wayland）

以普通桌面用户身份运行（**不要加 `sudo`**）：

```bash
# 1. 完成一次 XDG RemoteDesktop/ScreenCast 权限确认（勾选记住后自动持久化 token）
tailremote authorize

# 2. 启用并启动后台服务
systemctl --user daemon-reload
systemctl --user enable --now tailremote-host.service
```

**无头 KDE**（替代上述步骤，需 `busctl`）：首次启动需要执行 `tailremote authorize --headless` 授予持久远程访问权限。确保 Plasma Wayland 会话正在运行，然后执行 `tailremote up --headless`。

通过 SSH 启动时，先查询 `WAYLAND_DISPLAY`，再将示例中的 `wayland-1` 替换为实际值：

```bash
systemctl --user show-environment | grep '^WAYLAND_DISPLAY='
WAYLAND_DISPLAY=wayland-1 tailremote up --headless
```

**可选（推荐，开启 `/dev/uinput` 以支持锁屏直接输密码解锁与虚拟屏键鼠）：**

```bash
sudo install -Dm644 /usr/share/tailremote/99-tailremote-uinput.rules /etc/udev/rules.d/99-tailremote-uinput.rules
sudo udevadm control --reload-rules && sudo udevadm trigger /dev/uinput
sudo usermod -aG input "$USER"   # 重新登录后生效
```

### 已测环境与问题反馈

本项目目前已在 **Windows / Android 浏览器 → CachyOS（KDE Plasma 6 Wayland，AMD 核显及社区实测的 Intel 核显 / 无头 KDE）** 环境下验证通过。其他发行版（Ubuntu / Debian / Fedora）、NVIDIA 显卡以及 ARM64 包均由 GitHub Actions 自动构建、尚未逐一真机覆盖——如果遇到任何 Bug，欢迎直接提交 [Issue](https://github.com/LYB926/tailremote-kde/issues) 并附上日志或 `tailremote status` 输出。

### 致谢与许可

- 上游原项目：[LewisOrton/tailremote](https://github.com/LewisOrton/tailremote)
- 特别致谢 [VallierDev/uu-remote-linux](https://github.com/VallierDev/uu-remote-linux)，本项目参考了其 KDE Wayland（Portal / PipeWire / 输入）实现思路
- 沿用上游 **AGPL-3.0-only** 开源协议
