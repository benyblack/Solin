#!/bin/sh
# Update the staged image. The caller publishes it only after this succeeds.
set -eu
disk=$1
public_key=$2
umask 077
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Accept exactly one plain public key, then validate its decoded structure.
if ! LC_ALL=C awk '
    NR != 1 || $1 !~ /^(ssh-ed25519|ssh-rsa|ecdsa-sha2-nistp(256|384|521))$/ ||
        $2 !~ /^[A-Za-z0-9+\/]+={0,2}$/ { exit 1 }
    { print $1, $2 }
    END { if (NR != 1) exit 1 }
' "$public_key" > "$work/key.pub" || ! ssh-keygen -l -f "$work/key.pub" >/dev/null 2>&1; then
    echo 'Supply one OpenSSH Ed25519, RSA, or ECDSA public key.' >&2
    exit 1
fi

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
awk -F: 'BEGIN { OFS = FS }
    $1 == "root" {
        if (root++ || NF != 7 || $3 != "0" || $4 != "0") exit 1
        $6 = "/root"
        $7 = "/bin/dash"
    }
    { print }
    END { if (!root) print "root:!:0:0:root:/root:/bin/dash" }
' "$work/passwd.old" > "$work/passwd"
write_config passwd

read_config group
awk -F: '
    $1 == "root" { if (root++ || NF != 4 || $3 != "0") exit 1 }
    { print }
    END { if (!root) print "root:x:0:" }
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
disktool install-file "$disk" /etc/services/sshd /dev/null
