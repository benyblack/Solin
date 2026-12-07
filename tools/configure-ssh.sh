#!/bin/sh
# Update the staged image. The caller publishes it only after this succeeds.
set -eu
disk=$1
public_key=$2
umask 077
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Accept exactly one plain public key, then validate its decoded structure.
validate_key() {
    if ! LC_ALL=C awk '
        NR != 1 || $1 !~ /^(ssh-ed25519|ssh-rsa|ecdsa-sha2-nistp(256|384|521))$/ ||
            $2 !~ /^[A-Za-z0-9+\/]+={0,2}$/ { exit 1 }
        { print $1, $2 }
        END { if (NR != 1) exit 1 }
    ' "$1" > "$2" || ! ssh-keygen -l -f "$2" >/dev/null 2>&1; then
        echo 'Supply one OpenSSH Ed25519, RSA, or ECDSA public key.' >&2
        exit 1
    fi
}
validate_key "$public_key" "$work/key.pub"

read_config() {
    if disktool extract "$disk" "/etc/$1" > "$work/$1.old"; then
        return 0
    else
        [ "$?" = 3 ]
    fi
}
write_config() {
    if ! cmp -s "$work/$1.old" "$work/$1"; then
        disktool install-file "$disk" "/etc/$1" "$work/$1"
    fi
}

for path in /etc/dropbear /etc/services /root /root/.ssh; do
    disktool mkdir "$disk" "$path"
done

# Keep existing accounts and password data. Use the installed POSIX shell and
# dedicated authorization path for the Solin root account.
read_config passwd
dev=0
if [ -f /input/dev_key ]; then
    validate_key /input/dev_key "$work/dev.pub"
    if cmp -s "$work/key.pub" "$work/dev.pub"; then
        echo "Root and dev require distinct keys." >&2
        exit 1
    fi
    dev=1
elif disktool extract "$disk" /etc/dropbear/dev-enabled > "$work/enrolled-dev.pub"; then
    # Compare against the offline enrollment record, owned by root.
    if cmp -s "$work/key.pub" "$work/enrolled-dev.pub"; then
        echo "Root and dev require distinct keys." >&2
        exit 1
    fi
else
    [ "$?" = 3 ] || exit 1
fi
awk -F: -v enroll="$dev" 'BEGIN { OFS = FS }
    $1 == "root" {
        if (root++ || NF != 7 || $3 != "0" || $4 != "0") exit 1
        $6 = "/root"
        $7 = "/bin/dash"
    }
    enroll && $1 == "dev" {
        if (dev++ || NF != 7 || $3 != "1000" || $4 != "1000" || $6 != "/home/dev" || $7 != "/bin/dash") exit 1
    }
    enroll && $1 != "dev" && ($3 == 1000 || $4 == 1000) { exit 1 }
    { print }
    END {
        if (!root) print "root:!:0:0:root:/root:/bin/dash"
        if (enroll && !dev) print "dev:!:1000:1000:Solin developer:/home/dev:/bin/dash"
    }
' "$work/passwd.old" > "$work/passwd"
write_config passwd

read_config group
awk -F: -v enroll="$dev" '
    $1 == "root" { if (root++ || NF != 4 || $3 != "0") exit 1 }
    enroll && $1 == "dev" {
        if (dev++ || NF != 4 || $3 != "1000" || $4 != "root") exit 1
    }
    enroll && $1 != "dev" && ($3 == 1000 || ("," $4 ",") ~ /,dev,/) { exit 1 }
    { print }
    END {
        if (!root) print "root:x:0:"
        if (enroll && !dev) print "dev:x:1000:root"
    }
' "$work/group.old" > "$work/group"
write_config group

read_config shells
awk '
    { print }
    $1 == "/bin/dash" { dash = 1 }
    END { if (!dash) print "/bin/dash" }
' "$work/shells.old" > "$work/shells"
write_config shells

disktool install-file "$disk" /root/.ssh/authorized_keys "$work/key.pub"
disktool set-permissions "$disk" /root 0:0:700
disktool set-permissions "$disk" /root/.ssh 0:0:700
disktool set-permissions "$disk" /root/.ssh/authorized_keys 0:0:600
disktool set-permissions "$disk" /etc/dropbear 0:0:700
if [ "$dev" = 1 ]; then
    disktool mkdir "$disk" /home
    [ "$(disktool stat "$disk" /home)" = "dir 0:0:755" ] || {
        echo "/home must be root-owned with mode 755." >&2; exit 1;
    }
    if existing=$(disktool stat "$disk" /home/dev); then
        if ! grep -q '^dev:' "$work/passwd.old" || [ "${existing%:*}" != "dir 1000:1000" ]; then
            echo "An existing entry occupies the new account home." >&2; exit 1
        fi
    else
        [ "$?" = 3 ] || exit 1
        disktool mkdir "$disk" /home/dev
    fi
    disktool set-permissions "$disk" /home/dev 1000:1000:700
    disktool mkdir "$disk" /home/dev/.ssh
    disktool set-permissions "$disk" /home/dev/.ssh 1000:1000:700
    authorized=/home/dev/.ssh/authorized_keys
    if existing=$(disktool stat "$disk" "$authorized"); then
        [ "${existing%% *}" = file ] || { echo "Invalid dev authorized_keys." >&2; exit 1; }
    else
        [ "$?" = 3 ] || exit 1
    fi
    disktool install-file "$disk" "$authorized" "$work/dev.pub"
    disktool set-permissions "$disk" "$authorized" 1000:1000:600
    disktool install-file "$disk" /etc/dropbear/dev-enabled "$work/dev.pub"
fi
disktool install-file "$disk" /etc/services/sshd /dev/null
