#ifndef SOLIN_PKG_FORMAT_H
#define SOLIN_PKG_FORMAT_H

#include "pkg-sha256.h"
#include "stream.h"
#include <program_format.h>

/*
 * SOLINPKG v1, serialized without native C struct padding:
 *   0     8   ASCII magic "SOLINPKG"
 *   8     4   little-endian format version (1)
 *   12    4   little-endian ELF byte count
 *   16   32   NUL-padded package name
 *   48   32   NUL-padded version
 *   80   32   SHA-256 of bytes 0–79 followed by the ELF
 *   112   N   complete Solin executable
 */
enum {
    PKG_NAME_MAX = 31, PKG_VERSION_MAX = 31,
    PKG_ELF_LIMIT = 512 * 1024, PKG_HEADER_SIZE = 112,
    PKG_FILE_LIMIT = PKG_HEADER_SIZE + PKG_ELF_LIMIT,
    PKG_NAME_OFFSET = 16, PKG_VERSION_OFFSET = 48, PKG_DIGEST_OFFSET = 80
};

struct pkg_package {
    char name[PKG_NAME_MAX + 1];
    char version[PKG_VERSION_MAX + 1];
    const unsigned char *elf;
    unsigned long elf_size;
    unsigned char digest[PKG_DIGEST_SIZE];
};

static inline bool pkg_lower_or_digit(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

static inline bool pkg_version_alnum(char c)
{
    return pkg_lower_or_digit(c) || (c >= 'A' && c <= 'Z');
}

static inline bool pkg_name_valid(const char *text)
{
    if (!pkg_lower_or_digit(text[0]))
        return false;
    for (unsigned i = 1; text[i]; ++i) {
        char c = text[i];
        if (i == PKG_NAME_MAX || (!pkg_lower_or_digit(c) && c != '-' && c != '_'))
            return false;
    }
    return true;
}

static inline bool pkg_version_valid(const char *text)
{
    if (!pkg_version_alnum(text[0]))
        return false;
    for (unsigned i = 1; text[i]; ++i) {
        char c = text[i];
        if (i == PKG_VERSION_MAX ||
            (!pkg_version_alnum(c) && c != '-' && c != '_' && c != '.' && c != '+'))
            return false;
    }
    return true;
}

static inline bool pkg_zero_padded(const unsigned char *data, unsigned length)
{
    unsigned i = 0;
    while (i < length && data[i])
        ++i;
    if (i == length)
        return false;
    while (i < length) {
        if (data[i++])
            return false;
    }
    return true;
}

static inline uint32_t pkg_read_u32le(const unsigned char *bytes)
{
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static inline void pkg_write_u32le(unsigned char *bytes, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        bytes[i] = (unsigned char)(value >> (i * 8));
}

static inline bool pkg_bytes_equal(const void *left, const void *right, unsigned length)
{
    const unsigned char *a = left, *b = right;
    for (unsigned i = 0; i < length; ++i)
        if (a[i] != b[i])
            return false;
    return true;
}

static inline const char *pkg_parse(const void *image, unsigned long size, struct pkg_package *package)
{
    const unsigned char *bytes = image;
    if (size < PKG_HEADER_SIZE || size > PKG_FILE_LIMIT || !pkg_bytes_equal(bytes, "SOLINPKG", 8))
        return "Invalid package header or size.\n";
    if (pkg_read_u32le(bytes + 8) != 1)
        return "Unsupported package format version.\n";

    unsigned long elf_size = pkg_read_u32le(bytes + 12);
    if (!elf_size || elf_size != size - PKG_HEADER_SIZE)
        return "Invalid package payload size.\n";
    const unsigned char *name = bytes + PKG_NAME_OFFSET;
    const unsigned char *version = bytes + PKG_VERSION_OFFSET;
    if (!pkg_zero_padded(name, sizeof(package->name)) || !pkg_name_valid((const char *)name))
        return "Invalid package name.\n";
    if (!pkg_zero_padded(version, sizeof(package->version)) || !pkg_version_valid((const char *)version))
        return "Invalid package version.\n";

    const unsigned char *elf = bytes + PKG_HEADER_SIZE;
    unsigned char digest[PKG_DIGEST_SIZE];
    pkg_sha256_parts(bytes, PKG_DIGEST_OFFSET, elf, elf_size, digest);
    if (!pkg_bytes_equal(digest, bytes + PKG_DIGEST_OFFSET, sizeof(digest)))
        return "Package SHA-256 mismatch.\n";
    struct program program;
    if (!solin_program_parse(elf, elf_size, &program))
        return "Unsupported Solin executable.\n";

    memcpy(package->name, name, sizeof(package->name));
    memcpy(package->version, version, sizeof(package->version));
    memcpy(package->digest, digest, sizeof(package->digest));
    package->elf = elf;
    package->elf_size = elf_size;
    return 0;
}

static inline int pkg_format_error(const char *message)
{
    write_string(2, message);
    return 1;
}

static inline unsigned char *pkg_read_image(const char *path, unsigned long limit,
                                             unsigned prefix, unsigned long *size)
{
    struct solin_file_info info;
    long status = file_stat(path, &info, SOLIN_FILE_SELF);
    if (status < 0) {
        print_file_error(status);
        return 0;
    }
    if (info.kind == SOLIN_FILE_DIRECTORY) {
        print_file_error(SOLIN_FILE_IS_DIRECTORY);
        return 0;
    }
    if (info.size > limit) {
        pkg_format_error("Input file exceeds the size limit.\n");
        return 0;
    }

    /* Keep a valid pointer even for empty input. Reserve room for a header when building. */
    unsigned char *image = user_alloc(info.size + prefix + 1);
    if (!image) {
        pkg_format_error("Not enough memory to read input file.\n");
        return 0;
    }
    long count = file_read(path, image + prefix, info.size);
    if (count < 0) {
        print_file_error(count);
        return 0;
    }
    if ((unsigned long)count != info.size) {
        pkg_format_error("Input file changed while reading.\n");
        return 0;
    }
    *size = info.size;
    return image;
}

static inline unsigned char *pkg_read(const char *path, unsigned long limit, unsigned long *size)
{
    return pkg_read_image(path, limit, 0, size);
}

static inline int pkg_build(const char *name, const char *version, const char *elf_path, const char *output_path)
{
    if (!pkg_name_valid(name))
        return pkg_format_error("Invalid package name.\n");
    if (!pkg_version_valid(version))
        return pkg_format_error("Invalid package version.\n");

    unsigned long elf_size;
    unsigned char *image = pkg_read_image(elf_path, PKG_ELF_LIMIT, PKG_HEADER_SIZE, &elf_size);
    if (!image)
        return 1;
    unsigned char *elf = image + PKG_HEADER_SIZE;
    struct program program;
    if (!solin_program_parse(elf, elf_size, &program))
        return pkg_format_error("Unsupported Solin executable.\n");

    memset(image, 0, PKG_HEADER_SIZE);
    memcpy(image, "SOLINPKG", 8);
    pkg_write_u32le(image + 8, 1);
    pkg_write_u32le(image + 12, elf_size);
    memcpy(image + PKG_NAME_OFFSET, name, strlen(name));
    memcpy(image + PKG_VERSION_OFFSET, version, strlen(version));
    pkg_sha256_parts(image, PKG_DIGEST_OFFSET, elf, elf_size, image + PKG_DIGEST_OFFSET);

    long count = file_write(output_path, image, PKG_HEADER_SIZE + elf_size, 0);
    if (count < 0) {
        print_file_error(count);
        return 1;
    }
    return 0;
}

static inline int pkg_inspect(const char *path)
{
    unsigned long size;
    const unsigned char *image = pkg_read(path, PKG_FILE_LIMIT, &size);
    if (!image)
        return 1;
    struct pkg_package package;
    const char *error = pkg_parse(image, size, &package);
    if (error)
        return pkg_format_error(error);

    char digest[PKG_DIGEST_HEX_SIZE], length[22];
    pkg_digest_hex(package.digest, digest);
    length[sizeof(length) - 1] = '\0';
    char *bytes = format_unsigned(length + sizeof(length) - 1, package.elf_size);
    return !(write_string(1, "Name: ") && write_string(1, package.name) &&
             write_string(1, "\nVersion: ") && write_string(1, package.version) &&
             write_string(1, "\nELF bytes: ") && write_string(1, bytes) &&
             write_string(1, "\nSHA-256: ") && write_string(1, digest) &&
             write_string(1, "\n"));
}

#endif
