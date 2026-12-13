#!/usr/bin/env bash
set -euo pipefail

tag=$1
if [[ ! "$tag" =~ ^v([0-9]+\.[0-9]+\.[0-9]+)-(beta[[:alnum:].]*)$ ]]; then
    echo "Invalid RPM beta tag: $tag" >&2
    exit 1
fi
version=${BASH_REMATCH[1]}
release=0.1.${BASH_REMATCH[2]}

fedora=$(rpm --eval '%{fedora}')
build="build/fedora${fedora}-beta"
prefix="install/fedora${fedora}-beta"
name="orion-fedora${fedora}-x86_64"
stage="$build/package/$name"
topdir="$PWD/$build/rpmbuild"

mkdir -p "$stage"/{bin,lib64,extensions} "$topdir/SOURCES" dist
install -m 755 "$prefix/bin/oriongtk" "$stage/bin/"
cp -a "$prefix"/lib64/liborion_*.so* "$stage/lib64/"
install -m 644 "$build"/orion-api-test.{crx,xpi} "$stage/extensions/"
cp LICENSE NOTICE "$stage/"
cp docs/fedora-beta.md "$stage/README.md"

ldd "$PWD/$stage/bin/oriongtk" > "$build/package-linkage.txt"
if grep -q 'not found' "$build/package-linkage.txt"; then
    cat "$build/package-linkage.txt" >&2
    exit 1
fi
grep -F "liborion_core.so => $PWD/$stage/" "$build/package-linkage.txt"
grep -F 'libwebkitgtk-6.0.so' "$build/package-linkage.txt"

tar -czf "$topdir/SOURCES/$name.tar.gz" -C "$build/package" "$name"
cp cmake/app_icon_*.png "$topdir/SOURCES/"
sed -e 's/${APPLICATION_SUMMARY}/Orion Web Browser by Kagi/g' \
    -e 's/${APPLICATION_COMMAND}/oriongtk/g' \
    -e 's/${APPLICATION_ID}/com.kagi.Orion.native/g' \
    -e 's/${APPLICATION_NAME}/Orion Beta/g' \
    cmake/app.desktop.in > "$topdir/SOURCES/com.kagi.Orion.native.desktop"
rpmbuild -bb --define "_topdir $topdir" --define "orion_version $version" \
    --define "orion_release $release" scripts/orion-linux.spec
rpm="orion-linux-$version-$release.fc$fedora.x86_64.rpm"
cp "$topdir/RPMS/x86_64/$rpm" dist/
(cd dist && sha256sum "$rpm" > "$rpm.sha256")

if [[ "$fedora" == 43 ]]; then
    cp "$topdir/SOURCES/$name.tar.gz" dist/
    (cd dist && sha256sum "$name.tar.gz" > "$name.tar.gz.sha256")
fi
