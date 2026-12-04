#!/bin/sh
set -eu
sh /usr/local/bin/export-linux-apps nginx curl git busybox dash sqlite3 python3
cd /export
# Keep each application's additional files separate so it can be installed alone.
mkdir -p extras/git/usr/libexec/git-core extras/git/usr/share/git-core \
         extras/python3/usr/lib/python3.12/lib-dynload extras/python3/usr/bin
mkdir -p extras/nginx/etc extras/curl/etc/ssl/certs extras/git/etc/ssl/certs
for app in curl git; do
    cp -L /etc/ssl/certs/ca-certificates.crt "extras/$app/etc/ssl/certs/"
    cp -L /etc/ssl/cert.pem "extras/$app/etc/ssl/cert.pem"
done
awk -F: '$1 == "root" || $1 == "nginx"' /etc/passwd >extras/nginx/etc/passwd
awk -F: '$1 == "root" || $1 == "nginx"' /etc/group >extras/nginx/etc/group
cp -R /usr/share/git-core/templates extras/git/usr/share/git-core/
cp -L /usr/libexec/git-core/git-remote-https extras/git/usr/libexec/git-core/
cp -L /usr/bin/python3 extras/python3/usr/bin/
# CPython probes this loose landmark while computing sys.prefix.
cp /usr/lib/python3.12/os.py extras/python3/usr/lib/python3.12/
python3 /tmp/stdlib-archive.py extras/python3/usr/lib/python312.zip
for module in _sqlite3 _datetime _json _struct zlib math; do
    cp /usr/lib/python3.12/lib-dynload/"$module".*.so extras/python3/usr/lib/python3.12/lib-dynload/
done
for app in git python3; do
    find extras/"$app" -type f \( -name '*.so' -o -name git-remote-https \) > /tmp/extra-elfs
    while read -r elf; do
        # Extension modules resolve Python symbols against the running interpreter.
        if [ "$app" = python3 ]; then
            LD_PRELOAD=/usr/lib/libpython3.12.so.1.0 ldd "$elf" >/tmp/ldd-output
        else
            ldd "$elf" >/tmp/ldd-output
        fi
        awk '{for (i=1; i<=NF; i++) if ($i ~ /^\//) print $i}' /tmp/ldd-output |
        while read -r lib; do
            cp -L "$lib" lib/
            basename "$lib" >>"deps/$app"
        done
    done </tmp/extra-elfs
    sort -u -o "deps/$app" "deps/$app"
done
find bin lib deps extras -type f | sort | xargs sha256sum >SHA256SUMS
apk info -v | grep -E '^(nginx|python3|curl|git|sqlite|dash|busybox)-[0-9]' >VERSIONS
