#!/usr/bin/env bash
set -euo pipefail

parser="$(dirname -- "${BASH_SOURCE[0]}")/fedora-beta-version.sh"
test "$(bash "$parser" v0.4.3-beta.3)" = $'version=0.4.3\nrelease=0.1.beta.3'

declare -A versions=()
for tag in v0.4.3-beta.3 v0.4.3-beta.3+build.1 v0.4.3-beta.3+build.01 \
           v0.4.3-beta.3-build.1 v0.4.3-beta.3.build.1 v0.4.3-beta.03; do
    version=$(bash "$parser" "$tag")
    [[ "$version" =~ ^version=0\.4\.3$'\n'release=[A-Za-z0-9.]+$ ]]
    [[ ! -v 'versions[$version]' ]]
    versions[$version]=1
done

printf -v long_metadata '%0110d' 0
for tag in v0.4-beta.3 v0.04.3-beta.3 v0.4.3-beta. v0.4.3-beta.3+ v0.4.3-beta.3+build..1 \
           "v0.4.3-beta.3+$long_metadata"; do
    if bash "$parser" "$tag" 2>/dev/null; then
        printf 'Unexpectedly accepted tag: %s\n' "$tag" >&2
        exit 1
    fi
done

printf 'Fedora beta RPM version tests passed\n'
