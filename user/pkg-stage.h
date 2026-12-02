#ifndef SOLIN_PKG_STAGE_H
#define SOLIN_PKG_STAGE_H

#include "stream.h"

#define PKG_REPO_STAGE "/.pkg-repo-00/download"
enum { PKG_REPO_STAGE_SIZE = sizeof(PKG_REPO_STAGE) };
static const char pkg_repo_digits[] = "0123456789abcdef";

static bool pkg_repo_reserve(char stage[PKG_REPO_STAGE_SIZE])
{
    char *tag = stage + sizeof("/.pkg-repo-") - 1;
    char *slash = tag + 2;
    /* Reserve the directory atomically so concurrent operations use distinct files. */
    *slash = '\0';
    long reserved = SOLIN_FILE_EXISTS;
    for (unsigned i = 0; i < 256 && reserved == SOLIN_FILE_EXISTS; ++i) {
        tag[0] = pkg_repo_digits[i / 16];
        tag[1] = pkg_repo_digits[i % 16];
        reserved = file_mkdir(stage);
    }
    *slash = '/';
    if (reserved >= 0)
        return true;
    print_file_error(reserved);
    write_string(2, "Could not reserve a repository staging directory.\n");
    return false;
}

static void pkg_repo_release(char stage[PKG_REPO_STAGE_SIZE])
{
    file_remove(stage);
    char *slash = stage + sizeof("/.pkg-repo-00") - 1;
    *slash = '\0';
    file_remove(stage);
    *slash = '/';
}

#endif
