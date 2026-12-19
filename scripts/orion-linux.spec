%global debug_package %{nil}

Name:           orion-linux
Version:        %{orion_version}
Release:        %{orion_release}%{?dist}
Summary:        Orion Beta web browser for Fedora
License:        Apache-2.0 AND BSD-3-Clause AND MPL-2.0
URL:            https://github.com/shahparshva72/orion-linux
Source0:        orion-fedora%{fedora}-x86_64.tar.gz
ExclusiveArch:  x86_64
BuildRequires:  desktop-file-utils
# GIO loads its TLS backend at runtime. On Fedora 43 this is a weak dependency of libsoup.
Requires:       glib-networking%{?_isa}
# WebKitGTK only recommends these. Without them, video and audio elements hang.
Requires:       gstreamer1-plugins-good%{?_isa}
# Opus and AAC parsers for Media Source Extensions, which streaming sites use.
Requires:       gstreamer1-plugins-bad-free%{?_isa}
# H.264 and AAC, from fedora-cisco-openh264 and ffmpeg-free.
Recommends:     gstreamer1-plugin-openh264%{?_isa}
Recommends:     gstreamer1-plugin-libav%{?_isa}

%description
Orion Linux uses Fedora's WebKitGTK and includes Chrome and Firefox
WebExtension test packages.

%prep
%setup -q -n orion-fedora%{fedora}-x86_64

%install
install -d "%{buildroot}%{_libdir}/orion-linux" "%{buildroot}%{_bindir}"
cp -a bin lib64 "%{buildroot}%{_libdir}/orion-linux/"
printf '#!/bin/sh\nexec "%s/orion-linux/bin/oriongtk" "$@"\n' '%{_libdir}' \
    > "%{buildroot}%{_bindir}/oriongtk"
chmod 755 "%{buildroot}%{_bindir}/oriongtk"

install -d "%{buildroot}%{_datadir}/orion-linux/extensions"
install -m 644 extensions/* "%{buildroot}%{_datadir}/orion-linux/extensions/"
install -Dm644 "%{_sourcedir}/com.kagi.Orion.native.desktop" \
    "%{buildroot}%{_datadir}/applications/com.kagi.Orion.native.desktop"
for size in 16 32 64 128 256; do
    install -Dm644 "%{_sourcedir}/app_icon_${size}.png" \
        "%{buildroot}%{_datadir}/icons/hicolor/${size}x${size}/apps/com.kagi.Orion.native.png"
done

%check
desktop-file-validate "%{buildroot}%{_datadir}/applications/com.kagi.Orion.native.desktop"

%files
%license LICENSE NOTICE
%doc README.md
%{_bindir}/oriongtk
%{_libdir}/orion-linux/
%{_datadir}/orion-linux/
%{_datadir}/applications/com.kagi.Orion.native.desktop
%{_datadir}/icons/hicolor/*/apps/com.kagi.Orion.native.png
