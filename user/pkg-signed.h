#ifndef SOLIN_PKG_SIGNED_H
#define SOLIN_PKG_SIGNED_H

#include "pkg-ed25519.h"

#define PKG_SIGNED_CONFIG "/etc/pkg.signed"
#define PKG_SIGNED_CACHE "/etc/pkg.signed-index"

enum {
    PKG_SIGNED_KEY_BYTES = 32,
    PKG_SIGNED_SIGNATURE_BYTES = 64,
    PKG_SIGNED_GENERATION_DIGITS = 20,
    PKG_SIGNED_CONFIG_LIMIT = PKG_INDEX_URL_LIMIT + 2 * PKG_SIGNED_KEY_BYTES + 2,
};

struct pkg_signed_snapshot {
    uint64_t generation;
    char *index;
    unsigned long index_size;
};

static int pkg_signed_hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static bool pkg_signed_decode(const char *hex, unsigned char *output, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) {
        int high = pkg_signed_hex_digit(hex[2 * i]);
        int low = pkg_signed_hex_digit(hex[2 * i + 1]);
        if (high < 0 || low < 0)
            return false;
        output[i] = (unsigned char)((high << 4) + low);
    }
    return true;
}

/* 0 means unconfigured, 1 means configured, and -1 means unreadable or invalid. */
static int pkg_signed_config(char *url, char **component, unsigned char key[PKG_SIGNED_KEY_BYTES])
{
    char config[PKG_SIGNED_CONFIG_LIMIT];
    long size = file_read(PKG_SIGNED_CONFIG, config, sizeof(config));
    if (size == SOLIN_FILE_MISSING) {
        struct solin_file_info info;
        long cache = file_stat(PKG_SIGNED_CACHE, &info, SOLIN_FILE_SELF);
        if (cache == SOLIN_FILE_MISSING)
            return 0;
        pkg_repo_error("pkg: Signed repository cache has no readable trust configuration.\n");
        return -1;
    }

    const unsigned key_hex_size = 2 * PKG_SIGNED_KEY_BYTES;
    if (size > (long)(key_hex_size + 2)) {
        unsigned url_size = size - key_hex_size - 2;
        if (config[url_size] == ' ' && config[size - 1] == '\n' &&
            pkg_signed_decode(config + url_size + 1, key, PKG_SIGNED_KEY_BYTES)) {
            memcpy(url, config, url_size);
            url[url_size] = '\0';
            *component = pkg_repo_url_component(url);
            if (*component && strlen(url) == url_size)
                return 1;
        }
    }
    pkg_repo_error("pkg: Invalid signed repository trust configuration.\n");
    return -1;
}

static int pkg_signed_trust(const char *url, const char *key_hex)
{
    unsigned long url_size = strlen(url);
    unsigned char key[PKG_SIGNED_KEY_BYTES];
    char config[PKG_SIGNED_CONFIG_LIMIT];
    if (url_size > PKG_INDEX_URL_LIMIT)
        return pkg_repo_error("pkg: Invalid signed repository index URL.\n");
    memcpy(config, url, url_size + 1);
    if (!pkg_repo_url_component(config))
        return pkg_repo_error("pkg: Invalid signed repository index URL.\n");
    if (strlen(key_hex) != 2 * PKG_SIGNED_KEY_BYTES ||
        !pkg_signed_decode(key_hex, key, PKG_SIGNED_KEY_BYTES) || !pkg_ed25519_key_valid(key))
        return pkg_repo_error("pkg: Invalid Ed25519 publisher key.\n");

    config[url_size] = ' ';
    memcpy(config + url_size + 1, key_hex, 2 * PKG_SIGNED_KEY_BYTES);
    unsigned long config_size = url_size + 2 * PKG_SIGNED_KEY_BYTES + 2;
    config[config_size - 1] = '\n';

    char stage[] = PKG_REPO_STAGE;
    if (!pkg_repo_reserve(stage))
        return 1;
    long result = file_write(stage, config, config_size, 0);
    if (result == (long)config_size)
        result = file_rename_if(stage, PKG_SIGNED_CONFIG, NULL, 0);
    else if (result >= 0)
        result = SOLIN_FILE_IO;
    pkg_repo_release(stage);
    if (result == SOLIN_FILE_CHANGED)
        return pkg_repo_error("pkg: Repository trust is already configured.\n");
    if (result != 0) {
        if (result < 0)
            print_file_error(result);
        return pkg_repo_error("pkg: Could not store repository trust.\n");
    }
    return !write_string(1, "Trusted Ed25519 publisher. Run pkg update to fetch the signed index.\n");
}

static const char *pkg_signed_parse(char *envelope, unsigned long size, const unsigned char *key,
                                    unsigned char *workspace, struct pkg_signed_snapshot *snapshot)
{
    const unsigned header_size = sizeof(PKG_SIGNED_HEADER) - 1;
    const unsigned signature_size = 2 * PKG_SIGNED_SIGNATURE_BYTES + 1;
    if (size <= header_size + signature_size + 2 ||
        !pkg_bytes_equal(envelope, PKG_SIGNED_HEADER, header_size))
        return "pkg: Invalid signed repository index header.\n";

    unsigned prefix_size = header_size;
    uint64_t generation;
    while (prefix_size < size && envelope[prefix_size] != '\n')
        ++prefix_size;
    if (prefix_size == size ||
        !pkg_index_generation(envelope + header_size, prefix_size - header_size, &generation))
        return "pkg: Invalid signed repository generation.\n";
    ++prefix_size;
    if (prefix_size + signature_size >= size)
        return "pkg: Invalid signed repository signature encoding.\n";

    unsigned char signature[PKG_SIGNED_SIGNATURE_BYTES];
    char *encoded = envelope + prefix_size;
    if (encoded[signature_size - 1] != '\n' ||
        !pkg_signed_decode(encoded, signature, sizeof(signature)))
        return "pkg: Invalid signed repository signature encoding.\n";

    char *index = encoded + signature_size;
    unsigned long index_size = size - (index - envelope);
    if (index_size > PKG_INDEX_LIMIT)
        return "pkg: Signed repository index exceeds the size limit.\n";

    /* RFC 8032 hashes R and the publisher key before the exact message bytes. */
    memcpy(workspace + PKG_SIGNED_SIGNATURE_BYTES, envelope, prefix_size);
    memcpy(workspace + PKG_SIGNED_SIGNATURE_BYTES + prefix_size, index, index_size);
    if (!pkg_ed25519_verify(key, signature, workspace, prefix_size + index_size))
        return "pkg: Repository index signature verification failed.\n";
    const char *error = pkg_validate_repo_index(index, index_size);
    if (error)
        return error;
    *snapshot = (struct pkg_signed_snapshot){generation, index, index_size};
    return NULL;
}

/* A single read keeps the cache size and contents from the same checkpoint. */
static long pkg_signed_read_cache(char *envelope)
{
    return file_read(PKG_SIGNED_CACHE, envelope, PKG_SIGNED_LIMIT);
}

static int pkg_signed_index(char *url, char **component, char **index, unsigned long *size)
{
    unsigned char key[PKG_SIGNED_KEY_BYTES];
    int configured = pkg_signed_config(url, component, key);
    if (configured != 1)
        return configured;

    char *envelope = user_alloc(PKG_SIGNED_LIMIT);
    unsigned char *workspace = user_alloc(PKG_SIGNED_LIMIT + PKG_SIGNED_SIGNATURE_BYTES);
    if (!envelope || !workspace) {
        pkg_repo_error("pkg: Not enough memory to read signed repository index.\n");
        return -1;
    }
    long count = pkg_signed_read_cache(envelope);
    if (count < 0) {
        if (count != SOLIN_FILE_MISSING)
            print_file_error(count);
        pkg_repo_error("pkg: No readable signed repository index. Run pkg update.\n");
        return -1;
    }

    struct pkg_signed_snapshot snapshot;
    const char *error = pkg_signed_parse(envelope, count, key, workspace, &snapshot);
    if (error) {
        pkg_repo_error(error);
        return -1;
    }
    *index = snapshot.index;
    *size = snapshot.index_size;
    return 1;
}

static int pkg_signed_publish(const char *stage, const unsigned char *key)
{
    char *previous = user_alloc(PKG_SIGNED_LIMIT);
    unsigned char *workspace = user_alloc(PKG_SIGNED_LIMIT + PKG_SIGNED_SIGNATURE_BYTES);
    if (!previous || !workspace)
        return pkg_repo_error("pkg: Not enough memory to authenticate repository index.\n");
    unsigned long size;
    char *envelope = (char *)pkg_read(stage, PKG_SIGNED_LIMIT, &size);
    if (!envelope)
        return 1;
    struct pkg_signed_snapshot candidate;
    const char *error = pkg_signed_parse(envelope, size, key, workspace, &candidate);
    if (error)
        return pkg_repo_error(error);

    /* Compare the complete prior checkpoint in the same syscall as its replacement. */
    for (;;) {
        long count = pkg_signed_read_cache(previous);
        if (count >= 0) {
            struct pkg_signed_snapshot accepted;
            error = pkg_signed_parse(previous, count, key, workspace, &accepted);
            if (error)
                return pkg_repo_error(error);
            if (candidate.generation < accepted.generation)
                return pkg_repo_error("pkg: Stale signed repository generation.\n");
            if (candidate.generation == accepted.generation) {
                if (candidate.index_size != accepted.index_size ||
                    !pkg_bytes_equal(candidate.index, accepted.index, accepted.index_size))
                    return pkg_repo_error("pkg: Conflicting index for the accepted repository generation.\n");
                return !write_string(1, "Signed repository index is already current.\n");
            }
        } else if (count != SOLIN_FILE_MISSING) {
            print_file_error(count);
            return pkg_repo_error("pkg: Could not read the previous signed repository index.\n");
        }

        long status = file_rename_if(stage, PKG_SIGNED_CACHE, count < 0 ? NULL : previous,
                                     count < 0 ? 0 : (unsigned long)count);
        if (status == SOLIN_FILE_CHANGED)
            continue;
        if (status < 0) {
            print_file_error(status);
            return pkg_repo_error("pkg: Could not publish the signed repository index.\n");
        }
        char digits[PKG_SIGNED_GENERATION_DIGITS + 1];
        digits[sizeof(digits) - 1] = '\0';
        return !(write_string(1, "Accepted signed repository generation ") &&
                 write_string(1, format_unsigned(digits + sizeof(digits) - 1, candidate.generation)) &&
                 write_string(1, ".\n"));
    }
}

static int pkg_signed_update(void)
{
    char url[PKG_INDEX_URL_LIMIT + 1], *component;
    unsigned char key[PKG_SIGNED_KEY_BYTES];
    int configured = pkg_signed_config(url, &component, key);
    if (configured < 0)
        return 1;
    if (!configured)
        return pkg_repo_error("pkg: Run pkg trust URL PUBLISHER_KEY to configure a signed repository.\n");

    char stage[] = PKG_REPO_STAGE;
    if (!pkg_repo_reserve(stage))
        return 1;
    int result = pkg_repo_fetch(url, stage, PKG_SIGNED_LIMIT)
        ? pkg_signed_publish(stage, key)
        : pkg_repo_error("pkg: Could not fetch the signed repository index.\n");
    pkg_repo_release(stage);
    return result;
}

#endif
