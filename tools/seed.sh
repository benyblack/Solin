#!/bin/sh
set -eu
disk=$1
files=/usr/share/solin
disktool mkdir "$disk" /bin
if [ "${2:-fresh}" != existing-program-disk ]; then
    disktool seed "$disk" /hello "$files/hello.elf"
fi
for name in cat ls spin ed cc ccvm; do
    disktool seed "$disk" "/bin/$name" "$files/$name.elf"
done
disktool source "$disk" /cc.c "$files/cc.c"
