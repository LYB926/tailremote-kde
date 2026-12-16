Name:           tailremote-kde
Version:        %{?_tr_version}%{!?_tr_version:2.0.0}
Release:        %{?_tr_release}%{!?_tr_release:1}
Summary:        Pure-C11 remote desktop host for KDE Plasma 6 Wayland & Hyprland
License:        AGPL-3.0-only
URL:            https://github.com/LYB926/tailremote-kde

Provides:       tailremote = %{version}-%{release}
Conflicts:      tailremote

Requires:       wl-clipboard
Requires:       curl
Recommends:     xdg-desktop-portal-kde
Recommends:     kscreen
Recommends:     libnotify

%global debug_package %{nil}

%description
Pure-C11 hardware-accelerated WebRTC remote desktop host over Tailscale with
first-class KDE Plasma 6 Wayland support (XDG ScreenCast/RemoteDesktop Portal,
PipeWire DMA-BUF, uinput/libei input, Plasma StatusNotifierItem tray,
kdeglobals theme sync, and virtual displays) plus Hyprland/wlroots support.

%global _tr_userunitdir %{?_userunitdir}%{!?_userunitdir:/usr/lib/systemd/user}

%install
rm -rf %{buildroot}
install -Dm755 "%{_tr_binary}" "%{buildroot}%{_bindir}/tailremote"
strip --strip-all -R .comment -R .note.gnu.gold-version -R .note.ABI-tag \
    "%{buildroot}%{_bindir}/tailremote" || true
install -Dm644 "%{_tr_src}/linux/packaging/tailremote-host.service" \
    "%{buildroot}%{_tr_userunitdir}/tailremote-host.service"
install -Dm755 "%{_tr_src}/linux/packaging/waybar-tailremote.sh" \
    "%{buildroot}%{_datadir}/tailremote/waybar-tailremote.sh"
install -Dm644 "%{_tr_src}/linux/packaging/99-tailremote-uinput.rules" \
    "%{buildroot}%{_datadir}/tailremote/99-tailremote-uinput.rules"
install -Dm644 "%{_tr_src}/linux/packaging/tailremote.desktop" \
    "%{buildroot}%{_datadir}/applications/tailremote.desktop"
install -dm755 "%{buildroot}%{_datadir}/tailremote/web"
cp -a "%{_tr_src}/web/." "%{buildroot}%{_datadir}/tailremote/web/"
python3 "%{_tr_src}/scripts/minify-web.py" "%{buildroot}%{_datadir}/tailremote/web"
install -dm755 "%{buildroot}%{_datadir}/icons/hicolor/scalable/apps"
ln -sf /usr/share/tailremote/web/icon.svg \
    "%{buildroot}%{_datadir}/icons/hicolor/scalable/apps/tailremote.svg"
install -dm755 "%{buildroot}%{_datadir}/icons/hicolor/180x180/apps"
ln -sf /usr/share/tailremote/web/icon-180.png \
    "%{buildroot}%{_datadir}/icons/hicolor/180x180/apps/tailremote.png"
if [ -f "%{_tr_src}/LICENSE" ]; then
    install -Dm644 "%{_tr_src}/LICENSE" "%{buildroot}%{_licensedir}/%{name}/LICENSE"
fi

%post
cat <<'EOF'

==> TailRemote KDE installed.
==> Run as your desktop user (without sudo):
      tailremote authorize
      systemctl --user daemon-reload
      systemctl --user enable --now tailremote-host.service
==> Optional (for KDE lockscreen unlock & virtual displays via /dev/uinput):
      sudo install -Dm644 /usr/share/tailremote/99-tailremote-uinput.rules /etc/udev/rules.d/99-tailremote-uinput.rules
      sudo udevadm control --reload-rules && sudo udevadm trigger /dev/uinput
      sudo usermod -aG input "$USER"   # then re-login

EOF

%files
%{_bindir}/tailremote
%{_tr_userunitdir}/tailremote-host.service
%{_datadir}/tailremote/
%{_datadir}/applications/tailremote.desktop
%{_datadir}/icons/hicolor/scalable/apps/tailremote.svg
%{_datadir}/icons/hicolor/180x180/apps/tailremote.png
%license %{_licensedir}/%{name}/LICENSE
