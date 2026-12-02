#include "pkg-ed25519.h"
#include "pkg-index.h"
#include "pkg-stage.h"

static int error(const char *message)
{
    write_string(2, message);
    return 1;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static void hex_encode(char *hex, const unsigned char *data, unsigned size)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < size; ++i) {
        hex[2 * i] = digits[data[i] >> 4];
        hex[2 * i + 1] = digits[data[i] & 15];
    }
}

/* The publisher supplies an externally generated seed as 64 lower-case hex digits. */
static bool load_key(const char *path, unsigned char expanded[64], unsigned char key[32])
{
    char hex[65];
    long size = file_read(path, hex, sizeof(hex));
    if (size != 64 && !(size == 65 && hex[64] == '\n'))
        return false;
    unsigned char seed[32];
    for (unsigned i = 0; i < sizeof(seed); ++i) {
        int high = hex_digit(hex[2 * i]), low = hex_digit(hex[2 * i + 1]);
        if (high < 0 || low < 0)
            return false;
        seed[i] = (high << 4) + low;
    }
    ed25519_sha512(expanded, seed, sizeof(seed));
    expanded[0] &= 248;
    expanded[31] &= 63;
    expanded[31] |= 64;
    ed25519_field point[4];
    ed25519_base_scale(point, expanded);
    ed25519_point_encode(key, point);
    return true;
}

/* RFC 8032 Ed25519. Message starts at offset 64, leaving room for R and A. */
static void sign_index(unsigned char signature[64], const unsigned char expanded[64],
                       const unsigned char key[32], unsigned char *work, unsigned size)
{
    unsigned char nonce[64], challenge[64];
    memcpy(work + 32, expanded + 32, 32);
    ed25519_sha512(nonce, work + 32, 32 + size);
    ed25519_scalar_reduce(nonce);
    ed25519_field point[4];
    ed25519_base_scale(point, nonce);
    ed25519_point_encode(signature, point);

    memcpy(work, signature, 32);
    memcpy(work + 32, key, 32);
    ed25519_sha512(challenge, work, 64 + size);
    ed25519_scalar_reduce(challenge);
    int64_t product[64] = {0};
    for (unsigned i = 0; i < 32; ++i) {
        product[i] += nonce[i];
        for (unsigned j = 0; j < 32; ++j)
            product[i + j] += (int64_t)challenge[i] * expanded[j];
    }
    ed25519_scalar_mod_order(signature + 32, product);
}

/* Keep active readers on the old file and preserve any concurrent replacement. */
static int publish(const char *path, const unsigned char *envelope, unsigned length)
{
    char *old = user_alloc(PKG_SIGNED_LIMIT);
    if (!old)
        return error("pkg-sign: Not enough memory.\n");
    long size = file_read(path, old, PKG_SIGNED_LIMIT);
    if (size >= 0) {
        if ((unsigned long)size < sizeof(PKG_SIGNED_HEADER) - 1)
            return error("pkg-sign: An unrelated file occupies the output path.\n");
        for (unsigned i = 0; i < sizeof(PKG_SIGNED_HEADER) - 1; ++i)
            if (old[i] != PKG_SIGNED_HEADER[i])
                return error("pkg-sign: An unrelated file occupies the output path.\n");
    } else if (size != SOLIN_FILE_MISSING) {
        print_file_error(size);
        return 1;
    }

    char stage[] = PKG_REPO_STAGE;
    if (!pkg_repo_reserve(stage))
        return 1;
    long status = file_write(stage, envelope, length, 0);
    if (status == (long)length)
        status = file_rename_if(stage, path, size < 0 ? NULL : old, size < 0 ? 0 : size);
    pkg_repo_release(stage);
    if (status < 0)
        print_file_error(status);
    return status != 0;
}

int main(int argc, char **argv)
{
    bool show_key = argc == 3 && !strcmp(argv[1], "public");
    if (!show_key && argc != 5)
        return error("Usage: pkg-sign public SEEDFILE | pkg-sign SEEDFILE GENERATION INDEX OUTPUT\n");
    unsigned char expanded[64], key[32];
    if (!load_key(argv[show_key ? 2 : 1], expanded, key))
        return error("pkg-sign: Expected a seed file containing 64 lowercase hex digits.\n");
    if (show_key) {
        char hex[65];
        hex_encode(hex, key, 32);
        hex[64] = '\n';
        return !write_all(1, hex, sizeof(hex));
    }

    uint64_t value;
    unsigned generation_length = strlen(argv[2]);
    if (!pkg_index_generation(argv[2], generation_length, &value))
        return error("pkg-sign: Invalid generation.\n");
    unsigned prefix = sizeof(PKG_SIGNED_HEADER) - 1 + generation_length + 1;
    unsigned char *work = user_alloc(64 + prefix + PKG_INDEX_LIMIT + 129);
    if (!work)
        return error("pkg-sign: Not enough memory.\n");
    unsigned char *message = work + 64, *body = message + prefix;
    memcpy(message, PKG_SIGNED_HEADER, sizeof(PKG_SIGNED_HEADER) - 1);
    memcpy(message + sizeof(PKG_SIGNED_HEADER) - 1, argv[2], generation_length);
    message[prefix - 1] = '\n';
    long bytes = file_read(argv[3], body, PKG_INDEX_LIMIT);
    if (bytes < 0) {
        print_file_error(bytes);
        return 1;
    }
    static const char index_header[] = PKG_INDEX_HEADER;
    if (bytes < (long)sizeof(index_header) - 1)
        return error("pkg-sign: Expected a repository index.\n");
    for (unsigned i = 0; i < sizeof(index_header) - 1; ++i)
        if (body[i] != index_header[i])
            return error("pkg-sign: Expected a repository index.\n");
    unsigned char signature[64];
    sign_index(signature, expanded, key, work, prefix + bytes);
    memmove(body + 129, body, bytes);
    hex_encode((char *)body, signature, 64);
    body[128] = '\n';
    return publish(argv[4], message, prefix + 129 + bytes);
}
