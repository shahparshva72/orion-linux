# Orion beta for Fedora 43 (x86_64)

This beta uses Fedora's WebKitGTK and is intended for testing, not as a replacement for your daily browser.

Update Fedora and install the runtime dependencies:

```sh
sudo dnf upgrade --refresh
sudo dnf install gtk4 libadwaita webkitgtk6.0 libsecret fontconfig pango \
  libsoup3 libpsl re2 glib2 openssl-libs libstdc++ bzip2-libs libwebp \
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
