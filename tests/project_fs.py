"""Grow a source tree on a private disk, then verify every file after a cold start."""
import re
import subprocess

from milestones import edit
from shell_tools import boot


TREE = """void copy(char *dst, const char *src) {
    while (*src) { *dst = *src; src = src + 1; dst = dst + 1; }
    *dst = 0;
}
int main(int argc, char **argv) {
    char *path;
    char *source;
    char *actual;
    long file;
    int i;
    int n;
    int j;
    if (argc != 2) return 1;
    path = user_alloc(20);
    source = user_alloc(64);
    actual = user_alloc(64);
    if (!path || !source || !actual) return 2;
    copy(path, "unit1000.c");
    copy(source, "int main(void) { return 1000; }\\n");
    i = 0;
    while (i < 1000) {
        n = 1000 + i;
        j = 3;
        while (j >= 0) {
            path[4+j] = '0' + n % 10;
            source[24+j] = path[4+j];
            n = n / 10;
            j = j - 1;
        }
        if (argv[1][0] == 'e') {
            file = fd_open(path, 3);
            if (file < 0 || fd_close(file) < 0) return 3;
        } else if (argv[1][0] == 'w') {
            if (file_write(path, source, 32, 0) != 32) return 4;
        } else {
            if (file_read(path, actual, 64) != 32) return 5;
            j = 0;
            while (j < 32) {
                if (actual[j] != source[j]) return 6;
                j = j + 1;
            }
        }
        i = i + 1;
    }
    console_write("ok\\n", 3);
    return 0;
}
"""


def used(sh):
    result = sh("fsck", timeout=60)
    match = re.fullmatch(r"Filesystem is consistent\. (\d+) allocated blocks\.\n", result)
    assert match, result
    return int(match.group(1))


def main():
    volume = subprocess.check_output(["docker", "volume", "create"], text=True).strip()
    try:
        with boot(volume) as sh:
            edit(sh, "tree.c", TREE)
            assert sh("cc tree.c tree") == ""
            assert sh("mkdir project") == ""
            assert sh("cd project") == ""
            empty = used(sh)
            assert sh("run /tree empty", timeout=180) == "ok\n"
            # One namespace page serves 16 entries. Empty files need no payload or index.
            assert 0 < used(sh) - empty <= 64
            assert sh("run /tree write", timeout=180) == "ok\n"
            assert sh("ls | wc -l", timeout=60) == "1000\n"
            assert sh("mv /project /sources") == ""
            assert sh("pwd") == "/sources\n"
            assert sh("mkdir nested") == ""
            assert sh("mv /sources nested/cycle") != ""
            assert sh("rm nested") == ""
            assert sh("cd /") == ""
            # Grow a binary stream past the previous 512 KiB per-file limit.
            assert sh("cat /bin/sh > large") == ""
            size = int(sh("wc -c large"))
            while size <= 512 * 1024:
                assert sh("cat large large > next", timeout=60) == ""
                assert sh("mv next large") == ""
                size *= 2
            assert int(sh("wc -c large")) == size
            assert used(sh) > empty
        with boot(volume) as sh:
            assert int(sh("wc -c large")) == size
            assert sh("cd sources") == ""
            names = set(sh("ls", timeout=60).splitlines())
            assert names == {f"unit{i}.c" for i in range(1000, 2000)}
            assert sh("run /tree verify", timeout=120) == "ok\n"
            assert sh("cat unit1999.c") == "int main(void) { return 1999; }\n"
            assert used(sh) > empty
    finally:
        subprocess.run(["docker", "volume", "rm", volume], check=True, stdout=subprocess.DEVNULL)
    print("All 1,000 source files and the large binary survived a cold start.")


if __name__ == "__main__":
    main()
