#!/bin/sh
set -eu
mkdir -p /export/bin /export/lib /export/deps
for app do
    cp "$(command -v "$app")" "/export/bin/$app"
    ldd "/export/bin/$app" >/tmp/dependencies
    awk '{for (i=1; i<=NF; i++) if ($i ~ /^\//) print $i}' /tmp/dependencies | sort -u >/tmp/paths
    while read -r lib; do
        cp -L "$lib" /export/lib/
        basename "$lib"
    done </tmp/paths >"/export/deps/$app"
done
cd /export
sha256sum bin/* lib/* deps/* >SHA256SUMS
