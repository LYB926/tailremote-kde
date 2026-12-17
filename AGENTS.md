# TailRemote KDE — Agent Guide

Unofficial community fork of `LewisOrton/tailremote` adding first-class **KDE Plasma 6 Wayland** support while preserving the upstream Hyprland/wlroots backend.

## Scope & Upstream Discipline

- Target **KDE Plasma 6 Wayland** (Wayland + XWayland clients) and keep **Hyprland/wlroots** working via runtime dispatch (`TAILREMOTE_BACKEND=auto|portal|hyprland`, `TAILREMOTE_INPUT=auto|uinput|eis|portal|wayland`). X11/Xorg sessions, pre-login SDDM greeter, and physical screen-off/privacy modes are out of scope.
- Keep diffs to upstream files minimal and confined to thin runtime seams so syncing with `LewisOrton/tailremote` stays low-conflict; place KDE-specific logic in dedicated `*_kde.*`, `portal/*`, `tr_capture_portal.*`, `tr_input_uinput.*`, `tr_tray_sni.*`, and `tr_kde_theme.*` modules.
- Write Linux host code in pure C11 (`-Wall -Wextra -Werror`) using `libdbus-1`, `libpipewire-0.3`, and optional `libei-1.0` (keep zero GLib/Qt/C++ dependencies). All code stays under **AGPL-3.0-only**; never copy GPL-only source verbatim.

## Build & Verification Gate

Before declaring C/CMake changes complete, pass a **Release** build (`-DNDEBUG`, `-Os`, `-flto=auto`, `-Wall -Wextra -Werror`) and the full CTest suite:

```bash
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build linux/build --parallel
ctest --test-dir linux/build --output-on-failure
```

- Write C unit test assertions with a `CHECK(cond)` macro (matching `linux/tests/test_proc.c`), since Release `-DNDEBUG` strips `<assert.h>` `assert()` and triggers `-Werror=unused-variable`.
- Keep unit tests for pure logic (`tr_desktop_backend`, `tr_displays_kde`, `tr_portal_store`, `tr_portal_streams`, `tr_kde_theme`) decoupled from D-Bus and PipeWire so they run headless in CI.
- For web UI changes, also run `python3 scripts/minify-web.py --check` and `node --test tests/*.test.mjs`.

## Architectural Invariants & KDE Gotchas

### Portal & Storage
- Persist Portal state (`appId`, `restoreToken`, `virtualRestoreToken`, `geometry`) atomically (`0600`) in `~/.config/tailremote/portal.json`; leave upstream `settings.json` schema unchanged.
- Default `app_id` is `"tailremote"` (matching `tailremote.desktop`). Preserve the sibling token (`restoreToken` vs `virtualRestoreToken`) whenever saving or clearing either slot, and invalidate both when `app_id` changes.
- Keep Portal `VIRTUAL` (`source_types=4`) sessions owned by `tr_portal_virtual_*` until `tr_capture_remove_headless()` runs; attach viewers via fresh `ScreenCast.OpenPipeWireRemote` FDs so disconnect/reconnect does not tear down the virtual output.

### Display Geometry & Multi-Monitor
- `kscreen-doctor -j` top-level `output.size` is already post-rotation (unlike `modes[].size`); use `output.size` directly without swapping width/height for 90°/270° rotations.
- KScreen `pos` can be negative relative to primary, while `xdg-desktop-portal-kde` shifts stream positions to a non-negative `(0, 0)` bounding-box origin; stream matching in `tr_portal_streams.c` must accept both origins with fractional-scaling rounding tolerance.

### Capture, VA-API & WebRTC
- `tr_encoder_vaapi` imports single-plane linear (`modifier=0`, offset `0`) DMA-BUF only; preserve the guardrail in `tr_capture_portal.c` that renegotiates to SHM on non-linear, multi-plane, cropped, or `SPA_META_SyncTimeline` frames.
- On WebRTC PLI/keyframe requests (`on_rtc_request_keyframe`), call `tr_capture_request_settle()` so static KDE desktops immediately re-emit the held PipeWire buffer.
- When `allow_local_offer` is enabled, include `127.0.0.1` in ICE host candidates for local loopback testing.

### Input, Panel & Tray
- Keep `/dev/uinput` as a process-wide refcounted singleton (`tr_input_uinput.c`) so `host->input` and per-session `s->input` share one virtual device pair; `/dev/uinput` is primary because KWin ignores Portal/EIS input on lockscreen and virtual outputs.
- Keep `{"type":"text"}` mobile soft-keyboard routing in `tr_host_media.c` + `tr_input_evdev.c` (ASCII typed via physical keycodes for lockscreen compatibility; non-ASCII pasted via clipboard + `Ctrl+V`).
- Keep `tr_omarchy_read_theme()` returning `detected=false` on KDE so `detect_platform_tag()` reports `linux/kde`; call `tr_kde_theme_read()` only as fallback in the Hub panel (`tr_panel_wayland.c`, `tr_panel_runtime.c`).
- Opening `tailremote panel` auto-starts `tailremote-host.service` (fallback `tailremote up`) when the host is stopped (`TAILREMOTE_PANEL_NO_AUTOSTART=1` disables for tests); `tr_panel_render.c` displays `Stopped` whenever `!host_running`.

## Packaging & Release CI

- Default Linux CMake builds link system OpenSSL; cross-distro `.deb`, `.rpm`, and portable `.tar.gz` builds (`x86_64` & `aarch64`) build minimal static Mbed TLS 3.6.x via `./tailrtc/scripts/build_mbedtls_min.sh` (`-DCMAKE_INSTALL_LIBDIR=lib` required for Fedora `lib64/`) and configure with `-DTAILRTC_CRYPTO_BACKEND=mbedtls` so binaries carry zero `libssl.so.3` / `libssl.so.4` dependency.
- Keep `linux/build/` (`.gitignore`) and any local reference clones (`ref/` in `.git/info/exclude`) out of version control.

## Context Pointers

- **Architecture decisions, seam map, and Phase 0–2 history** (read before redesigning capture, input, portal lifecycle, or adding a new phase): [`docs/KDE_PORT_PLAN.md`](docs/KDE_PORT_PLAN.md)
- **Distro packaging and release pipelines** (read when changing install files, dependencies, `.deb`/`.rpm`/Arch packaging, or CI triggers): [`linux/packaging/arch/PKGBUILD`](linux/packaging/arch/PKGBUILD), [`linux/packaging/package-linux.sh`](linux/packaging/package-linux.sh), [`linux/packaging/tailremote-kde.spec`](linux/packaging/tailremote-kde.spec), [`.github/workflows/release-kde.yml`](.github/workflows/release-kde.yml), [`.github/workflows/ci-checks.yml`](.github/workflows/ci-checks.yml)
