#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

encode() {
    printf '%s' "$1" | od -An -v -tx1 | tr -d ' \n' | tr '0123456789abcdef' 'abcdefghijklmnop'
}

number='(0|[1-9][0-9]*)'
identifier='[A-Za-z0-9-]+'
tag=${1-}
pattern="^v($number\.$number\.$number)-(beta[A-Za-z0-9-]*(\.$identifier)*)(\+($identifier(\.$identifier)*))?$"
if [[ ! "$tag" =~ $pattern ]]; then
    printf 'Invalid RPM beta tag: %s\n' "$tag" >&2
    exit 1
fi
version=${BASH_REMATCH[1]}
prerelease=${BASH_REMATCH[5]}
metadata=${BASH_REMATCH[8]}

if [[ "$prerelease" == beta || "$prerelease" =~ ^beta\.$number$ ]]; then
    release=0.1.$prerelease
else
    release=0.1.beta.p$(encode "$prerelease")
fi
if [[ -n "$metadata" ]]; then
    release+=.m$(encode "$metadata")
fi

checksum_name="orion-linux-$version-$release.fc45.x86_64.rpm.sha256"
if (( ${#checksum_name} > 255 )); then
    printf 'RPM beta tag produces a filename longer than 255 bytes: %s\n' "$tag" >&2
    exit 1
fi

printf 'version=%s\nrelease=%s\n' "$version" "$release"
