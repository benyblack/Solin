"""Drive guest commands as dev and edit files through the graphical desktop."""
import shlex

from gui import text_at, wait_frame
from ssh_transfer import open_in_files


def dev(shell, script, timeout=90):
    # Use a login shell on the guest. The completion marker distinguishes a
    # successful silent command from a failed launch at the native prompt.
    marker = "__SOLIN_PEER_SUCCESS__"
    # The native console reads one line. Dash must report success even for
    # scripts whose last command is a pipeline or an AND-list.
    assert "\n" not in script
    command = f"set -e; cd /home/dev; {script}; [ $? -eq 0 ] && printf '\\n%s\\n' {marker}"
    output = shell("busybox su - dev -c " + shlex.quote(command), timeout=timeout)
    ending = "\n" + marker + "\n"
    assert output.endswith(ending), (script, output)
    return output[:-len(ending)]


def edit_file(viewer, shell, folders, name, original, added, screenshot=None):
    def expect(text, x, y, image=None):
        wait_frame(viewer, lambda: text_at(viewer, text, x, y, 2), image, text)
    viewer.click(392, 38)
    expect("Editor", 246, 109)
    # Files remembers the last directory. Navigate up until the root is visible.
    for _ in range(32):
        viewer.capture()
        if text_at(viewer, "/ ", 30, 147, 2):
            break
        viewer.click(184, 116)
    expect("/ ", 30, 147)
    path = "/"
    for folder in folders:
        open_in_files(viewer, shell, path, folder)
        path = path.rstrip("/") + "/" + folder
        expect(path + " " if len(path) < 14 else path[:11], 30, 147)
    open_in_files(viewer, shell, path, name)
    expect(original, 250, 183)
    viewer.click(255, 190)
    viewer.key(0xff57)
    viewer.key(0xff0d)
    viewer.type_text(added)
    viewer.key(ord("s"), control=True)
    viewer.pointer(980, 35)
    expect("Saved file.", 17, 457, screenshot)
