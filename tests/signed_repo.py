"""Verify Ed25519 independently and exercise signed repository updates over two Solin guests."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

from milestones import background, edit
from pkg_repo import INDEX_HEADER, REPO_URL, build_program, publish_package
from tcp import configure, pair, wait_text


SIGNED_HEADER = "SOLIN-PKG-SIGNED 1\n"
CACHE = "/etc/pkg.signed-index"
SOURCES = Path(__file__).resolve().parents[1] / "user"
OPENSSL = os.environ.get("OPENSSL", "openssl")

# RFC 8032, section 7.1, TEST 1 through TEST 3.
VECTORS = (
    ("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
     "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"),
    ("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
     "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"),
    ("fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
     "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
     "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"),
)


def check_rfc_vectors(directory):
    def c_bytes(data):
        return ", ".join(map(str, data))

    vectors = []
    for key, message, signature in VECTORS:
        fields = ", ".join("{" + c_bytes(bytes.fromhex(value) or b"\x00") + "}"
                           for value in (key, message, signature))
        vectors.append("    {" + fields + f", {len(message) // 2}" + "},")
    source = directory / "vectors.c"
    source.write_text('''#include "pkg-ed25519.h"
#include <assert.h>
static const struct vector {
    unsigned char key[32], message[2], signature[64];
    unsigned long size;
} vectors[] = {
''' + "\n".join(vectors) + '''
};

int main(void)
{
    unsigned char workspace[66] = {0};
    for (unsigned i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        const struct vector *v = &vectors[i];
        memcpy(workspace + 64, v->message, v->size);
        assert(pkg_ed25519_key_valid(v->key));
        assert(pkg_ed25519_verify(v->key, v->signature, workspace, v->size));
        workspace[64] ^= 1;
        assert(!pkg_ed25519_verify(v->key, v->signature, workspace, v->size ? v->size : 1));
        workspace[64] ^= 1;

        unsigned char signature[64];
        memcpy(signature, v->signature, sizeof(signature));
        unsigned carry = 0;
        for (unsigned j = 0; j < 32; ++j) {
            carry += signature[32 + j] + ed25519_order[j];
            signature[32 + j] = carry & 255;
            carry >>= 8;
        }
        assert(!pkg_ed25519_verify(v->key, signature, workspace, v->size));
        memset(signature, 0, sizeof(signature));
        signature[0] = 1;
        unsigned char bad_key[32] = {1};
        assert(!pkg_ed25519_key_valid(bad_key));
        assert(!pkg_ed25519_verify(bad_key, signature, workspace, v->size));
        memset(bad_key, 0xff, sizeof(bad_key));
        bad_key[0] = 0xee;
        bad_key[31] = 0x7f;  /* y = p + 1, a noncanonical encoding of the identity. */
        assert(!pkg_ed25519_key_valid(bad_key));
        memset(bad_key, 0, sizeof(bad_key));  /* A point of order four. */
        assert(!pkg_ed25519_key_valid(bad_key));
    }
    return 0;
}
''')
    binary = directory / "vectors"
    subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic",
                    "-fsanitize=undefined", "-fno-sanitize-recover=all", "-I", str(SOURCES), str(source),
                    "-o", str(binary)], check=True)
    subprocess.run([binary], check=True)
    print("Ed25519 passed three RFC 8032 vectors and rejected modified messages, S+L and bad public keys.",
          flush=True)


def new_publisher(key):
    subprocess.run([OPENSSL, "genpkey", "-algorithm", "ED25519", "-out", key], check=True)
    encoded = subprocess.check_output([OPENSSL, "pkey", "-in", key, "-pubout", "-outform", "DER"])
    # RFC 8410 SubjectPublicKeyInfo for an Ed25519 public key.
    prefix = bytes.fromhex("302a300506032b6570032100")
    assert encoded.startswith(prefix) and len(encoded) == len(prefix) + 32, encoded.hex()
    return encoded[len(prefix):].hex()


def signed_index(key, generation, rows):
    prefix = f"{SIGNED_HEADER}{generation}\n"
    body = INDEX_HEADER + "".join(rows)
    message = key.with_suffix(".message")
    message.write_bytes((prefix + body).encode())
    signature = subprocess.check_output([OPENSSL, "pkeyutl", "-sign", "-inkey", key, "-rawin", "-in", message])
    assert len(signature) == 64
    return prefix + signature.hex() + "\n" + body


def publish(guest, index):
    edit(guest, "/site/index-next", index)
    assert guest("mv /site/index-next /site/index") == ""


def check_atomic_rename(guest):
    edit(guest, "/compare.c", '''#include <api.h>
int main(void) {
    if (file_write("/previous", "old-one", 7, 0) != 7) return 1;
    if (file_write("/replacement", "new", 3, 0) != 3) return 2;
    if (file_rename_if("/replacement", "/previous", 0, 0) != SOLIN_FILE_CHANGED) return 3;
    if (file_rename_if("/replacement", "/previous", "old", 3) != SOLIN_FILE_CHANGED) return 4;
    if (file_rename_if("/replacement", "/previous", "old-two", 7) != SOLIN_FILE_CHANGED) return 5;
    if (file_rename_if("/replacement", "/previous", "old-one", 7) != 0) return 6;
    print("exact compare and rename passed\\n");
    return 0;
}
''')
    assert guest("cc --user /compare.c -o /compare") == ""
    assert guest("/compare") == "exact compare and rename passed\n"
    assert guest("rm /previous") == ""


def check_repository(client, server, directory):
    key, wrong_key = directory / "publisher.pem", directory / "wrong.pem"
    public = new_publisher(key)
    wrong_public = new_publisher(wrong_key)
    assert client("cc --user /user/pkg.c -o /native-pkg", timeout=60) == ""
    assert client("mv /native-pkg /bin/pkg") == ""
    check_atomic_rename(client)
    assert "Run pkg trust" in client("pkg update")
    index_url = REPO_URL + "/index"
    assert "Invalid Ed25519 publisher key" in client(f"pkg trust {index_url} {'01' + '00' * 31}")
    assert "Trusted Ed25519 publisher" in client(f"pkg trust {index_url} {public}")
    assert "already configured" in client(f"pkg trust {index_url} {wrong_public}")
    assert "Run pkg update" in client("pkg install greet")

    assert server("mkdir /site") == ""
    build_program(server, "greet signed 1.0")
    first_row = publish_package(server, "greet", "1.0")
    first = signed_index(key, 1, [first_row])
    publish(server, first)
    web_server = background(server, "httpd 8077 /site > /signed-http.log")
    wait_text(lambda: server("cat /signed-http.log"), "HTTP server ready.")
    assert "Accepted signed repository generation 1." in client("pkg update")
    assert "Installed greet 1.0." in client("pkg install greet")
    assert client("greet") == "greet signed 1.0\n"

    assert server("rm /greet.c") == ""
    build_program(server, "greet signed 2.0")
    second_row = publish_package(server, "greet", "2.0")
    second = signed_index(key, 2, [second_row])
    publish(server, second)
    assert "Accepted signed repository generation 2." in client("pkg update")
    assert "already current" in client("pkg update")
    assert "Installed greet 2.0." in client("pkg install greet")
    assert client("greet") == "greet signed 2.0\n"
    accepted_digest = hashlib.sha256(second.encode()).hexdigest() + "\n"
    assert client("pkg digest " + CACHE) == accepted_digest

    assert "Solin | ARM64" in client("reboot", timeout=60)
    configure(client, server)
    assert client("pkg digest " + CACHE) == accepted_digest
    assert client("greet") == "greet signed 2.0\n"
    for name, envelope, expected in (
        ("stale", first, "Stale signed repository generation"),
        ("same generation conflict", signed_index(key, 2, [first_row]), "Conflicting index"),
        ("tampered body", second.replace(second_row, first_row), "signature verification failed"),
        ("tampered generation", second.replace("\n2\n", "\n9\n", 1), "signature verification failed"),
        ("wrong publisher", signed_index(wrong_key, 3, [first_row]), "signature verification failed"),
        ("signed malformed index", signed_index(key, 3, ["invalid entry\n"]), "Invalid repository index entry"),
    ):
        publish(server, envelope)
        report = client("pkg update")
        assert expected in report, (name, report)
        assert client("pkg digest " + CACHE) == accepted_digest
        assert client("greet") == "greet signed 2.0\n"

    # Installing still resolves from generation 2 while the HTTP index is stale.
    publish(server, first)
    assert "Installed greet 2.0." in client("pkg install greet")
    assert client("greet") == "greet signed 2.0\n"
    assert server("write /site/greet/2.0/package.spkg tampered") == ""
    assert "Repository package SHA-256 mismatch" in client("pkg install greet")
    assert client("greet") == "greet signed 2.0\n"
    assert client("pkg digest " + CACHE) == accepted_digest
    assert not [entry for entry in client("ls /").splitlines() if entry.startswith(".pkg-repo-")]
    assert server("kill " + web_server) == ""
    print("Two guests verified OpenSSL-signed releases, upgraded to generation 2, and preserved it through rejected updates after reboot.",
          flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--crypto-only", action="store_true", help="Run host crypto checks without Docker guests.")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as path:
        directory = Path(path)
        check_rfc_vectors(directory)
        if not args.crypto_only:
            with pair() as (client, server, _):
                configure(client, server)
                check_repository(client, server, directory)


if __name__ == "__main__":
    main()
