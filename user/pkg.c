#include "pkg-bundle.h"
#include "pkg-local.h"
#include "pkg-repo.h"
#include "pkg-restore.h"
#include "service.h"
#include <string.h>

static int usage(void)
{
    write_string(2, "Usage: pkg build NAME VERSION ELF OUTPUT | pkg build MANIFEST OUTPUT | pkg inspect FILE\n"
                    "       pkg install FILE|NAME | pkg list | pkg remove NAME\n"
                    "       pkg entry FILE | pkg digest FILE | pkg trust URL PUBLIC_KEY | pkg update\n"
                    "       pkg trial SERVICE PACKAGE URL EXPECTED\n");
    return 1;
}

static bool local_archive(const char *argument)
{
    const char *end = argument;
    while (*end) {
        if (*end++ == '/')
            return true;
    }
    return end - argument >= 5 && !strcmp(end - 5, ".spkg");
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return usage();
    if (argc == 4 && !strcmp(argv[1], "trust"))
        return pkg_signed_trust(argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "restore-service"))
        return pkg_restore(argv[2], argv[3]);
    if (argc == 2 && !strcmp(argv[1], "update"))
        return pkg_signed_update();
    if (argc == 4 && !strcmp(argv[1], "build"))
        return pkg_build_manifest(argv[2], argv[3]);
    if (argc == 6 && !strcmp(argv[1], "build"))
        return pkg_build(argv[2], argv[3], argv[4], argv[5]);
    if (argc == 6 && !strcmp(argv[1], "trial")) {
        if (!svc_name_valid(argv[2]))
            return pkg_repo_error("pkg: Invalid service name.\n");
        struct pkg_trial trial = {.service = argv[2], .url = argv[4], .expected = argv[5]};
        return pkg_install_named(argv[3], &trial);
    }
    if (argc == 2 && !strcmp(argv[1], "list"))
        return pkg_list_local();
    if (argc != 3)
        return usage();
    if (!strcmp(argv[1], "inspect"))
        return pkg_inspect(argv[2]);
    if (!strcmp(argv[1], "install"))
        return local_archive(argv[2]) ? pkg_install_local(argv[2]) : pkg_install_named(argv[2], NULL);
    if (!strcmp(argv[1], "remove"))
        return pkg_remove_local(argv[2]);
    if (!strcmp(argv[1], "entry"))
        return pkg_repo_entry(argv[2]);
    if (!strcmp(argv[1], "digest"))
        return pkg_repo_digest(argv[2]);
    return usage();
}
