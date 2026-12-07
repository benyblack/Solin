#!/bin/sh
set -eu
files=$(mktemp -d)
trap 'rm -rf "$files"' EXIT
# Only mount the algorithm and public blob. Reject private keys and malformed input
# before Docker sees a file, and omit comments that may identify the host.
copy_public_key() {
    if ! awk 'NF { if (++n != 1 || $1 !~ /^(ssh-ed25519|ssh-rsa|ecdsa-sha2-nistp(256|384|521))$/ || NF < 2) exit 1; print $1, $2 }
              END { if (n != 1) exit 1 }' "$1" > "$2" ||
       ! ssh-keygen -lf "$2" >/dev/null; then
        echo "Supply one OpenSSH Ed25519, RSA or ECDSA public key in $1." >&2
        exit 1
    fi
}
copy_public_key "$SSH_PUBLIC_KEY" "$files/public"
set --
if [ -n "${DEV_SSH_PUBLIC_KEY:-}" ]; then
    copy_public_key "$DEV_SSH_PUBLIC_KEY" "$files/dev"
    set -- --mount "type=bind,source=$files/dev,target=/input/dev_key,readonly"
fi
docker build --platform linux/arm64 --target ssh-apps -f tools/linux-apps.Dockerfile \
    --output "type=local,dest=$files/assets" tools
docker run --rm --platform linux/arm64 --network none -v "$SOLIN_VOLUME:/data" \
    --mount "type=bind,source=$files/assets,target=/linux-ssh-apps,readonly" \
    --mount "type=bind,source=$files/public,target=/input/authorized_key,readonly" \
    "$@" "${SOLIN_TEST_IMAGE:-solin-vm}" install-dropbear
