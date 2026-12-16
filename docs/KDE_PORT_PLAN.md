# TailRemote KDE Plasma 6 Wayland Porting Plan

> Status: **Architecture Agreed (Q1–Q13 Settled)** · Prototype verification in progress  
> Target environment: KDE Plasma 6 Wayland (verified on CachyOS / Plasma 6.8.4 / KWin 6.8.4 / `xdg-desktop-portal-kde` 6.8.4 / AMD Phoenix1 VA-API)  
> License compatibility: Upstream `tailremote` is **AGPL-3.0**; reference implementation `VallierDev/uu-remote-linux` is **GPL-3.0** (compatible for combined AGPL-3.0 distribution with attribution for any adapted logic).

---

## 1. Settled Design Decisions (Q1–Q13)

| ID | Topic | Decision |
|---|---|---|
| **Q1** | Architecture & Upstream Sync | Keep Hyprland/wlroots backend intact. Introduce clean runtime-selected backend seams (`portal` vs `hyprland`, overrideable via env var) with minimal edits to upstream files. |
| **Q2** | Target Session Scope | First-class **KDE Plasma 6 Wayland** (covers both native Wayland and XWayland apps transparently; standard Portal path benefits other Wayland compositors). No Xorg/X11 session backend. |
| **Q3** | Reference Reuse (`ref/uu-remote-linux`) | Use `ref/uu-remote-linux` as a verified blueprint for KWin/Portal/PipeWire/EIS/uinput state machines and edge cases; cleanly port into TailRemote's native C11 callback/module style (no vendored black-box wrapper). |
| **Q4** | Lockscreen & Unattended | Support **locked KDE session streaming + direct password typing to unlock** (zero browser UI changes, leveraging KWin's live lockscreen PipeWire stream + `/dev/uinput`). Out of scope: pre-login SDDM greeter and custom web PAM auto-unlock dialogs. |
| **Q5** | Phasing | **Phase 1**: end-to-end daily-usable remote control on KDE. **Phase 2**: KDE ecosystem parity & polish. |
| **Q6** | D-Bus & Build Deps | Use lightweight pure-C **`libdbus-1`** (note: `ref/uu-remote-linux/c_engine/portal_engine.c` uses GLib `GDBus`; we translate the exact D-Bus call/signal flow to `libdbus-1` to avoid pulling GLib/GObject into TailRemote). CMake auto-detects `dbus-1` + `libpipewire-0.3` to enable Portal backend; `libei-1.0` optional. Pure Hyprland builds stay unaffected. |
| **Q7** | Portal Auth & Token Persistence | Persist rotating `restore_token` (`persist_mode = 2`) atomically (`0600`) in a separate `~/.config/tailremote/portal.json` (do **not** alter upstream `settings.json`). Default to lazy Portal session open on first viewer connect, plus a `tailremote authorize` CLI subcommand for local pre-authorization. |
| **Q8** | Packaging & systemd | Arch package name: `tailremote-kde` (`provides=('tailremote')`, `conflicts=('tailremote' 'tailremote-bin')`); keep binary name `tailremote`. Change systemd unit to `WantedBy=graphical-session.target` and declare a stable Portal `app_id` (via `org.freedesktop.host.portal.Registry` on `xdg-desktop-portal >= 1.19` and/or unit naming). |
| **Q9** | Input Strategy | **Two-tier input**: prefer `/dev/uinput` when readable/writable (solves normal desktop, KDE lockscreen typing, Phase 2 virtual outputs, and keyboard-layout independence), auto-fallback to Portal `libei` (`ConnectToEIS`) → Portal D-Bus `Notify*` for zero-config users without udev permissions. Ship optional udev rule + install notice, plus env override for debugging. |
| **Q10** | Multi-Monitor & Display Enumeration | Query display geometry via `kscreen-doctor -j` (falling back to Wayland `wl_output`). Phase 1 uses single-stream Portal capture (re-prompt on display switch if needed); evaluate `multiple: true` multi-stream switching in Phase 2. |
| **Q11** | Video Frames & Cursor | Negotiate PipeWire **DMA-BUF** first into existing VA-API/NVENC pipeline, leveraging existing automatic fallback (`tr_capture_disable_dmabuf`) to PipeWire **SHM**. Control cursor visibility via Portal ScreenCast `cursor_mode` (`embedded` vs `hidden`). |
| **Q12** | Phase 2 Exact Scope | Include: (1) Portal `VIRTUAL` virtual monitor, (2) `~/.config/kdeglobals` theme sync for Hub panel, (3) StatusNotifierItem (SNI) KDE tray icon. Gracefully degrade desktop drag-drop window probing (`tr_drop_target` / `tr_wayland_dnd`) to default download directory. Exclude: UU-style physical screen-off privacy mode / local input blocking. |
| **Q13** | Verification & Execution Cadence | Exclude `ref/` via `.git/info/exclude` → run throwaway DMA-BUF → VA-API prototype on live KDE 6.8.4 + AMD Phoenix1 → fold hardware verdict into plan → execute Phase 1 in small, testable commits. |

---

## 2. Architecture & Backend Seams

To minimize merge conflicts when tracking upstream `LewisOrton/tailremote`, keep existing public headers (`tr_capture.h`, `tr_input.h`) stable and introduce thin dispatch seams:

```
                 ┌───────────────────────────────────────────┐
                 │  Backend Detector (tr_desktop_backend.c)  │
                 │  TAILREMOTE_BACKEND=auto|portal|hyprland  │
                 │  Auto: Hyprland/wlr-screencopy → hyprland │
                 │        Portal ScreenCast avail → portal   │
                 └───────────────┬───────────────────────────┘
                                 │
       ┌─────────────────────────┼──────────────────────────┐
       ▼                         ▼                          ▼
  Capture & Displays        Input & Idle              DnD & Drop Target
  (tr_capture.h)            (tr_input.h)              (tr_wayland_dnd.h)
  ├── hyprland (existing)   ├── hyprland (existing)   ├── hyprland (existing)
  └── portal/kde (new)      ├── uinput (new, prio 1)  └── portal/kde: graceful
      ├── tr_portal_session └── portal eis/notify         fallback to default
      ├── tr_capture_portal     (new, prio 2)             download folder
      └── tr_displays_kde   + D-Bus ScreenSaver.Inhibit
```

### Key Architectural Detail: Shared Portal Session vs Separate Capture/Input Lifecycles
In TailRemote's existing host architecture:
- `host->input` is created once at `tailremote up` startup ([tr_host.c:414](../linux/src/host/tr_host.c#L414)).
- `session->cap` is created per viewer session when an offer is accepted ([tr_host_offer.c](../linux/src/host/tr_host_offer.c)).

Under XDG Portal, `RemoteDesktop` + `ScreenCast` share **one** D-Bus Portal session (`CreateSession` → `SelectDevices` → `SelectSources` → `Start` → `OpenPipeWireRemote` / `ConnectToEIS`). Therefore:
1. Introduce an internal shared coordinator `tr_portal_session.c` (refcounted singleton or host-scoped handle) that owns the D-Bus `org.freedesktop.portal.Desktop` session, `restore_token` rotation (`~/.config/tailremote/portal.json`), and `app_id` registration (`org.freedesktop.host.portal.Registry`).
2. When `/dev/uinput` is active (Tier 1), `tr_input_uinput.c` operates independently of the Portal session (and works during lockscreen + virtual outputs).
3. When falling back to Portal input (Tier 2: `libei` / `Notify*`), `tr_input_portal.c` attaches to the active `tr_portal_session` (which requests `RemoteDesktop.SelectDevices` alongside `ScreenCast.SelectSources`).

### Components Reused As-Is (Verify in Phase 1)
- **WebRTC / HTTP / Frontend / Tailscale / WoL**: `tailrtc/`, `web/`, `src/tailhttp/`, `src/tr_tailscale.c`, `src/wol/` — 100% platform-neutral.
- **Audio**: [tr_audio_pipewire.c](../linux/src/tr_audio_pipewire.c) — already native PipeWire.
- **Clipboard**: [tr_clipboard_wayland.c](../linux/src/tr_clipboard_wayland.c) — uses `wl-paste` / `wl-copy` (`ext-data-control-v1` / `zwlr-data-control-v1`, supported by KWin 6.8 + `wl-clipboard 2.3.0`).
- **Encoders**: [tr_encoder_vaapi.c](../linux/src/encoder/tr_encoder_vaapi.c) & [tr_encoder_nvenc.c](../linux/src/encoder/tr_encoder_nvenc.c) — reuse directly (subject to Phase 0 DMA-BUF prototype findings below).
- **Hub Panel**: `src/panel/` — already uses standard `xdg-shell` + `dlopen("libcairo.so.2")` and falls back to built-in "TailRemote Dark" when Omarchy is absent. Only guard the single `hyprctl` call in `tr_panel_actions.c` and fallback launcher in `tr_panel_peer_actions.c`.

---

## 3. Phase 0: DMA-BUF → VA-API Prototype Findings

**Question tested on live hardware:**  
> What `SPA_DATA_DmaBuf` layout (DRM format, DRM modifier, plane count, offset, stride) does KDE Plasma 6.8.4 KWin + PipeWire deliver on AMD Phoenix1 (RDNA 3), and can TailRemote's unmodified [tr_vaapi_upload.c](../linux/src/encoder/tr_vaapi_upload.c#L305-L320) (which assumes `num_planes = 1, offset[0] = 0`) import and H.264/HEVC-encode it zero-copy?

**Verdict: ✅ PASS — Unmodified `tr_encoder_vaapi.c` / `tr_vaapi_upload.c` encodes KWin 4K PipeWire DMA-BUF zero-copy at ~7.4–10 ms/frame (~3× faster than SHM).**

Measured on CachyOS / KDE Plasma 6.8.4 / KWin 6.8.4 / `Mesa Gallium 26.3.2` (`AMD Radeon 760M Graphics`, 4K display `3840×2160` at 140% fractional scaling, logical `2743×1543`):

| Test Mode | Negotiated Path | Frame Layout | Codec | Encoded | Avg `encode_ms` | Steady Min–Max |
|---|---|---|---|---|---|---|
| `1-linear-dmabuf-h264` | **DMA-BUF** (`mod=0x0`) | `BGRA(AR24)`, `3840×2160`, `n_datas=1`, `off=0`, `stride=15360`, `sync_timeline=0` | `vaapi_h264` | 10/10 (0 fail) | **11.28 ms** *(incl. 37.95 ms 1st-frame warmup)* | **7.43–7.49 ms** steady |
| `2-linear-dmabuf-hevc` | **DMA-BUF** (`mod=0x0`) | Same linear DMA-BUF | `vaapi_hevc` | 8/8 (0 fail) | **9.70 ms** | **7.44–15.38 ms** |
| `3-native-dmabuf-h264` | **DMA-BUF** (`mod=0x0`) | KWin selected `DRM_FORMAT_MOD_LINEAR` | `vaapi_h264` | 8/8 (0 fail) | **9.82 ms** | **8.01–15.57 ms** |
| `4-shm-fallback-h264` | **SHM** (`MemFd`) | `BGRA(AR24)`, `3840×2160`, `stride=15360` | `vaapi_h264` | 10/10 (0 fail) | **29.51 ms** | **23.40–41.49 ms** |

**Concrete engineering takeaways folded into Phase 1:**
1. **`libdbus-1` Portal flow verified**: `CreateSession` → `SelectSources(types=MONITOR, cursor_mode=EMBEDDED, persist_mode=2)` → `Start` → `OpenPipeWireRemote` worked cleanly on `xdg-desktop-portal-kde 6.8.4` and returned `node_id`, logical `size`, `position`, and a non-empty `restore_token`.
2. **No VA-API upload changes needed for AMD Phoenix1**: Advertising `SPA_FORMAT_VIDEO_modifier = DRM_FORMAT_MOD_LINEAR (0)` (mandatory) followed by a modifier-less SHM fallback pod yields single-plane `offset=0` linear DMA-BUF (`BGRA / AR24`), directly compatible with unmodified `tr_vaapi_upload.c` for both H.264 and HEVC.
3. **Buffer ID safety for `dmabuf_cache_acquire`**: Assign a monotonic `uint64_t` buffer ID in PipeWire's `add_buffer` callback (stored in `pw_buffer->user_data`), rather than casting raw pointer addresses, so buffer reallocation after format renegotiation can never alias a stale cached `VASurfaceID`.
4. **Fractional scaling confirmed (`3840×2160` pixels vs `2743×1543` logical)**: Input coordinate mapping must strictly use logical geometry (`kscreen-doctor -j` / Portal stream `size` & `position`), never raw PipeWire pixel dimensions.
5. **Runtime DMA-BUF guardrails**: Keep `tr_capture_disable_dmabuf()` SHM fallback wired for non-linear/multi-plane/crop/sync-timeline buffers on other GPUs or compositors.

---

## 4. Phase 1: Core KDE Wayland Remote Control (Small Incremental Commits)

1. **Commit 1 — Build system & backend detector**
   - Update [linux/CMakeLists.txt](../linux/CMakeLists.txt): `pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)`, `pkg_check_modules(LIBEI QUIET IMPORTED_TARGET libei-1.0)`, define `TAILREMOTE_HAS_PORTAL=1` (when `DBUS_FOUND AND PIPEWIRE_FOUND`) and `TAILREMOTE_HAS_LIBEI=1`.
   - Add `linux/src/tr_desktop_backend.{h,c}`: runtime compositor/protocol probe + `TAILREMOTE_BACKEND=auto|portal|hyprland` override + unit test `test_desktop_backend`.

2. **Commit 2 — KDE display enumeration & geometry (`kscreen-doctor -j` + `wl_output` fallback)**
   - Add `linux/src/capture/tr_displays_kde.c` implementing `tr_capture_list_displays()` via `kscreen-doctor -j` (parsing logical `(x, y)`, physical/logical size, scale, refresh rate, primary flag, enabled state) with `wl_output` fallback.
   - Dispatch in `tr_capture_displays.c` based on active backend; add unit test `test_displays_kde` with captured `kscreen-doctor -j` JSON fixtures.

3. **Commit 3 — Portal D-Bus coordinator & `portal.json` token store**
   - Add `linux/src/portal/tr_portal_store.{h,c}`: atomic `0600` read/write for `~/.config/tailremote/portal.json` (storing `restore_token`, `app_id`, optional geometry). Add CTest `test_portal_store`.
   - Add `linux/src/portal/tr_portal_session.{h,c}` using `libdbus-1`:
     - Register `app_id` (`org.tailremote.Host` or configured ID) via `org.freedesktop.host.portal.Registry.Register` before first portal call;
     - Full `RemoteDesktop` + `ScreenCast` sequence (`CreateSession` → `SelectDevices` with `persist_mode=2` & `restore_token` → `SelectSources` with `cursor_mode` → `Start` → rotate/save `restore_token` → `OpenPipeWireRemote`);
     - Handle `Session.Closed` signal, bounded consent wait, clean cancellation/teardown.

4. **Commit 4 — PipeWire video capture backend (`tr_capture_portal.c`)**
   - Implement `tr_capture_ops` dispatch in `linux/src/capture/` so Hyprland (`tr_capture_wayland.c`) and Portal (`tr_capture_portal.c`) share `tr_capture.h`.
   - Connect `pw_stream` via `pw_context_connect_fd()` + `node_id`; negotiate DMA-BUF / SHM per Phase 0 prototype findings; invoke `tr_frame_cb` on incoming frames (respecting target FPS pacing & settle frames); support `tr_capture_disable_dmabuf()` runtime downgrade and `tr_capture_set_show_cursor()`.
   - Apply any minimal `tr_vaapi_upload.c` multi-plane/offset/modifier fix revealed by Phase 0.

5. **Commit 5 — Shared evdev keymap + `/dev/uinput` input backend + D-Bus idle inhibit**
   - Extract `tr_dom_code_to_evdev()` from `tr_input_keyboard.c` into shared helper `tr_input_evdev.{h,c}` (reusing existing `test_input_keymap`).
   - Add `linux/src/tr_input_uinput.c`: virtual keyboard + absolute/relative pointer + wheel via `/dev/uinput`, mapping normalized `(norm_x, norm_y)` into target monitor's bounding box across multi-monitor `kscreen-doctor` layout; clean release-all on disconnect.
   - Add `org.freedesktop.ScreenSaver.Inhibit` D-Bus idle inhibit for KDE background `tailremote up` sessions alongside existing `systemd-inhibit`.

6. **Commit 6 — Portal `libei` / `Notify*` fallback input backend**
   - Add `linux/src/tr_input_portal.c`: when `/dev/uinput` is inaccessible (or `TAILREMOTE_INPUT=portal`), attach to `tr_portal_session`, attempt `RemoteDesktop.ConnectToEIS` (`libei`), and fall back to `NotifyPointerMotionAbsolute` / `NotifyPointerButton` / `NotifyPointerAxis` / `NotifyKeyboardKeycode`.
   - Wire two-tier selection in `tr_input_dispatch.c` (`TAILREMOTE_INPUT=auto|uinput|eis|portal|wayland`).

7. **Commit 7 — CLI (`authorize`, `status`), DnD graceful degradation, Hub panel guards & packaging**
   - Add `tailremote authorize` subcommand in `main.c` to run local one-time Portal consent and persist `restore_token` to `portal.json`; update `tailremote status` to report active backend, Portal token status, uinput/EIS readiness, and KDE displays.
   - Guard Hyprland-only calls in `tr_drop_target_hypr.c`, `tr_wayland_dnd.c`, `tr_panel_actions.c`, and `tr_panel_peer_actions.c` so KDE falls back cleanly to default Downloads transfer and `xdg-open`.
   - Update `linux/packaging/tailremote-host.service` (`WantedBy=graphical-session.target`), `linux/packaging/arch/PKGBUILD` (package name `tailremote-kde`, `provides`/`conflicts`, optional udev rule `99-tailremote-uinput.rules` & `.install` guidance).

8. **Phase 1 Acceptance Verification (Live CachyOS KDE 6.8.4)**
   - Run full CTest suite (`ctest --output-on-failure`).
   - Run `tailremote authorize`, verify `~/.config/tailremote/portal.json` saved (`0600`).
   - Run `tailremote up --allow-local` (and over Tailscale), connect from browser:
     - Verify H.264 / HEVC hardware encoding (VA-API DMA-BUF or SHM) & smooth FPS;
     - Verify mouse move/click/wheel + keyboard typing across native Wayland & XWayland apps;
     - Verify PipeWire audio & `wl-copy`/`wl-paste` clipboard sync;
     - Verify file upload lands in default directory without crashing DnD;
     - Verify reconnect without re-prompting (token rotation);
     - Verify KDE lockscreen (`Super+L`) streams live and accepts password typing via `uinput` to unlock;
     - Verify `tailremote panel` opens cleanly under KWin.

---

## 5. Phase 2: KDE Ecosystem Parity & Polish (Implemented — Ready for Live Verification)

1. **Portal `VIRTUAL` Virtual Monitor (`tr_capture_ensure_headless` / `tr_capture_remove_headless`)** — Done
   - Added `virtualRestoreToken` slot in `portal.json` (`tr_portal_store.{h,c}`), `tr_portal_virtual_ensure` / `tr_portal_virtual_remove` / `tr_portal_virtual_acquire` in `tr_portal_session.{h,c}` (ScreenCast `source_types = 4` + best-effort `kscreen-doctor` mode/scale), and wired `tr_capture_displays.c` + `tr_capture_portal.c` (`OpenPipeWireRemote` reuse without closing the virtual output on viewer disconnect).
2. **KDE Color Scheme Sync (`kdeglobals`)** — Done
   - Added `tr_kde_theme.{h,c}` + `test_kde_theme.c` parsing `~/.config/kdeglobals` (`[Colors:Window]`, `[Colors:View]`, `[Colors:Selection]`, `[General] AccentColor`/`ColorScheme`, `[KDE] LookAndFeelPackage`) with `inotify` live reload in `tr_panel_wayland.c` and fallback in `tr_panel_runtime.c` (preserving `linux/kde` platform tag).
3. **KDE System Tray (StatusNotifierItem)** — Done
   - Added pure-C `libdbus-1` SNI + `com.canonical.dbusmenu` module (`tr_tray_sni.{h,c}`) wired into `main.c` (`cmd_up`) with embedded 22×22 icon (emerald dot when viewers are connected), left-click Hub launcher, middle-click URL copy, right-click menu (Open Hub / Copy Share URL / Re-authorize Portal / Quit), and `StatusNotifierWatcher` auto-reregister (`TAILREMOTE_NO_TRAY=1` opt-out).
4. **Multi-Monitor Portal Enhancement (`SelectSources` `multiple: true`)** — Done
   - Parsed all `streams: a(ua{sv})` entries in `tr_portal_session.c`, added geometric stream-to-display matcher `tr_portal_streams.{h,c}` + `test_portal_streams.c`, enabled `multiple=true` when >1 display is active (or `TAILREMOTE_PORTAL_MULTIPLE=1`), and allowed concurrent viewers to share an already-open multi-stream session via `OpenPipeWireRemote`.
