# Orion beta for Fedora 43, 44 and 45 (x86_64)

This beta uses Fedora's WebKitGTK and is intended for testing, not as a replacement for your daily browser.

## Install the RPM

Run `rpm -E '%{fedora}'` to check your Fedora version, then download the matching RPM and its `.sha256` file from the same prerelease:

| Fedora version | RPM filename ending |
| --- | --- |
| 43 | `.fc43.x86_64.rpm` |
| 44 | `.fc44.x86_64.rpm` |
| 45 | `.fc45.x86_64.rpm` |

Each RPM links to the system libraries for its Fedora release. In the download directory, run the following commands.

```sh
fedora=$(rpm -E '%{fedora}')
sha256sum -c ./orion-linux-*.fc"$fedora".x86_64.rpm.sha256 &&
sudo dnf install ./orion-linux-*.fc"$fedora".x86_64.rpm
oriongtk
```

DNF installs the runtime dependencies, including the GIO TLS backend for HTTPS. Orion is also available from the desktop app menu.

For extension API testing with an RPM install, close Orion and run `oriongtk --debug`. Choose **Install from Disk…** in the extensions menu and select a test package from `/usr/share/orion-linux/extensions/`.

## Fedora 43 tarball alternative

The tarball is only for Fedora 43. Update Fedora and install the runtime dependencies:

```sh
sudo dnf upgrade --refresh
sudo dnf install gtk4 libadwaita webkitgtk6.0 libsecret fontconfig pango \
  libsoup3 glib-networking gstreamer1-plugins-good gstreamer1-plugins-bad-free libpsl re2 glib2 openssl-libs libstdc++ bzip2-libs libwebp \
  'libcurl.so.4()(64bit)'
```

Download the tarball and its checksum from the same prerelease. From a desktop terminal, run:

```sh
sha256sum -c orion-fedora43-x86_64.tar.gz.sha256
tar -xzf orion-fedora43-x86_64.tar.gz
./orion-fedora43-x86_64/bin/oriongtk
```

Keep the extracted `bin` and `lib64` directories together. Run Orion as your normal desktop user so WebKit can use its sandbox.

For extension API testing, close Orion and launch it again with `./orion-fedora43-x86_64/bin/oriongtk --debug`. In the extensions menu, use **Install from Disk…** and select `extensions/orion-api-test.crx` (Chrome) or `extensions/orion-api-test.xpi` (Firefox) from the extracted directory.

## Open links and local pages

Pass one or more HTTP or HTTPS links, local paths, or `file://` URLs to Orion. For example, run `oriongtk 'https://example.org/' ./page.html`. With the tarball, use `./orion-fedora43-x86_64/bin/oriongtk` as the command. Use `--version` to check the Orion and WebKit versions.

With a native desktop installation, choose **Settings → General → Set Default** to open web links and HTML or XHTML files in Orion. You can also select **Orion Beta** in Fedora’s default apps settings. Use `xdg-settings get default-web-browser` to check for `com.kagi.Orion.native.desktop`.

On startup, Orion opens links in the default profile alongside any restored tabs. While Orion is running, **Settings → General → Open external links in** selects the last active profile or the default profile.
