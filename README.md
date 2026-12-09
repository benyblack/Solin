# Solin

Solin is a small ARM64 operating system for the QEMU `virt` machine with support for up to two CPU cores. It boots a user-space shell from disk, streams data between isolated programs through pipes, and can assemble, compile, link, install, and boot its own kernel from source inside the guest. Inside the guest you can also rebuild the shell and core utilities, try a matched kernel and userland release, and roll back automatically if the new shell fails to start.

## Run

Start Docker and run `make run` from this directory. The first build downloads
the compiler and emulator. `make run` and `make gui` default to one guest CPU.
To start with two guest CPUs, run `make run SOLIN_CPUS=2` or
`make gui SOLIN_CPUS=2`.

At the serial prompt, try the following commands.

```text
solin# write note my first Solin file
solin# reboot
Rebooting.
Solin bootloader
Booting confirmed kernel.
Solin | ARM64
Type help for commands.
solin# cat note
my first Solin file
solin# poweroff
```

## SSH from your Mac

Solin can boot an SSH server and accept a Mac OpenSSH client before anyone touches its console. To set up a separate disk, run these commands on the Mac. The installer enrolls the public key for the guest’s `root` account. You can also enroll a separate key for an unprivileged `dev` account.

```sh
export SOLIN_VOLUME=solin-ssh-data
make install-dropbear SSH_PUBLIC_KEY="$HOME/.ssh/id_ed25519.pub"
make install-htop
make ssh-vm
```

Leave the VM running. On the first connection, compare the host fingerprint shown by SSH with the one printed by `run /bin/dropbearkey -y -f /etc/dropbear/dropbear_ed25519_host_key` at the Solin serial console. Then run the following in a second Mac terminal.

```console
$ ssh -p 2222 root@127.0.0.1 uname
Solin aarch64
$ ssh -p 2222 root@127.0.0.1
```

The login shell is Dash. Run `htop`, resize the terminal, use the arrows to select a process, and press `q` to return to the shell. Type `exit` to disconnect. The bundled ARM64 Dropbear server accepts public keys and disables password logins and TCP forwarding. The launcher publishes port 2222 on Mac loopback. Use `SOLIN_SSH_PORT=2223` to select another port, or run `make gui SOLIN_SSH_PORT=2222` to use SSH and the graphical desktop on the same VM.

Each disk generates its own Ed25519 host key inside Solin and keeps it across reboots. Use `svc status sshd` to see the service state and `svc log sshd` to read its log. To turn it off now and on future boots, run `svc stop sshd` and `svc disable sshd`. Running `make install-dropbear` again on the stopped disk replaces the authorized client key and enables the service. Custom client keys can be selected with `ssh -i path/to/private_key` on the Mac.

### Enroll a developer account

Create a separate key for `dev` on the Mac. With the VM stopped and the same `SOLIN_VOLUME` exported, install both accounts. Install Git as well to host repositories on this disk.

```sh
ssh-keygen -t ed25519 -f "$HOME/.ssh/solin-dev"
make install-dropbear SSH_PUBLIC_KEY="$HOME/.ssh/id_ed25519.pub" DEV_SSH_PUBLIC_KEY="$HOME/.ssh/solin-dev.pub"
make install-git
make gui SOLIN_SSH_PORT=2222
```

The `dev` shell starts in `/home/dev` with UID and GID 1000. Use Linux commands such as `busybox ls`, `busybox cat`, and `git` there. Native Solin programs currently require root. SolinFS checks ownership, directory traversal, reads, and writes in the kernel. Shell and SFTP sessions have the same access to files. Only root can read the SSH server’s host private key or enter root’s home directory. Reinstalling with both keys updates both enrollments. Supplying only the root key retains the existing dev enrollment.

### Copy a file through the graphical Editor

In a fresh working directory on the Mac, create a private journal and upload it using stock `scp`. The final colon selects the remote account’s home directory.

```sh
printf '%s' 'Journal from Mac' > journal.txt
chmod 600 journal.txt
scp -i "$HOME/.ssh/solin-dev" -P 2222 journal.txt dev@127.0.0.1:
```

Open **Files and Editor → home → dev → journal.txt**. Add a second line, type `Saved in Solin`, and save. The saved file keeps its dev ownership and mode 0600. Download the edit under a new name. The interactive Mac `sftp` client works on the same port.

```sh
scp -i "$HOME/.ssh/solin-dev" -P 2222 dev@127.0.0.1:journal.txt journal-returned.txt
cat journal-returned.txt
sftp -i "$HOME/.ssh/solin-dev" -P 2222 dev@127.0.0.1
```

![Solin Editor showing journal.txt with the Mac's first line and the second line saved in the guest](docs/ssh-journal.png)

### Host a Git repository

From another Mac terminal, run the following in a local Git repository with at least one commit. The guest stores the bare repository on its SolinFS disk.

```sh
ssh -i "$HOME/.ssh/solin-dev" -o IdentitiesOnly=yes -p 2222 dev@127.0.0.1 'git init --bare --initial-branch=main /home/dev/project.git'
export GIT_SSH_COMMAND='ssh -i ~/.ssh/solin-dev -o IdentitiesOnly=yes'
url=ssh://dev@127.0.0.1:2222/home/dev/project.git
git push "$url" HEAD:refs/heads/main
git clone "$url" solin-checkout
```

To reproduce the SSH milestones, run `make build` and the following tests. The first four commands use temporary keys and disks, run on factory and guest-built Solin, and accept a `--port` option.

```sh
uv run tests/ssh.py
uv run tests/ssh_transfer.py --screenshots /tmp/solin-ssh-screens
uv run tests/ssh_git.py
uv run tests/ssh_users.py
python3 tests/ssh_provision.py
python3 tests/linux_credentials.py
```

The transfer test compares the edited journal and a 1,048,593-byte binary on both ends. The Git test compares both branches, their commits, an annotated tag, and binary contents after a cold boot. The account tests check separate keys, file permissions, persisted ownership, and access through SSH and SFTP.

### Connect two Solin VMs over SSH

The graphical Terminal can run the stock ARM64 OpenSSH client. A second Solin VM can host files and Git repositories for the first. On the Mac, provision two stopped disks using the two distinct public keys from the developer account example above.

```sh
for disk in solin-workstation solin-server; do
    make install-dropbear install-ssh-client install-rsync install-git \
        SOLIN_VOLUME="$disk" SSH_PUBLIC_KEY="$HOME/.ssh/id_ed25519.pub" \
        DEV_SSH_PUBLIC_KEY="$HOME/.ssh/solin-dev.pub"
done
```

Start the server and workstation in separate Mac terminals. Each opens its own desktop. Both use the same private QEMU Ethernet link.

```sh
make gui SOLIN_VOLUME=solin-server SOLIN_PEER=a SOLIN_PEER_LINK=solin-office-link
make gui SOLIN_VOLUME=solin-workstation SOLIN_PEER=b SOLIN_PEER_LINK=solin-office-link
```

At the **server’s serial console**, run `write /etc/network.conf static 10.77.0.2 255.255.255.0`, then `netup`. On the **workstation**, do the same with `10.77.0.1`. Both disks retain their settings across boots. At the workstation’s graphical Terminal, switch to the developer account and create its client key. Interactive SSH can prompt for a key passphrase. For the disposable two-VM desktop example, press Enter twice for an empty passphrase so Files can use this guest-only key in batch mode.

```console
solin# busybox su - dev
$ ssh-keygen -t ed25519 -f .ssh/id_ed25519
$ busybox cat .ssh/id_ed25519.pub
```

Append that public line to the server developer’s `/home/dev/.ssh/authorized_keys`. For example, enter `busybox su - dev` at the server console and run `printf '%s\n' 'PUBLIC_LINE' >> .ssh/authorized_keys`, replacing `PUBLIC_LINE` with the full public key. Read the server fingerprint with `dropbearkey -y -f /etc/dropbear/dropbear_ed25519_host_key` at its root console. Compare it with the first connection prompt on the workstation before accepting.

```console
$ ssh dev@10.77.0.2 'busybox id -un'
dev
```

![Graphical Terminal on the factory workstation showing the SSH command and the peer username dev](docs/ssh-peer-terminal.png)

OpenSSH stores the peer identity in `/home/dev/.ssh/known_hosts`. An unexpected replacement key stops the connection. For an incremental copy, run the following in the workstation’s developer shell. Open `/home/dev/notes/journal.txt` in Files and Editor, save an edit, and repeat the rsync command to send the changed file.

```sh
busybox mkdir -p notes
(umask 077; printf '%s' 'Solin field journal' > notes/journal.txt)
rsync -aO --itemize-changes notes/ dev@10.77.0.2:notes/
```

For Git, create a bare repository on the peer, then clone and push from the workstation. Git launches the guest's SSH client using the same developer key and pinned host identity.

```sh
ssh dev@10.77.0.2 'git init --bare -b main /home/dev/project.git'
git clone ssh://dev@10.77.0.2/home/dev/project.git project
cd project
printf '%s\n' 'Workstation Git' > guide.txt
git add guide.txt
git -c user.name=Dev -c user.email=dev@solin.test commit -m 'Add guide'
git push origin main
```

To reproduce milestones 7–9, run `make build` and `uv run tests/ssh_peers.py --screenshots /tmp/solin-ssh-peers`. The test uses disposable disks, reads the remote username from the graphical Terminal framebuffer, and checks rsync’s changed-file list and Git’s commit and file bytes after reboot. It swaps client and server roles between factory and guest-built Solin. Use `--ssh-only` for the login and host identity checks alone.

### Use a peer from the desktop

Follow the two-VM setup above. With both disks stopped, install the optional tools on each disk so either VM can host a session.

```sh
for disk in solin-workstation solin-server; do
    make install-htop install-tmux SOLIN_VOLUME="$disk"
done
```

**Remote Terminal.** In the workstation’s graphical Terminal, enter `busybox su - dev` and run `ssh -t dev@10.77.0.2 htop`. The process list comes from the peer. Drag the Terminal window taller to see more rows, use the arrows to select a process, and press `q` to return to the workstation’s shell.

**A session that survives losing the workstation.** From the same developer shell, create a named tmux session on the peer.

```sh
ssh -t dev@10.77.0.2 tmux new-session -s work htop
```

Leave the **server** VM running. After restarting the workstation, switch to `dev` in its graphical Terminal and run `ssh -t dev@10.77.0.2 tmux attach-session -d -t work`. The process in the pane keeps its PID. Press `q` to end this single-program session.

**Remote Files and Editor.** Open Files, choose **… → Connect to Server**, and enter `sftp://dev@10.77.0.2` to browse the peer’s developer home. You can also enter a directory, such as `sftp://dev@10.77.0.2/home/dev/notes`. Open a text file and save with Ctrl-S. Files opens regular text files up to 48 KiB. It uses `/home/dev/.ssh/id_ed25519` in batch mode and requires a host identity already pinned in the developer’s `known_hosts`. On save, it writes a temporary file beside the original, checks ownership and permissions, then asks the server to atomically rename it into place. If the connection drops before that rename, the original stays intact. A hidden `.solin-edit-*` staging file can remain in the remote directory after an interruption. If the server’s final reply is lost, reopen the file to check which version was saved.

Screenshots from the two-VM test show [remote htop after resizing Terminal](docs/ssh-remote-htop.png), [the reattached tmux pane](docs/ssh-tmux-reattached.png), and [the remote journal after saving](docs/ssh-sftp-editor.png).

To repeat the desktop SSH tests, run `make build` and `uv run tests/ssh_desktop.py --screenshots /tmp/solin-ssh-desktop`. The test swaps roles between factory and guest-built Solin, cuts power to the attached workstation during the tmux check, and verifies the remote journal directly on the server. Use `--milestone 10`, `11`, or `12` to run a single workflow.

## Run the graphical desktop

Run `make gui` and leave the terminal open. It prints a local **Solin desktop** link and opens it in your default browser on macOS and Linux desktops. The browser connects to the VM through noVNC, without a password. The terminal keeps the serial shell.

On Apple silicon, `make gui` uses macOS hardware virtualization with Solin's native QEMU build, an HVF-capable `qemu-system-aarch64` on your PATH, or UTM in `/Applications`. It opens the host-backed disk in `~/Solin-HVF` and serves the browser viewer through Docker. On first use it copies the existing `solin-data` disk if present. Shut down the source VM before that first launch.

For the same VNC refresh behavior as the Docker GUI, build Solin's native QEMU once. The launcher then prefers that build automatically on Apple silicon.

```sh
brew install python pkgconf ninja glib pixman jpeg-turbo libpng dtc libslirp
make build-hvf
make gui
```

After `make build-hvf`, run `make gui SOLIN_ACCEL=hvf SOLIN_HVF_DISPLAY=cocoa`
to open a native QEMU window on Apple silicon. The window shows the Solin
display directly, and macOS plays audio from the guest's dedicated PCM console.
The terminal still carries the serial shell.

Use `make gui SOLIN_ACCEL=tcg` to open the Docker GUI on the `solin-data` volume used by `make run`. The launcher also selects the Docker GUI for named volumes, shared films, forwarded SSH, peers, and Metal. Add `SOLIN_VOLUME="$HOME/Solin-HVF"` to a command to use the host-backed disk with the Docker GUI or a package installer.

The launcher assigns free localhost ports for the browser and raw VNC. For example, `make gui SOLIN_VOLUME=solin-gui-data SOLIN_VNC_PORT=5901` uses that disk and reserves 5901 for native VNC clients. Use the printed **Solin desktop** link in a browser. To choose a fixed browser port, add `SOLIN_WEB_PORT=6081`. Set `SOLIN_GUI_OPEN=0` to print the link without opening a browser.

![Solin desktop with notes.txt selected in Files and Hello from Solin visible in Editor](docs/desktop.png)

In **Files and Editor**, choose **New**, type `notes.txt`, and press Enter. Type `Hello from Solin` and choose **Save**. Click **Terminal** and type:

```text
solin# cat /notes.txt
Hello from Solin
```

Terminal starts `/bin/sh` on an 80×24 pseudoterminal. Drag an edge or corner to resize it. A running `htop` reads the new terminal size and redraws its process list. Files and Editor can also be resized while editing. Commands, pipes and foreground jobs use Solin’s normal process and file-descriptor APIs. Ctrl+C interrupts the graphical foreground job. The serial shell stays available. Click a window to focus it, drag its title bar to move it, and click its **x** to close it. The launch buttons raise an open window or start a fresh process. Terminal and Files and Editor have separate processes, so closing Terminal keeps an unsaved document in Editor.

To try stock ARM64 Linux applications, power off the VM and install them on the disk you use for graphics:

```sh
make install-htop install-xeyes install-xapps SOLIN_VOLUME=solin-gui-data
make gui SOLIN_VOLUME=solin-gui-data
```

Type `htop` in Terminal to see live processes. Use the arrow keys to select a row and press `q` to return to the shell.

![A resized graphical Terminal showing ten processes in htop](docs/desktop-htop.png)

The **Xeyes** launcher runs the unchanged Alpine `xeyes` 1.3.0 binary with `+shape`. Move the pointer across the desktop to see both eyes follow it. The Linux client connects to Solin’s native `/bin/xserver` through X11 over loopback TCP at `127.0.0.1:6000`. The same server provides windows, keyboard focus, a fixed bitmap font and core X11 drawing for `xmessage` and `xterm`. The browser on the host displays the guest framebuffer through noVNC.

![Solin Terminal displaying Hello from Solin with the Linux xeyes window looking toward the pointer](docs/desktop-apps.png)

Xlib may print a locale warning when starting these clients. Xeyes can also report a missing XInput extension. The client tracks the pointer using the core X11 query. To see its diagnostics in Terminal, type `xeyes +shape` there and close the window to return to the prompt.

Run stock ARM64 `xmessage` 1.0.7 from the Solin serial shell or graphical Terminal.

```sh
run /bin/xmessage -buttons Continue:7 -default Continue "Hello from Solin"
```

With the dialog focused, press Return. The shell reports exit status 7.

![Stock xmessage displaying Hello from Solin and a Continue button](docs/desktop-xmessage.png)

This command opens stock ARM64 `xterm` 399 with an interactive Dash shell.

```sh
xterm -fn fixed -e /bin/dash
```

Inside xterm, `cat /notes.txt` reads the same file you saved in Editor. Run `stty size`, drag a corner, then run it again to see the new rows and columns. Type `exit` to close the terminal. The xterm process opens `/dev/ptmx`, and its child shell uses the corresponding `/dev/pts/N` device. The graphical Linux shell finds the BusyBox `cat` and `stty` applets in `/usr/bin`. For individual installations, use `make install-xmessage` or `make install-xterm` with the same volume.

![Stock xterm running Dash, reading notes.txt and reporting its size before and after a drag](docs/desktop-xterm.png)

### Applications, clipboard and xedit

With the VM powered off, run `make install-xapps SOLIN_VOLUME=solin-gui-data`, then `make gui SOLIN_VOLUME=solin-gui-data`. On the desktop, click **Applications → Xterm**. At the Dash prompt, run `cat /notes.txt` to read the file created above. Hold Alt and press Tab to cycle through open windows. Release Alt to keep the selected window.

![Applications menu on a guest-built Solin desktop](docs/desktop-applications.png)

Applications reads `/etc/solin/apps/*.app` when you open the menu. Each file contains a display name, `native`, `x11`, or `x11-env`, an absolute executable path, and optionally one literal argument per additional line. Spaces inside a line stay in the same argument. The desktop supplies the local display to X11 clients. Use `x11-env` for programs that read `DISPLAY` from the environment, such as mpv. Only entries with an installed executable appear. The Xterm registration looks like this.

```text
Xterm
x11
/bin/xterm
-fn
fixed
-e
/bin/dash
```

In native Editor, drag across text or hold Shift while moving the caret. Ctrl+C copies the selection, Ctrl+X cuts it, and Ctrl+V pastes from CLIPBOARD. Selecting text also publishes it as PRIMARY. For example, select a line in Editor and middle-click in xterm to paste it at the prompt. Select output in xterm and middle-click in Editor to paste it back. Each selection holds up to 3 KiB of text in the running guest.

![Hello from Solin pasted from native Editor into the Dash prompt in xterm](docs/desktop-clipboard.png)

To edit a file with the stock ARM64 **xedit**, select a text file in **Files**, choose **Open With → Xedit**, edit the text and click **Save** inside xedit. After a cold boot, open the file in native Editor or read it with `cat`. xedit saves the previous contents alongside the file with a `~` suffix. `make install-xedit` installs xedit by itself. The installer verifies the executable from Void Linux’s `xedit-1.2.5_1.aarch64-musl` package and installs its Lisp files, X resources and the musl/X11 libraries it needs.

![Stock ARM64 xedit confirming that it saved the edited SolinFS file](docs/desktop-xedit.png)

The native desktop supports six simultaneous windows. The standard VirtIO GPU display is 640×480. Use `make gui SOLIN_RESOLUTION=1024x768` for the larger desktop. The default VM has 1.5 GiB of RAM. Files and Editor uses a US keyboard layout, printable ASCII glyphs and a 48 KiB limit per text file. Tab moves between controls, Enter activates the selected control, and Ctrl+S saves. Editor checks for changes on disk before overwriting a file.

### mpv

Install the ARM64 mpv player on a Solin disk. Use an absolute volume directory on
Apple silicon to run the hardware-accelerated GUI, or a Docker volume name for
the software-emulated GUI.

```sh
make install-mpv SOLIN_VOLUME="$HOME/Solin-MPV"
make install-file SOLIN_VOLUME="$HOME/Solin-MPV" NAME=/movies/clip.mp4 FILE=/path/to/clip.mp4
make gui SOLIN_VOLUME="$HOME/Solin-MPV"
```

Open **Files → movies**, select the clip, then choose **Open With → mpv**.
**Applications → mpv** opens the player without a file. You can also run
`mpv /movies/clip.mp4` from the guest Terminal. Move the pointer over the video
for playback controls, press Space to pause or resume, and use the arrow keys
to seek. Browser audio starts after the first click or keypress. The native
Cocoa window uses macOS audio output.

By default, mpv decodes video in the guest and displays it through X11. It
supports local media, including MP4 with H.264 and AAC, and uses the same
8 MiB per-file limit as the rest of SolinFS.

#### Play a movie from SFTP

Enable outbound IPv4 networking for HVF using a QEMU build with libslirp. If
your installed Solin QEMU predates networking, run `brew install libslirp` and
`make build-hvf`. Start the accelerated desktop with:

```sh
make gui SOLIN_ACCEL=hvf SOLIN_HVF_NETWORK=1 SOLIN_VOLUME="$HOME/Solin-MPV"
```

Install mpv and the SSH client on the same stopped disk. Files uses the
guest's `/home/dev/.ssh/id_ed25519` key and requires the server's verified host
key in `/home/dev/.ssh/known_hosts`, as in the SSH workstation setup above.
For a custom port, use `[host]:port` in `known_hosts`.

In **Files → … → Connect to Server**, enter a URL such as
`sftp://cinema@192.168.1.20/movies` or
`sftp://cinema@192.168.1.20:2222/movies`. Browse folders, select a movie,
and choose **Play**. Omitting the path opens the SSH account’s starting folder.
mpv requests byte ranges from the server when you seek.
A remote movie can exceed the local 8 MiB file limit.

For smoother HEVC playback above 1080p on Apple silicon, install FFmpeg and
`pkg-config` on the Mac and re-run `make install-mpv` on the stopped guest disk.
After `make build-hvf`, this command opens the native Cocoa window with host
decoding and a 640-pixel frame width limit.

```sh
make gui SOLIN_ACCEL=hvf SOLIN_HVF_DISPLAY=cocoa \
  SOLIN_HVF_NETWORK=1 SOLIN_HVF_VIDEO=1 SOLIN_HVF_VIDEO_WIDTH=640 \
  SOLIN_VOLUME="$HOME/Solin-MPV"
```

VideoToolbox decodes on the Mac and scales frames to fit within 640×480 for
this command. The default limit is 480×360. mpv keeps playback controls,
audio, subtitles and seeking in the guest. Add `SOLIN_CPUS=2` to use two
guest cores, or select `SOLIN_HVF_DISPLAY=vnc` for the browser viewer.
SFTP credentials stay in Solin. If host decoding is unavailable, mpv can use
its software decoder. Use `mpv --vd=hevc` in the guest to select software HEVC
decoding explicitly.

### Galculator

For the default hardware-accelerated desktop on Apple silicon, boot `make gui` once to prepare the disk and power it off. Then install the ARM64 GTK 3 build of Galculator and launch the desktop.

```sh
make install-galculator SOLIN_VOLUME="$HOME/Solin-HVF"
make gui
```

For the Docker GUI, use the same named volume for both commands, for example `SOLIN_VOLUME=solin-gui-data`.

Choose **Applications → Galculator**. Try `6 * 7` and press Return. The build verifies the upstream source archive and the installer installs the shared libraries, UI resources, and fonts. Galculator uses the default VM's Linux address window and Solin's X11 display. In GUI sessions, Solin defaults GTK 3 to image surfaces so widgets can draw locally before sending pixels to X11.

On the hardware-accelerated desktop, `make gui` selects 1024×768 when Galculator is installed. **Scientific Mode** fits at its native size, and the browser starts at 1:1. For the Docker GUI, select that resolution with `make gui SOLIN_RESOLUTION=1024x768`. You can still select 640×480 explicitly for the compact desktop.

To copy a different named Docker volume into a new host-backed disk, shut down its VM and choose an absolute path for the new disk.

```sh
make gui SOLIN_ACCEL=hvf SOLIN_VOLUME="$HOME/Solin-GUI" SOLIN_IMPORT_VOLUME=solin-gui-data
```

Later launches can use the same disk path with `SOLIN_IMPORT_VOLUME` omitted.

### Fonts and text size

In `make gui`, open **Applications** and choose **Compact** or **Large** under **Text size**. Open windows of **Files and Editor** and **Terminal** update immediately, along with the desktop controls. Solin saves the choice in `/etc/solin/desktop-text-size` and restores it on cold boot. X11 clients such as stock `xterm` use the X server’s own fonts.

Compact uses a 12-pixel DejaVu Sans Mono font for the Applications menu, task buttons, launchers and window titles. The welcome heading uses the 23-pixel font. [Compact navigation before and after the update](docs/desktop-compact-navigation.png)

Both halves below show the same `journal.txt` at 640×480. The left is release 29 and the right is release 31 in Compact mode. Look at the foot of the lowercase `l`, the mark in the zero, and the space between `r` and `n`. The two captures are joined at native resolution.

![Side-by-side Solin guest displays showing journal.txt with the original 5×7 letters and the new antialiased letters](docs/desktop-font-comparison.png)

The native apps draw bundled DejaVu Sans Mono glyphs rasterized separately for each size, with 16 levels of pixel coverage. Terminal uses a 6×11 cell in Compact and a 9×16 cell in Large. An 80×24 Terminal becomes 53×16 when you choose Large in the same window. Programs such as `htop` receive the new terminal dimensions and redraw in place. Unicode box-drawing and DEC line-drawing characters join across cell edges. [Stock htop after resizing](docs/desktop-font-terminal.png) · [Large Keep Both dialog at 640×480](docs/desktop-font-keep-both.png)

Run the visual checks with disposable disks. Each test accepts `--screenshots DIRECTORY`.

```sh
python3 tests/gui_font_editor.py
python3 tests/gui_font_terminal.py
python3 tests/gui_font_settings.py
```

The generated atlas is checked into the source tree so Solin can rebuild its desktop inside the VM. [Font atlas generator](tools/make-native-font.py) · [Font license](tools/native-font-license.txt)

### Rename, transfer, and recover files

**Rename an open draft.** In Files and Editor, click the **…** button beneath the file list and choose **New Folder** to create `Documents`. Open the folder, create `notes.txt`, type a line and save it. Type a second line, leave the caret in that line, and press **F2**. Enter `journal.txt`. The open document takes the new name and keeps its unsaved text and caret. Press **Ctrl+S** to save both lines. After a cold boot, Editor reopens `/Documents/journal.txt`. With the file list focused, F2 renames the selected file or folder. An existing name leaves both entries intact. An editor in another window keeps its original path. Use F2 in the window holding the draft if you want its unsaved text to follow the rename.

![Editor showing journal.txt with a saved first line and a second line still marked as unsaved](docs/desktop-file-rename.png)

**Transfer between windows.** Choose **… → New Window** or press **Ctrl+N**. Each Files window remembers its own folder. On the default 640×480 desktop, use **Alt+Tab** to switch between overlapping windows. Select `/movies/demo.mpg` in one window and press **Ctrl+C**. In the other, open `/Documents`, focus the file list, and press **Ctrl+V**. Select the copy and press Enter to play it. **Ctrl+X** followed by **Ctrl+V** moves a file or folder. Dragging a row onto the other window’s Files pane also moves it. Drop on a folder row to move the item into that folder. If the destination name exists, choose **Cancel** or **Keep Both**. For the movie, Keep Both creates `demo (copy).mpg`.

![Two Files windows with the destination asking whether to keep both copies of demo.mpg](docs/desktop-file-transfer.png)

**Recover from Trash.** Select a file or folder and choose **… → Move to Trash**. Open **… → Trash**, select the item, and choose **Restore**. Solin keeps its contents and original path on the same disk across a power loss. If another item has since taken its name, Restore puts the recovered item beside it, for example `journal (restored).txt`. If its parent folder is missing, recreate the parent and try Restore again. **Empty Trash** asks for confirmation before permanently removing the contents of Trash. Enter defaults to **Cancel**. If a power cut interrupts an empty operation, confirm **Empty Trash** again to finish it.

![Trash showing the archive folder after a hard power-off and cold boot](docs/desktop-trash.png)

Run the three desktop checks on disposable factory and guest-built disks. Add `--screenshots DIRECTORY` to any of them to save the guest display at each checkpoint.

```sh
python3 tests/gui_file_actions.py
python3 tests/gui_file_transfer.py
python3 tests/gui_trash.py
```

### Multitasking and saved workspaces

The taskbar at the top has one button per open window. Click a button to bring that window forward. Click the active button or its title-bar minus sign to minimize it. Alt+Tab cycles through open windows and brings back a minimized window. The square title-bar button maximizes a resizable window below the desktop toolbar. Click it again to restore the previous size and position.

To reproduce the four-app screenshot, run `make install-htop install-xmessage` on your GUI volume, then `make gui`. Leave a draft open in Files and Editor. Open Terminal and run `htop`, then launch Xmessage and Movie Player from Applications. Click Terminal in the taskbar to return to the same `htop` process.

![Movie Player playing as the fourth app, with htop, Xmessage, and an unsaved Editor draft behind it](docs/desktop-fourth-app.png)

![Six apps in the taskbar, with Xeyes in front of an unsaved Editor draft](docs/desktop-six-windows.png)

Solin saves window order, focus, geometry, and minimized and maximized states as the workspace changes. After a cold boot, Files and Editor reopens the last saved document from disk and Terminal starts a fresh shell. Open apps launched from supported Applications entries reopen using their registered commands. Movies opened directly from Files restart at the beginning of the selected local MPEG or MP4. Solin skips missing files, removed entries, and entries whose command has changed. When the display size changes, Solin moves restored title bars within reach. Workspace metadata lives in `/etc/solin/desktop-session`. Each Files window saves its folder in `/etc/solin/files-window-N`, where `N` is the window’s slot. The primary Editor keeps its saved document path in `/etc/solin/editor-document`.

![Cold-booted 1024×768 desktop with notes.txt open and a fresh Terminal at its saved position](docs/desktop-restored-session.png)

These commands run the window, taskbar, and cold-boot checks on disposable factory and guest-built disks.

```sh
python3 tests/gui_multitasking.py
python3 tests/gui_taskbar.py
python3 tests/gui_session.py --registered --movies
```

The movie test generates a local MP4 with FFmpeg. On both builds, the six-window test reclaimed 7,452 KiB after each of two open/close cycles. Maximizing Terminal increased the visible `htop` process rows from five to nine. Restoring it brought the same process back to five rows.

Add `--multitasking` to the Breakout browser benchmark below to play for a minute with a live `htop`, an unsaved Editor draft, and Movie Player open. On the 120 Hz Retina display, Chrome showed 115.38 distinct gameplay frames per second on factory Solin and 116.15 on guest-built Solin, averaged over 61 seconds. On the 60 Hz LG, the final runs averaged 59.54 and 59.67 FPS. Earlier runs of the same builds averaged 59.00 and 59.15, below the 59.5 FPS threshold.

### Draw a triangle on the Mac GPU

On an Apple silicon Mac with Docker Desktop, Python 3 and the Swift compiler installed, run:

```sh
make gui SOLIN_GPU=metal
```

Open **Applications → Triangle**. The Solin app rotates three colored vertices and sends their positions over a private VM connection to a native macOS Metal renderer. The GPU rasterizes each triangle into a 96×96 texture. Solin reads the pixels back and displays them at 2× size in a regular desktop window. Press Esc to close it. Triangle uses the original private TCP connection to the renderer.

![The triangle rotating in a Solin window on the Mac GPU](docs/desktop-metal-triangle.gif)

The host renderer prints its Metal device name and IORegistry identity. For a trace of completed frames, set `SOLIN_GPU_LOG=/tmp/solin-metal.jsonl` on the same make command. To rebuild the guest and match visible frames against the GPU readback on both builds, run:

```sh
python3 tests/gui_triangle.py --screenshots /tmp/solin-triangle
```

### Metal textures and desktop composition

```sh
make gui SOLIN_GPU=metal SOLIN_RESOLUTION=1024x768
```

Open **Applications → Checkerboard**. The app uploads a 64×64 texture once. The arrow keys move the image and the minus and plus keys change its size. Run `checker --bench` at the Solin shell to time drawing and reading back 320×240, 640×480 and 1024×768 frames. `checker --bench-tcp` runs the same workload over the triangle demo's TCP connection. Each size gets a warm-up and five timed draws.

![Checkerboard after moving and scaling the texture in guest-built Solin](docs/desktop-metal-checkerboard.png)

On an Apple M5 Max, the guest measured these median round trips with frame tracing enabled. Each draw returns the entire frame to Solin. Host load affects the timings.

| Frame size | Factory, shared memory | Guest-built, shared memory | Factory, TCP | Guest-built, TCP |
| --- | ---: | ---: | ---: | ---: |
| 320×240 | 6 ms | 6 ms | 408 ms | 243 ms |
| 640×480 | 15 ms | 15 ms | 1,180 ms | 662 ms |
| 1024×768 | 35 ms | 38 ms | 2,957 ms | 919 ms |

Guest applications can include `/user/graphics.h` to upload packed RGB or planar YUV420 textures, update a rectangle, and draw layers with position, size and opacity. Texture IDs belong to the session returned by `graphics_open()`. The draw returns BGRA pixels that an app can present in its window. The [Checkerboard source](user/checker.c) shows the complete draw and cleanup sequence.

In Metal mode the desktop keeps window contents in GPU textures. It updates changed regions and reuses the textures when windows move in front of one another. Each application has its own graphics session. The container transfers commands and pixels between the Mac and privileged byte buffers in the VM's RAM. Solin presents the result on its VirtIO GPU display, so the browser and raw VNC clients see the same desktop. With `SOLIN_GPU=off`, the guest draws the desktop on the CPU.

![A resized Terminal running htop in front of Movie Player at 1024×768](docs/desktop-metal-compositor.png)

Run the graphics acceptance suites on an Apple silicon Mac. The movie tests also use FFmpeg, Playwright and Chromium or Google Chrome. The browser captures audio on a silent output.

```sh
python3 tests/gui_texture.py --screenshots /tmp/solin-textures
python3 tests/gui_movie_gpu.py --screenshots /tmp/solin-movie-gpu
python3 tests/gui_compositor.py --screenshots /tmp/solin-compositor
```

In the original Metal readback benchmark on an Apple M5 Max, the ten-second windowed MPEG showed all 250 frames on factory. Movie Player used 820 ms of guest CPU with software rendering and 810 ms with Metal. The guest-built player used 2,390 ms for 250 frames in software and 2,010 ms for 248 frames with Metal. These are Movie Player process times. They exclude the desktop, host renderer and browser. The browser test holds PCM delivery for 300 ms during fullscreen playback and checks all ten rendered audio cues. At 1024×768 the compositor test drags Terminal away from a playing movie, checks that the exposed pixels keep changing, then resizes a live `htop` session from 24 to 30 rows.

### Play Breakout

Run `make gui SOLIN_GPU=metal` on an Apple silicon Mac or `make gui` for software rendering. Open **Applications → Breakout**. Use **Left** and **Right** to move the paddle, **Space** to launch the ball, **P** to pause or resume, **R** to restart, and **Esc** to close. Each brick scores ten points. Switching to Terminal pauses a live game and releases the paddle keys.

![Breakout after a paddle return with one brick cleared and three balls left](docs/desktop-breakout.png)

Breakout advances collisions every 12 ms and interpolates the ball and paddle between those positions. During play it can publish up to 120 different poses per second. It repaints the pixels exposed by moving sprites and sleeps when the board is still. The GUI build of QEMU wakes its VNC encoder when the guest publishes damage.

The browser keeps up to three complete guest frames and displays one per refresh. When the game runs faster than the monitor, the viewer discards the oldest queued frame. This smooths out short gaps in VNC delivery at the cost of some input latency. The queue drains when the desktop stops changing.

To measure the game on your own display, run these commands with Playwright and Chromium or Google Chrome installed. Each opens the normal `make gui` viewer on a disposable disk. Keep the browser in front for the full minute. On a multi-monitor Mac, add `--window-position X,Y` to choose the display.

```sh
python3 tests/gui_breakout_fps.py --headed --build factory
python3 tests/gui_breakout_fps.py --headed --build guest-built
```

The test steers the paddle through noVNC and reads the visible canvas once per browser animation frame. A frame counts when the guest frame number advances and the ball, paddle, or bricks visibly change. The report includes the slowest second, frame intervals, key-to-paddle latency, and score. The guest-built test compiles and boots the kernel and user programs inside Solin and checks their installed hashes before playing.

On Apple silicon, add `--accel hvf` to measure the native QEMU build.

On an Apple M5 Max, foreground Chrome showed the following results with the default 640×480 software-rendered desktop. Each run lasted 61 seconds and included at least 60 seconds of active play. The average includes time spent relaunching the ball.

| Display | Solin build | Distinct visible frames | Average FPS | Frames in slowest second | Median key-to-paddle |
| --- | --- | ---: | ---: | ---: | ---: |
| 60 Hz LG | Factory | 3,639 | 59.64 | 50 | 46.9 ms |
| 60 Hz LG | Guest-built | 3,634 | 59.56 | 50 | 47.1 ms |
| 120 Hz Retina | Factory | 7,206 | 118.10 | 91 | 28.3 ms |
| 120 Hz Retina | Guest-built | 7,187 | 117.79 | 92 | 29.6 ms |

The test uses 59.5 visible FPS as the pass threshold for a nominal 60 Hz display. An earlier factory run on the LG averaged 59.39 FPS and missed that threshold. The original factory image averaged 32.58 FPS in the headless Chrome baseline.

### Present complete frames

On the 1024×768 desktop, run `checker --animate` from the serial shell and drag Terminal across the checkerboard. Each of the fourteen bands carries the frame number. Solin collects each window's writes until the app commits, then the desktop composes a stable image and publishes the damaged rectangle in one VirtIO transfer and flush.

On release 25, the same drag produced mixed frame numbers in 8 of 128 software captures and 32 of 65 Metal captures. The fixed desktop produced zero mixed frames in 396 VNC captures across factory and guest-built Solin on both backends. All four runs met the 180 guest submission deadlines, spaced 33 ms apart. VNC skipped some intermediate frames.

![Terminal being dragged across a 1024×768 checkerboard with the same frame number in all fourteen bands](docs/desktop-numbered-checker.png)

In Metal mode, Breakout and the windowed Movie Player publish GPU textures to the desktop. The compositor samples the published texture alongside the other windows and reads back the final damaged rectangle for VNC. To measure the older movie path on the same build, use `make gui SOLIN_GPU=metal SOLIN_GPU_WINDOWS=off`. This still uses Metal for the desktop. The [Movie Player capture](docs/desktop-gpu-window.png) shows Terminal covering part of a paused GPU-backed window.

In a factory-build comparison on an Apple M5 Max, both runs displayed all 250 frames of the same ten-second movie. The final readback supplies the updated desktop pixels to VNC. Frame drops and timing depend on host load.

| Window transport | Frames shown | First picture | Movie pixel readback | Desktop uploads | Final desktop readback |
| --- | ---: | ---: | ---: | ---: | ---: |
| Metal with app readback | 250 / 250 | 337 ms | 76.80 MB | 88.84 MB | 89.78 MB |
| Shared Metal texture | 250 / 250 | 336 ms | 0 B | 3.44 MB | 88.84 MB |

Run these acceptance tests on an Apple silicon Mac. They create disposable disks, build the kernel and GUI programs inside Solin for the guest-built cases, and save screenshots and traces when given an output directory.

```sh
python3 tests/gui_present.py --screenshots /tmp/solin-present
python3 tests/gui_gpu_windows.py --output /tmp/solin-gpu-windows
python3 tests/gui_breakout.py --screenshots /tmp/solin-breakout
```

### Play a movie

Run `make gui SOLIN_ACCEL=tcg` to use the movie player's browser audio. In **Files**, open **movies**, select **demo.mpg**, then choose **Open**. The ten-second clip has a moving landscape, a frame counter and a flash with a short tone every second. Click **Pause**, press Space to resume, and choose **Replay** when the clip ends. Press **F** to enter fullscreen. **Esc** restores the window, and **Esc** in the window closes the player. The movie keeps its aspect ratio and playhead during the transition. **Applications → Movie Player** opens the same clip.

![Movie Player showing the demo landscape opened from Files](docs/desktop-movie.png)

The native ARM64 player reads MPEG-1 video up to 352×288 and MP2 audio from SolinFS. Solin decodes MPEG in the guest. With Metal enabled, the Mac GPU converts the YUV planes to RGB and scales the video. Solin sends 48 kHz stereo PCM through a dedicated VirtIO console to the browser. Click inside the desktop to enable sound. A raw VNC client receives the picture only. Audio blocks carry guest presentation timestamps so a delayed block can be trimmed. Browser frame timing depends on VNC refresh and host load. The MPEG decoder is PL_MPEG, revision `c871f2be022ece7ef4f64230b4fb8e1fb9eb6023`. The [vendored source and MIT license](user/movie_pl_mpeg.h) are included with the guest sources.

To play a longer H.264/AAC MP4 from the host, power off the VM and run:

```sh
make gui SOLIN_FILM="/path/to/movie.mp4"
```

Open **Applications → Play Shared Film**. Click the timeline to seek or press Left or Right to move five seconds. The launcher installs an optional static ARM64 Linux decoder on the selected Solin volume. The guest reads the chosen host file over a private HTTP connection with byte ranges, so the file can exceed SolinFS’s per-file limit. FFmpeg 7.1.3 decodes the film **inside Solin** and supplies timestamped frames and PCM to the native player. The window fits the video inside a 320×240 area. In fullscreen, Metal can scale the RGB frames produced by the guest FFmpeg decoder. The hour-long test film is 160×90 at 12 fps. A short local MP4 can also be opened from Files after installing the helper with `make install-film`. To export the helper and its corresponding source and build recipe, run:

```sh
docker build --platform linux/arm64 -f tools/linux-film.Dockerfile --output type=local,dest=./film-assets .
```

![Guest-built Solin playing the shared MP4 near the one-hour mark](docs/desktop-film.png)

![Solin displaying a 16:9 MP4 scaled by Metal inside a 640×480 fullscreen window](docs/desktop-metal-widescreen.png)

The VNC acceptance suites create disposable factory and guest-built disks.

```sh
python3 tests/gui.py --screenshots /tmp/solin-gui
python3 tests/gui_apps.py --screenshots /tmp/solin-gui
python3 tests/gui_xapps.py --screenshots /tmp/solin-gui
python3 tests/gui_desktop_apps.py --screenshots /tmp/solin-gui
```

The suites check rendered text, keyboard and pointer input, saved file contents, window cleanup and the identity of the Linux binaries. The guest-built runs compile the kernel and userland inside Solin, activate the matched release and replace the eight optional GUI programs (`desktop`, `editor`, `terminal`, `xserver`, `movie`, `triangle`, `checker`, and `breakout`) and the network setup tool (`netup`) with their staged executables from `/ubuild/bin`.

For movie acceptance, the ten-second clip ships on every new disk. Generate the one-hour fixture once on the host with FFmpeg (including libx264). The browser tests use Python Playwright and Chromium or Google Chrome. They render the guest audio to a silent output and measure its samples without using your speakers. The long-play test watches the complete film and counts the audio cues over about an hour per build.

```sh
python3 tests/gui_movie.py --screenshots /tmp/solin-gui
python3 tests/gui_movie_audio.py --headed --stall-audio
sh tools/make-film-fixture.sh /tmp/solin-hour.mp4
python3 tests/gui_film.py /tmp/solin-hour.mp4 --full-scan --screenshots /tmp/solin-gui
python3 tests/gui_film_longplay.py /tmp/solin-hour.mp4 factory
python3 tests/gui_film_longplay.py /tmp/solin-hour.mp4 guest-built
```

In the uninterrupted one-hour run, the factory player presented 43,075 of 43,200 frames and the guest-built player presented 43,015. The silent browser recorded 718 of 720 scheduled audio cues on the factory build and all 720 on the guest-built system. The separate full decode produced all 43,200 video frames and 172,800,000 stereo PCM sample frames on each build, with 15.0 MiB peak sampled decoder RSS.

## Connect two Solin VMs

Run `make peer-a` in one host terminal and `make peer-b` in another. Each VM has its own persistent disk. Their VirtIO Ethernet cards share a private QEMU link over a Unix socket. Both containers run with Docker networking disabled. The ordinary `make run` boots without a network card.

Once both prompts appear, try these commands in order.

| Step | Peer A | Peer B |
| --- | --- | --- |
| 1. Send an Ethernet frame | `ether send` | `ether receive` prints `hello from Solin` |
| 2. Configure IPv4 | `ifconfig 10.0.0.1 255.255.255.0` | `ifconfig 10.0.0.2 255.255.255.0` |
| 3. Check connectivity | `ping 10.0.0.2` | `ping 10.0.0.1` |
| 4. Compile the UDP tools inside each guest | `cc --user /user/udp-send.c -o /client` | `cc --user /user/udp-echo.c -o /server` |
| 5. Start the echo server | | `/server 9000 > /echo.log &` |
| 6. Send a datagram and check its reply | `/client 10.0.0.2 9000 'hello from Solin'` prints `UDP echo matched.` | |

The same tools ship in `/bin` as `udp-send` and `udp-echo`. `build-userland` also rebuilds the network commands in `/ubuild/bin`. These optional commands are shared across kernel and core-userland trials. For binary data use `udp-send 10.0.0.2 9000 -f FILE`. It waits for the echo and compares the sender, length, and contents. Use Ctrl-C to interrupt a foreground client waiting for a reply. To stop the background server, pass its printed PID to `kill`.

`netstat` shows the MAC address and Ethernet counters. `ifconfig` shows the current IPv4 settings. It accepts an optional on-link gateway, and `ifconfig down` clears the settings. To restore addresses after reboot, save them in `/etc/network.conf`. Solin resolves neighbors with ARP. `ping HOST [TIMEOUT_MS]` sends one ICMP echo request with a timeout of 1–5,000 ms.

Guest programs can include `<api.h>` and use `socket`, `bind`, `sendto`, `recvfrom`, and `fd_close`. Solin supports IPv4 unicast UDP payloads of 0–1,472 bytes on this link. Address and port fields in `struct solin_sockaddr_in` use host byte order. A receive consumes one datagram, truncates it to the supplied buffer, and sleeps if the bound socket has no queued data. Each socket can queue four datagrams. `recvfrom_timeout` takes a timeout in milliseconds and returns `SOLIN_NET_TIMED_OUT` on expiry. A zero timeout polls once. The DHCP client uses a dedicated UDP socket mode for client port 68 and server port 67 so it can broadcast before it has an address.

### Save network settings

To keep the direct two-VM link configured after a cold boot, run this once on peer A. On peer B, use `10.0.0.2` in the same command.

```text
solin# write /etc/network.conf static 10.0.0.1 255.255.255.0
solin# netup
```

The format is one line, `static ADDRESS NETMASK [GATEWAY [DNS]]` or `dhcp`. Use `0.0.0.0` for the gateway on a local subnet if you want to supply just a DNS server. Init runs `netup` before starting the shell. Static settings apply immediately. DHCP acquisition runs in the background. A missing NIC, missing file, or malformed setting still allows the shell to start.

### Use DHCP and fetch by hostname

For a LAN with DHCP and DNS, start `make lan` in one host terminal and leave it running. In two other terminals run `make lan-a` and `make lan-b`. The LAN helper runs dnsmasq and a Linux bridge inside a private Docker network namespace. The helper uses `NET_ADMIN` and all three containers use `/dev/net/tun` for the emulator links. The guests have separate persistent disks. The helper serves the local `solin.test` zone.

On **both** Solin guests, save the DHCP mode once. It also applies on subsequent boots.

```text
solin# write /etc/network.conf dhcp
solin# netup
solin# ifconfig
```

Peer A receives `10.0.0.11`, peer B receives `10.0.0.2`, and the helper advertises `10.0.0.254` as gateway and DNS server. Once peer B has an address, start its file server.

```text
solin# mkdir /site
solin# write /site/demo.c int main(void) { return 7; }
solin# httpd 8080 /site > /http.log &
```

On peer A, look up the name and run the downloaded source.

```text
solin# lookup files.solin.test
10.0.0.2
solin# ping files.solin.test
Reply from 10.0.0.2
solin# fetch http://files.solin.test:8080/demo.c /demo.c
solin# cc --user /demo.c -o /demo
solin# run /demo
Program exited with status 7
```

The DHCP client renews its lease, tries broadcast rebinding if its server stops answering, and clears the address, routes, and resolver settings on expiry. It keeps looking for a new lease. To switch to a static address, save the static line and run `netup` again. The active DNS server is recorded as `nameserver ADDRESS` in `/etc/resolv.conf`. The resolver queries one server for an IPv4 A record over UDP with a two-second reply timeout. It handles compressed answers and CNAMEs within the reply. A missing name and an unanswered query produce distinct errors. Numeric addresses bypass DNS.

### Send a TCP stream and fetch a file

With the same two guests and IPv4 addresses, start a TCP echo listener on peer B.

```text
solin# tcp-echo 9000 > /tcp.log &
```

On peer A, send a line. The client verifies every echoed byte and waits for the server to close the connection.

```text
solin# tcp-send 10.0.0.2 9000 'hello from Solin'
TCP echo matched.
```

To share a file, run these commands on peer B. Solin's `write` command preserves the C source after the filename verbatim.

```text
solin# mkdir /site
solin# write /site/demo.c int main(void) { return 7; }
solin# httpd 8080 /site > /http.log &
```

Then download, compile and run it on peer A.

```text
solin# fetch http://10.0.0.2:8080/demo.c /demo.c
solin# cc --user /demo.c -o /demo
solin# run /demo
```

The example program exits with status 7. The HTTP server serves regular files under the selected directory, handles one request at a time, and sends a content length. `fetch` accepts DNS hostnames and numeric IPv4 addresses and defaults to port 80. Use `fetch --max-size BYTES URL OUTPUT` to reject a response whose declared body exceeds a size limit. It replaces the output file with a single rename after receiving a complete successful response. If the client is killed mid-transfer, its hidden `.fetch-XX` staging directory can remain beside the destination. Subsequent downloads skip occupied names.

In C, create a stream descriptor with `socket(SOLIN_AF_INET, SOLIN_SOCK_STREAM, SOLIN_IPPROTO_TCP)`. A server uses `bind`, `listen`, then `accept` to obtain a separate descriptor for each connection. A client uses `connect`. Both sides loop over `fd_read` and `fd_write` to handle partial transfers. After an orderly peer close, a reader drains buffered data and then receives zero. TCP checksums each segment, retransmits unacknowledged bytes, and honors the receiver's advertised window. Network connections can keep several segments in flight within a bounded transmit buffer. Loopback connections can transfer bytes directly through kernel buffers. A connection attempt or an unacknowledged transmission times out after 12 seconds without progress. An idle reader blocks until data, EOF, or a connection error arrives.

### Start a packaged web service at boot

In this example peer B is the server at `10.0.0.2`, and peer A is the client at `10.0.0.1`. Save those addresses on their respective disks as described above. On the server, build the sample package and select it for boot.

```text
solin# pkg build /user/greet-web.manifest /greet-web.spkg
solin# pkg install /greet-web.spkg
solin# svc enable greet-web
solin# poweroff
```

Start the server again with `make peer-b`. Leave its console untouched. On peer A, fetch the file.

```text
solin# fetch http://10.0.0.2:8080/message.txt /received
solin# cat /received
Hello from Solin
```

The package supplies the server executable, the 16-byte message, and `/share/services/greet-web.svc`. The definition launches the executable directly with whitespace-separated arguments.

```text
exec /bin/greet-httpd 8080 /share/greet-web
restart on-failure
health 8080 /health Hello from Solin
```

Version 1.1 of the sample also serves `/visit` and `/health`. Each visit saves the next counter value to `/var/lib/greet-web/visits` before sending its response. From the peer, run `fetch http://10.0.0.2:8080/visit /received` and `cat /received` twice to see `Hello from Solin #1` and `Hello from Solin #2`. Cold-boot the server from the same disk and the next visit returns `Hello from Solin #3`. Checking `/health` leaves the counter unchanged. An existing installation of the earlier sample can upgrade by building and installing the current manifest and running `svc restart greet-web`.

Installing a service leaves its boot selection up to the operator. `svc enable NAME` creates a persistent marker under `/etc/services`. `svc disable NAME` removes it. To change the running service immediately, use `svc start NAME`, `svc stop NAME`, or `svc restart NAME`. Stop also cleans up processes the service launched. Use `svc list` to see installed definitions, `svc status NAME` for the state and PID, and `svc log NAME` for the last 4 KiB of output, errors, and supervisor events from this boot.

With `restart on-failure`, the supervisor retries after 0.5, 1, and 2 seconds. A fourth consecutive failure leaves the service in the failed state until an explicit start or restart. A run lasting at least ten seconds resets the failure count. The default policy is `restart never`.

## Shell tools

Type `help` at the `solin#` prompt for shell commands. For an external command such as `cat`, the shell searches `/bin` and passes the command name and arguments to the program. A path containing `/` runs directly. Use `run PATH [ARGS]` for lookup in the current directory and to display a nonzero exit status.

| Command | Behavior |
| --- | --- |
| `ls [-l] [PATH]` | Lists the current directory by default, or the children of a directory. A trailing `/` marks a directory. Use `-l` for type and modification time in Unix seconds (zero for older entries without timestamps). |
| `cat [PATH ...]` | Copies files or standard input to standard output. A dash reads standard input. |
| `echo TEXT` | Writes the arguments and a newline to standard output. |
| `mkdir PATH` | Creates a directory inside an existing parent. |
| `mv SOURCE DESTINATION` | Renames a file or directory to an exact path. Replacing a file publishes the change atomically. |
| `fsck` | Checks the mounted filesystem and reports the number of allocated 4 KiB blocks. |
| `rm PATH` | Removes a file or an empty directory. |
| `touch PATH` | Creates an empty file or updates an existing entry's modification time while preserving its contents. |
| `ps` | Shows the PIDs, states, and names of the shell and live user programs. |
| `kill PID` | Stops a user process by its PID. |
| `uname` | Prints the OS name and CPU architecture. |
| `free` | Reports configured guest RAM, reserved RAM, and unassigned RAM in KiB. Reservations include the boot area, kernel, and process memory pool. |
| `uptime` | Prints whole seconds since boot. |
| `poweroff` | Shuts down the VM. |
| `reboot` | Restarts the VM with the same disk. |
| `cc --user INPUT.c -o PROGRAM` | Compiles a C program and links Solin's startup code, syscall wrappers, and memory routines. |
| `pkg` | Builds and inspects packages, installs a local archive or resolves exact dependencies from a repository, refreshes signed indexes, and lists or removes installed packages. |
| `svc` | Lists services, selects them for boot, starts, stops or restarts them, shows their state and recent output, and backs up, verifies or restores service data. |
| `build-userland` | Builds the shell and utilities into `/ubuild/bin` and reuses up-to-date objects and programs. |
| `release-install KERNEL.elf BIN-DIRECTORY` | Stages a kernel and the required user programs for a matched trial boot. |
| `as INPUT.S -o OUTPUT.o` | Assembles a source file into an AArch64 ELF relocatable object. |
| `build-kernel [OUTPUT.elf]` | Rebuilds the kernel from source. The default output is `/kbuild/solin.elf`. |
| `kernel-install PATH` | Copies a kernel ELF from the filesystem into the inactive boot slot for a trial on the next boot. |
| `cd [PATH]`, `pwd` | Changes or prints this shell's working directory. A leading slash selects an absolute path. |
| `grep [-nv] PATTERN [FILE]` | Prints lines containing a literal string. Use `-n` for line numbers or `-v` for nonmatching lines. |
| `wc [-lwc] [FILE]` | Counts newline characters, words, and bytes from a file or standard input. |
| `sh SCRIPT`, `sh -c 'COMMAND'` | Runs a script or command in a child shell with its own working directory. |
| `exit [STATUS]` | Exits this shell. At the boot prompt, init starts a fresh shell. |

Bare `write PATH TEXT` saves the remainder of the line verbatim, including quotes and punctuation. This lets you type small snippets of source. Use `echo` with redirection to create a line of text with a trailing newline.

## Pipes and scripts

```text
solin# mkdir work
solin# cd work
solin# echo "Solin boots" > notes
solin# echo "test passed" >> notes
solin# echo "Solin runs" >> notes
solin# cat notes | grep Solin | wc -l > count
solin# cat count
2
```

`<` reads from a file, `>` creates or truncates one, and `>>` appends. Single or double quotes group arguments and protect shell operators. Each pipeline stage runs concurrently. A writer waits when its 4 KiB pipe fills and resumes when the reader makes space. Readers see end-of-file when the last write end closes.

Save the pipeline in a script and run it again from the same directory.

```text
solin# echo 'cat notes | grep Solin | wc -l > count' > report.sh
solin# sh report.sh
solin# cat count
2
```

## Run a user program

A new disk comes with a file called `hello`. Use `ls` to see it and `run NAME` to launch it. Solin reads the executable from its VirtIO disk each time you run it.

```text
solin# run hello
Hello from user mode!
solin#
```

With the VM powered off, install the included sample under the name `greet` from the host terminal.

```sh
make install NAME=greet
make run
```

At the Solin prompt, enter `run greet`. It prints `Hello from user mode!`.

Omit `PROGRAM` to install the sample. To install your own compiled program, set `PROGRAM` to the path of a native Solin or supported Linux ARM64 executable on your host and `NAME` to the filename you want in Solin. If the file is missing or unreadable, `make install` reports its path and stops before starting Docker.

To modify the sample, edit [user/hello.c](user/hello.c) and run `make install NAME=greet` followed by `make run`. The installer can replace an existing executable. It reports a name conflict if the name belongs to a text file. In Solin, `rm NAME` deletes either kind of file and `write NAME TEXT` replaces its contents with text. Deleting the sample persists across boots.

Native programs use the [Solin startup code](user/start.S) and [linker script](user/link.ld.S). The executable size limit is 512 KiB. A native process has its own page tables, up to 256 KiB of read-only executable code, up to 256 KiB of writable data/BSS, a 64 KiB stack, and a 1 MiB heap. Existing one-segment Solin executables still run. The kernel checks the file checksum, segment bounds, and entry point before entering ARM64 user mode (EL0).

`/bin/cat` and `/bin/ls` are executables that use the file and directory system calls. Replace `/bin/cat` with another Solin program and the next `cat` command runs that file. Native programs can use the calls declared in [user/api.h](user/api.h).

Each process has 16 descriptor slots. Standard input, output, and error use slots 0, 1, and 2. `fd_open`, `fd_read`, `fd_write`, and `fd_close` support incremental I/O. Reads return zero at EOF. Check the returned byte count when writing to a pipe. `fd_pipe` creates a read/write pair, and `process_spawn` maps selected descriptors to the child's standard streams. Inherited file descriptors share an offset. An open file remains accessible after another program removes its name.

### Run a static ARM64 Linux executable

Solin can run a freestanding Linux AArch64 executable directly from its filesystem. Build the sample with GNU binutils on ARM64 Linux and run it there first.

```sh
as -o linux-hello.o tests/linux_hello.S
ld -static -o linux-hello linux-hello.o
./linux-hello
echo "$?"
sha256sum linux-hello
```

Linux prints `Hello from Linux` and returns status `7`. With the VM powered off, point the host installer at that same file.

```sh
make install NAME=linux-hello PROGRAM=./linux-hello
make run
```

```text
solin# run linux-hello
Hello from Linux
Program exited with status 7
solin# pkg digest /linux-hello
```

The digest should match the Linux result. The shell can also redirect the program's output to a file or pipe it into a native Solin command, for example `./linux-hello | cat`.

### Run a dynamically linked Linux program and BusyBox

Solin can also start a little-endian ARM64 Linux executable that names a musl interpreter. The kernel reads the executable and interpreter from SolinFS, maps both into the process, builds the Linux startup stack, and enters the interpreter. Musl opens the program's shared libraries and resolves their symbols. Replacing a library takes effect on the next launch.

To try the same binaries used in the tests, build the fixtures on the host. This exports a Linux-compiled executable, two libraries with the same `libgreet.so` name, and the original ARM64 BusyBox and musl loader from a pinned Alpine image. These files are optional additions to a Solin disk.

```sh
docker build --platform linux/arm64 -f tests/linux_dynamic.Dockerfile \
  --output type=local,dest=/tmp/solin-linux tests
```

On a fresh Solin disk, run `mkdir /lib` at the Solin prompt, then `poweroff`. Import the files from the host into the same volume.

```sh
make install-file NAME=/lib/ld-musl-aarch64.so.1 FILE=/tmp/solin-linux/ld-musl-aarch64.so.1
make install-file NAME=/lib/libgreet.so FILE=/tmp/solin-linux/libgreet1.so
make install-file NAME=/lib/next.so FILE=/tmp/solin-linux/libgreet2.so
make install NAME=/bin/dhello PROGRAM=/tmp/solin-linux/dhello
make install NAME=/bin/busybox PROGRAM=/tmp/solin-linux/busybox
make run
```

```text
solin# run /bin/dhello
Hello from libgreet v1
Program exited with status 7
solin# mv /lib/next.so /lib/libgreet.so
solin# run /bin/dhello
Hello from libgreet v2
Program exited with status 7
solin# echo hello > /message
solin# busybox cat /message
hello
solin# busybox sh -c '/bin/busybox cat /message | /bin/busybox wc -c'
6
```

`busybox ls -1 --color=never /lib` lists the installed loader and library. Both the replacement and the executables survive a cold boot.

**Compatibility limits.** The default VM has 1.5 GiB of RAM and gives each Linux process a 124 MiB address window. Builds with 1024–1535 MiB use an 88 MiB address window. Builds with 768–1023 MiB use a 64 MiB address window. Builds with 384–767 MiB use a 32 MiB address window. Smaller builds use an 8 MiB window and need at least 114 MiB of RAM. Use the default build for the distribution applications below. The kernel supports fixed-address executables at the GNU and LLD layouts, position-independent executables with an interpreter, private file and anonymous mappings, a 512 KiB guarded Linux stack, thread-local storage for musl pthreads, and ARM64 floating-point and vector registers. It translates file descriptors, directory reads, pipes, fork-style `clone`, the shared-memory vfork used by musl's `posix_spawn`, executable interpreter scripts, `pselect6`, `execve`, `wait4`, and child-exit signal handlers, including the `SA_SIGINFO` form. Linux threads share memory and file descriptors and each uses one of the fifteen task slots. Futex wait and wake support musl's thread synchronization. `/proc` lists process leaders and currently reports a thread count of one per process. SolinFS path and file limits still apply. Unknown Linux system calls return `-ENOSYS`. Process-shared memory mappings, general signal handling and IPv6 sockets remain outside this subset. Start a new executable from a single-threaded process. Glibc programs and the full BusyBox applet collection are unverified.

### Run interactive htop

With the VM powered off, install the original ARM64 `htop` 3.4.1 package from Alpine, its musl loader, the wide-character ncurses library, and the xterm description. The installer stages all four files on the same disk before publishing the update. It can reuse a matching loader already installed for BusyBox.

```sh
make install-htop
make run
```

At the Solin prompt, type `htop`. The process table and CPU meters refresh automatically. Use the Up and Down arrows to move the highlighted row and press `q` to return to the shell. To see a CPU-bound job in the list, start `spin &` first. The Linux serial terminal reports 80 columns and 24 rows.

Linux programs see a read-only `/proc` view generated from Solin's scheduler and page tables. It exposes CPU time, uptime, load averages, memory, and per-process records such as `stat`, `statm`, and `cmdline`. On a disk with BusyBox installed, `busybox cat /proc/uptime` reads this view directly. Native Solin commands continue to access the disk filesystem and use `ps` for process information.

The interactive test checks the executable against the distribution's SHA-256, watches a native process appear and disappear without keyboard input, checks which PID each arrow selects, and runs a shell command after quitting. It repeats the checks after booting a kernel and userland built inside Solin.

### Run GNU tar, SQLite and curl

With the VM stopped, run `make install-linux-apps` and then `make run`. The installer copies the unchanged ARM64 Alpine packages for GNU tar 1.35, SQLite 3.49.2 and curl 8.14.1, together with their shared libraries. Solin supplies the kernel, filesystem and shell. To install one program, use `make install-tar`, `make install-sqlite3` or `make install-curl`.

To try the archive example on a fresh disk, prepare and import the same archive the acceptance test uses before starting the VM:

```sh
docker build --platform linux/arm64 -f tests/linux_tar.Dockerfile --output type=local,dest=./build/tar-fixtures tests
make install-file NAME=/tools.tar FILE=./build/tar-fixtures/tools.tar
make run
```

At the Solin prompt:

```text
solin# tar -xpf /tools.tar
solin# run tools/greet
Hello from the extracted tool.
solin# sqlite3 /demo.db "CREATE TABLE messages(body TEXT); INSERT INTO messages VALUES('Hello from SQLite');"
solin# sqlite3 /demo.db "SELECT body FROM messages;"
Hello from SQLite
```

The archive contains a relative symlink to an executable in a nested directory. SolinFS persists symlinks, Unix modes, numeric owners and groups, and modification times with nanosecond precision. SQLite uses positioned file I/O, process-owned byte-range locks and disk flushes. The tests cover rollback journals, concurrent access and recovery after a VM loses power during a write transaction. SQLite WAL mode is outside the tested configuration.

On the test LAN, a second Solin VM serves a file over HTTP. The following command uses the DNS server configured in the client VM:

```text
solin# curl -q -4 --http1.1 -o /download http://files.solin.test:8080/payload
```

The acceptance suite creates that LAN and both guests. It verifies the downloaded bytes by hostname and IPv4 address, connection refusal and timeout. A separate HTTPS suite below tests trusted and rejected certificates on the private LAN. Public internet routing is unverified. To run all three application checks on the factory release and again after Solin rebuilds and boots its own kernel and userland:

```sh
make build
python3 tests/linux_apps.py
```

### Run Dash, GNU Make and local Git

With the VM stopped, run `make install-linux-dev-apps` and then `make run`. The installer copies unchanged ARM64 Alpine binaries for Dash 0.5.12, GNU Make 4.4.1 and Git 2.49.1, their libraries, BusyBox, and Git's repository templates. Individual targets are `make install-dash`, `make install-make` and `make install-git`.

Create a two-line script using Solin's editor. The first line tells Solin which interpreter to load when you launch the file from the native shell.

```text
solin# ed greet
ed> a
#!/bin/dash
printf 'Hello from %s\n' "$1"
.
ed> w
ed> q
solin# busybox chmod +x greet
solin# ./greet Solin
Hello from Solin
```

Set `SHELL := /bin/dash` in Makefiles with Linux shell recipes. The following Makefile runs the script and rebuilds its output when the script changes. The recipe line starts with a tab.

```make
SHELL := /bin/dash
message.txt: greet
	./greet Solin > message.txt
```

Run `make -j2` at the Solin prompt. GNU Make may print a warning when it tries to create a named pipe for its jobserver. Parallel builds work using anonymous pipes. Use `make --jobserver-style=pipe -j2` to select them explicitly.

To track these files inside the VM:

```text
solin# git init -b main
solin# git config user.name "Solin User"
solin# git config user.email user@example.test
solin# git add greet Makefile
solin# git commit -m "Add greeting project"
solin# git --no-pager log --oneline
solin# git fsck --full
```

The Linux filesystem view now includes `/dev/null` and `/dev/urandom`. The latter and `getrandom` draw bytes from a VirtIO entropy device backed by the host. The local Git tests cover SHA-1 repositories. The remote Git suite below exercises the HTTPS helper. Use `--no-pager` for interactive history and diffs on this installation.

To run the development-tool suite from the host:

```sh
make build
python3 tests/linux_apps.py --development
```

The suite runs on the factory release and again after Solin rebuilds and boots its own kernel and userland. It exercises direct script execution, argument and environment handling, overlapping Make recipes, selective rebuilds, failed dependencies, and Git branch history after power loss.

### Serve HTTPS, clone a project and run it with Python

With the VM stopped, run `make install-runtime-apps` and then `make run`. The package installs unchanged Alpine ARM64 Nginx 1.28.3, curl 8.14.1, Git 2.49.1 with its HTTPS helper, and CPython 3.12.16 with the SQLite CLI. For a smaller disk installation, choose `make install-nginx`, `make install-runtime-curl`, `make install-git-https` or `make install-python3`.

In a standalone VM you can use Python immediately:

```text
solin# python3 -c 'import json, sqlite3; print(json.dumps({"sqlite": sqlite3.sqlite_version}))'
{"sqlite": "3.49.2"}
```

The Python installer packages the distribution's standard-library Python sources in `/usr/lib/python312.zip`. It includes the native SQLite, JSON, datetime, struct, math and zlib extensions. Other native extensions and third-party packages are untested.

Run the network examples through the acceptance suite. It creates the private LAN, DNS records, temporary certificate authority and disk volumes. The host needs Docker with ARM64 container support, Python 3 and the `openssl` command.

```sh
make build
python3 tests/linux_apps.py --runtime
```

- **Nginx and curl.** One Solin VM runs Nginx in single-process mode using epoll. A second Solin VM fetches `https://web.solin.test:8443/hello.txt` with the test CA and receives `Hello from Solin`. Curl rejects an untrusted issuer and a wrong hostname. The suite repeats these checks after a cold boot.
- **Git over HTTPS.** A Solin client clones from a Linux test server running Git's smart HTTP backend. The test verifies the remote commit ID, runs the checkout, publishes a second commit at the origin, fetches it and fast-forwards the branch. Both Git discovery and pack transfer travel over verified HTTPS.
- **CPython and SQLite.** The checked-out Python script imports a sibling module, reads a JSON file and writes to SQLite. After a power cut and cold boot, Python and the SQLite CLI read both committed greetings, and `git fsck --full` checks the repository. Separate musl probes check pthread creation and join, shared file descriptors, futex wakeups, and epoll readiness for event descriptors.

The suite runs on the factory release and on a matched kernel and userland built and booted inside Solin. Nginx uses an explicit configuration, certificate and key. The test generates fresh credentials for each run.

## Background jobs

Append `&` to an external command to launch a background job. For example, `spin &` starts a CPU-bound loop and prints its PID. Run `ps`, then `kill PID` using the number it reports. A foreground `spin` can be interrupted with Ctrl-C.

The scheduler shares up to two CPUs among fifteen tasks. `make run` and `make gui` start with one CPU by default. Add `SOLIN_CPUS=2` to schedule independent address spaces in parallel. Linux threads that share an address space take turns on one CPU at a time. Kernel code and device access are serialized. Linux-compatible `/proc/cpuinfo` and `/proc/stat` show the online CPUs and their activity.

Init, the service supervisor and the interactive shell normally occupy three slots, leaving up to twelve for jobs and pipeline stages. In the default build, five compact memory regions hold native programs and ten larger regions can hold either Linux or native programs. Each process has private registers, memory, and a zero-initialized bump-allocated heap that is reclaimed on exit. Only the foreground process group can read the serial console. Ctrl-C interrupts the foreground pipeline. Background output shares that console with the shell.

## Edit, compile, and run inside Solin

At the Solin prompt, open a new source file. In the line editor, `a` starts appending and a line containing only `.` finishes the input. Save with `w` and quit with `q`.

```text
solin# ed greet.c
ed> a
int main(void) {
    console_write("Hello from Solin!\n", 18);
    return 0;
}
.
ed> w
```

After the editor reports the byte count, type `q`. Then run the compiler and launch its output.

```text
solin# cc greet.c greet
solin# run greet
Hello from Solin!
```

Both files are on disk and survive shutdown. To rebuild the compiler using the source installed at `/cc.c`, enter these commands in Solin.

```text
solin# cc /cc.c /cc2
solin# /cc2 /cc.c /cc3
solin# /cc3 greet.c greet
```

The compiler generates ARM64 instructions directly and accepts up to 96 KiB of expanded source per translation unit. Its C subset includes integer and character types, pointers, functions, locals, globals, conditionals, and `while` loops. The initial compiler is built with GCC. Each subsequent generation runs inside Solin and emits a freestanding ELF executable with its own code and data segments. Previously compiled applications continue to run. The initial disk includes a host-built kernel so a fresh guest can start its first kernel build.

## Build and install a package

The guest includes the source for a `greet` command that prints its version. Compile, run and package it at the Solin prompt.

```text
solin# cc --user /user/greet.c -o /greet.elf
solin# /greet.elf
greet 1.0
solin# pkg build greet 1.0 /greet.elf /greet.spkg
solin# pkg inspect /greet.spkg
solin# pkg install /greet.spkg
Installed greet 1.0.
solin# greet
greet 1.0
solin# pkg list
greet 1.0
```

This command builds a version 1 `.spkg` containing one Solin ARM64 executable up to 512 KiB. Its 112-byte header carries the command name, version, executable length and a SHA-256 checksum over the metadata and executable. Identical inputs produce identical archives. `pkg inspect` checks the archive and ELF before displaying their details.

To upgrade, build another archive with the same command name and install it. Solin publishes the executable under `/bin` and its record under `/var/lib/pkg` in one filesystem checkpoint. After an interrupted install, upgrade or removal, the command and its record recover together. Open readers can finish reading the old executable. Installation refuses an existing unrelated command or a reserved name. Use `pkg remove greet` to remove the installed command and its record.

### Install an executable and its data together

The disk ships a second example, `/user/greet-file.c`, which reads `/share/greet/message.txt` each time it runs. Its manifest, `/user/greet.manifest`, gives the package name, version and destinations.

```text
package greet 2.0
exec /bin/greet /greet.elf
data /share/greet/message.txt /message.txt
```

Build and install it, then try the installed command after reboot.

```text
solin# cc --user /user/greet-file.c -o /greet.elf
solin# echo 'Hello from greet 2.0' > /message.txt
solin# pkg build /user/greet.manifest /greet.spkg
solin# pkg inspect /greet.spkg
solin# pkg install /greet.spkg
Installed greet 2.0.
solin# reboot
solin# greet
Hello from greet 2.0
```

Version 2 packages support up to eight files and eight exact dependencies. The 512 KiB package body includes the file table, paths, dependencies and contents. Each `exec` row installs a command under `/bin`. Each `data` row installs a file under `/share`. A package can consist entirely of data. Source paths are resolved from the build command’s working directory. Solin creates missing parent directories and tracks ownership of each installed file. Removing the package removes its files and leaves shared directories in place. Version 1 archives and installed records remain usable.

### Install by name from a second Solin VM

Connect two VMs using the private link described above. On the publisher (here `10.0.0.2`), use the executable from the preceding example to publish an archive and index.

```text
solin# mkdir /site
solin# mkdir /site/greet
solin# mkdir /site/greet/1.0
solin# pkg build greet 1.0 /greet.elf /site/greet/1.0/package.spkg
solin# echo 'SOLIN-PKG-INDEX 1' > /site/index
solin# pkg entry /site/greet/1.0/package.spkg >> /site/index
solin# pkg digest /site/index
solin# httpd 8080 /site > /http.log &
```

Copy the 64-character digest from the publisher’s console. On the other VM, replace `INDEX_DIGEST` with that value.

```text
solin# write /etc/pkg.repo http://10.0.0.2:8080/index INDEX_DIGEST
solin# pkg install greet
Installed greet 1.0.
solin# greet
greet 1.0
```

The client verifies the index against the saved digest, the downloaded archive against its index entry, and the name and version inside the archive before installation. Each index can list up to 128 distinct commands in 16 KiB, with one version per command. To publish an update, replace the index entry and copy the new index digest to the client through the same trusted channel. HTTP serves the files in cleartext. Interrupted downloads leave the installed command intact. If a VM loses power during a download, a hidden `/.pkg-repo-XX` staging directory can remain. Later downloads skip occupied names.

### Publish an update with an exact dependency

For version 3.0, move the message into a separate package so another program can also depend on it. On the publisher, create two manifests. Each line below starts a new row.

**greet.manifest**
```text
package greet 3.0
exec /bin/greet /greet.elf
requires greet-data 3.0
```

**data.manifest**
```text
package greet-data 3.0
data /share/greet/message.txt /message.txt
```

With the two manifests saved as `/greet.manifest` and `/data.manifest`, run the following in the publisher VM. Use the existing `/site` and `/site/greet` directories from the preceding example.

```text
solin# cc --user /user/greet-file.c -o /greet.elf
solin# echo 'greet 3.0' > /message.txt
solin# mkdir /site/greet/3.0
solin# mkdir /site/greet-data
solin# mkdir /site/greet-data/3.0
solin# pkg build /greet.manifest /site/greet/3.0/package.spkg
solin# pkg build /data.manifest /site/greet-data/3.0/package.spkg
solin# echo 'SOLIN-PKG-INDEX 1' > /rows
solin# pkg entry /site/greet/3.0/package.spkg >> /rows
solin# pkg entry /site/greet-data/3.0/package.spkg >> /rows
```

A named install verifies the requested archive and all required versions, then activates up to eight packages together in one filesystem checkpoint. This lets `greet-data` take over the message file from `greet 2.0` during the upgrade. A missing version, a cycle, a changed archive or a file owned by an unrelated package stops the transaction. A local archive can use exact dependencies already installed. `pkg remove greet-data` identifies the package that still requires it.

### Trust a publisher and refresh its signed index

Give the publisher VM a private Ed25519 seed file, `/publisher.seed`, containing 64 lowercase hex digits. Generate a fresh seed on a trusted host with `openssl rand -hex 32`. Keep the seed outside the HTTP server’s directory. On the publisher, print the public key for the client and sign the index. The number is the repository generation.

```text
solin# pkg-sign public /publisher.seed
solin# pkg-sign /publisher.seed 1 /rows /site/signed
```

Copy the **public key** from the publisher’s console through a trusted channel. On the client, replace `PUBLIC_KEY` with that value. These commands use the same HTTP server as the earlier example.

```text
solin# pkg trust http://10.0.0.2:8080/signed PUBLIC_KEY
solin# pkg update
Accepted signed repository generation 1.
solin# pkg install greet
solin# greet
greet 3.0
```

For each new publication, sign the updated rows using a higher generation. Clients keep the publisher key and use `pkg update` to refresh their index, followed by `pkg install NAME` to install a package from it. The signature covers the format header, generation and full index. Solin saves the accepted signed index and generation together. With that state on disk, an older signed index, different contents at the same generation, or a signature from a different key is rejected even after a cold boot.

### Try a signed service update

With a working `greet-web` service running, publish the next version and its exact dependencies in a higher signed index generation. Configure the client with `pkg trust` as above. If the candidate should return the 15 bytes `Healthy release`, run these commands on the service VM.

```text
solin# pkg update
solin# pkg trial greet-web greet-web http://10.0.0.2:8080/message.txt 'Healthy release'
```

The arguments are the service name, the package that owns its executable, the local HTTP URL, and the exact expected body. Solin downloads and checks the signed index’s package digests before stopping the old service. It activates the candidate and its exact dependencies together, while retaining the previous files and package records on disk. A successful trial requires HTTP 200, the expected content length and bytes, and a listening socket owned by the supervised service or a descendant. The service PID must stay the same throughout the successful check.

Solin allows one active trial. Each of up to three HTTP probes has a three-second deadline. A failed check restores the previous packages and restarts the previous service. If the updater exits during the check, the supervisor performs recovery. After a power loss, the kernel recovers the pending trial before init starts enabled services. Unrelated files written during the trial survive rollback.

### Back up and restore a service on another disk

On the service VM at `10.0.0.2`, take a backup after the third visit. Use a directory outside the service’s data tree for the archive.

```text
solin# mkdir /exports
solin# svc backup greet-web /exports/greet-web.sbk
solin# svc verify /exports/greet-web.sbk
solin# httpd 8090 /exports > /backup-http.log &
```

Backup pauses the service, freezes its data tree, and saves the regular files and directories under `/var/lib/NAME` along with the owning package name, its version, and its exact dependencies. A running service resumes and a stopped service stays stopped. `svc verify` checks the archive structure, paths and SHA-256 digests, including each file’s contents. An archive can hold up to 384 KiB including metadata, 512 tree entries, and eight packages.

On peer A at `10.0.0.1`, set up a fresh recovery repository for the sample using its own `/publisher.seed`. Build the same package version, sign its index, and fetch the service backup while the original VM is still running.

```text
solin# mkdir /site
solin# mkdir /site/greet-web
solin# mkdir /site/greet-web/1.1
solin# pkg build /user/greet-web.manifest /site/greet-web/1.1/package.spkg
solin# echo 'SOLIN-PKG-INDEX 1' > /rows
solin# pkg entry /site/greet-web/1.1/package.spkg >> /rows
solin# pkg-sign /publisher.seed 1 /rows /site/signed
solin# pkg-sign public /publisher.seed
solin# fetch http://10.0.0.2:8090/greet-web.sbk /site/greet-web.sbk
solin# svc verify /site/greet-web.sbk
solin# httpd 8077 /site > /publisher-http.log &
```

With the original VM offline, configure a replacement disk at `10.0.0.2` and substitute the publisher’s public key for `PUBLIC_KEY`. The publisher must still offer every recorded package version in its signed index. The archive supplies the service data. The signed packages supply the executable, service definition, and `health PORT PATH EXPECTED_BODY` directive.

```text
solin# pkg trust http://10.0.0.1:8077/signed PUBLIC_KEY
solin# pkg update
solin# fetch http://10.0.0.1:8077/greet-web.sbk /greet-web.sbk
solin# svc restore greet-web /greet-web.sbk
solin# poweroff
```

Restore checks the archive and signed packages, then switches the packages and service data together. It enables the service for boot after the health request succeeds against the service’s own listener. A corrupt archive leaves the running service alone. A failed health check or power loss during the trial restores the previous packages and data. Start the replacement VM and request `/visit` from its peer. An archive taken at `#3` yields `Hello from Solin #4` on the first visit.

If power is cut while the archive is still being unpacked, the original service stays in place. A partial temporary directory named `/var/lib/.restore-XX` can remain on disk. A retry selects a fresh staging directory.

## Build a program from several C files

A fresh disk contains the source for `cat` and its stream library under `/src`. The two compile commands produce separate AArch64 ELF relocatable objects. The linker resolves the reference to `write_all` in the stream library and writes the executable. Try it under a new name first.

```text
solin# mkdir build
solin# cd build
solin# cc -c /src/cat.c cat.o
solin# cc -c /src/stream.c stream.o
solin# ld cat cat.o stream.o
solin# echo "linked in Solin" | ./cat
linked in Solin
```

To install the result at the normal command path, run `ld /bin/cat cat.o stream.o`. To rebuild the linker itself, run `cc /ld.c /ld2` and use `/ld2` in place of `ld`.

Quoted includes resolve relative to the source file, and angle-bracket includes search `/include`. The preprocessor supports object-like macros and conditional include guards. The guest linker accepts the object layout and relocations emitted by Solin's compiler. Link errors leave an existing output file intact. The implementation is in [the compiler](user/cc.c), [ARM64 backend](user/cc_native.h), and [linker](user/ld.c).

## Rebuild and boot the kernel from inside Solin

Run these commands at the Solin prompt.

```text
solin# build-kernel
solin# kernel-install /kbuild/solin.elf
Kernel staged for trial on the next boot.
solin# reboot
Rebooting.
Solin bootloader
Booting trial kernel.
Solin | ARM64
Type help for commands.
```

To see which kernel booted, change the string in `/kernel/banner.h` with `ed` before running `build-kernel`. The build reads the same source manifest as the Docker bootstrap. It assembles the startup code, exception vectors, and CPU routines with Solin's `as`. It compiles each C translation unit with `cc --kernel` and links the objects into a kernel ELF with `ld -k`. Sources and headers live in `/kernel`, `/boot`, and `/include`. The object files and their list remain in `/kbuild`. [Build manifest](kernel/units)

After the first build, you can assemble or compile individual units and relink the saved object list.

```text
solin# as /kernel/start.S -o start.o
solin# cc --kernel -c /kernel/memory.c -o memory.o
solin# ld -k /another.elf @/kbuild/objects
```

Solin's assembler implements the ARM64 instructions and GNU-style directives used by this kernel. User programs can link its objects with C objects using `ld OUTPUT main.o function.o`. The original `cc` remains the self-hosting C-subset compiler. Kernel C mode runs a freestanding port of TinyCC in the guest for C structures, layout, and integer widths. The Docker build supplies the initial tools and kernel. The image includes the compiler sources and build recipe in `/usr/share/doc/solin/solin-compiler-source.tar.gz`. [Assembler](user/as.c) · [General ELF linker](user/elfld.c) · [TinyCC sources and license](user/tinycc/)

## Build real user programs

The C userspace SDK includes `<api.h>`, the Solin ABI headers, and freestanding C headers under `/include`. The `--user` mode uses the guest TinyCC backend. Try the same source as the installed `ls` and compare the two commands on an unchanged directory.

```text
solin# cc --user /user/ls.c -o /my-ls
solin# /my-ls -l /user
solin# ls -l /user
```

For a program with multiple C files, compile each with `cc --user -c`. Assemble the startup code with header preprocessing, then link with `ld -u`, which uses the program's `_start` entry. The original `cc SOURCE OUTPUT` and `ld OUTPUT OBJECT...` modes are still available.

```text
solin# mkdir app
solin# cd app
solin# as --cpp /user/start.S -o start.o
solin# cc --user -c /kernel/memory.c -o memory.o
solin# cc --user -c /user/guest/stream.c -o stream.o
solin# cc --user -c /user/guest/cat.c -o cat.o
solin# ld -u cat start.o memory.o stream.o cat.o
solin# echo hello | ./cat
hello
```

## Build and try a system release

`build-userland` reads `/user/userland.units`. Each object rule lists its source and header dependencies. Link rules list objects, and alias rules copy an executable under its command name. Add new header dependencies to the rule when editing the source. The builder checks file contents, tool binaries, and cached output fingerprints. Changing the help text in `/user/sh.c` rebuilds the shell object and relinks the staged shell. A second build without edits performs no compilation or linking. [Userland build manifest](user/userland.units)

```text
solin# build-userland
solin# /ubuild/bin/sh -c help
solin# /ubuild/bin/sh -c '/ubuild/bin/echo staged | /ubuild/bin/cat | /ubuild/bin/wc -l'
1
solin# build-kernel
solin# release-install /kbuild/solin.elf /ubuild/bin
Release staged for trial on the next boot.
solin# reboot
```

Installation validates the kernel, `init`, the shell, and 20 utility executables, then records the pending trial. On restart the loader switches the release commands in `/bin` in one filesystem checkpoint and boots the selected kernel. A complete release confirms when init's foreground shell writes its prompt and signals readiness on the terminal. An early shell exit or pre-init hang restores the previous kernel and command set. User files and unrelated commands in `/bin` stay shared. You can edit the live release's commands, and those edits follow that release through rollback. The build toolchain stays available across releases. Use `kernel-install` for a kernel-only trial with the current userland.

## Filesystem

The first 128 MiB of the sparse VirtIO disk hold the Solin filesystem, including the installed kernels in `/boot/kernel-a.elf` and `/boot/kernel-b.elf`. Two 512-byte boot records after the filesystem track the selected kernel and trial status. It allocates 4 KiB blocks for directory metadata, file indexes, and file contents as they are needed. Directory pages grow in groups of 16 entries, up to 2,048 named entries in this implementation. Regular files can reach 8 MiB. Files through 2 MiB retain their original block-map format. Larger files use a second level of checksummed block maps, which lets the loader map large shared libraries. The 512 KiB native executable limit still applies. Before upgrading an existing disk to release 15, the launcher saves its original image as `/data/solin-before-v15.img` in the same Docker volume. Use this snapshot to return to the earlier filesystem format. Release 16 supports path components up to 63 bytes. SolinFS adds a checksummed block to directory pages that contain names longer than 31 bytes. When upgrading an existing disk to release 16, the launcher keeps the original as `/data/solin-before-v16.img` in its Docker volume. The shell accepts lines up to 2,047 bytes, and a single path argument to a syscall is limited to 191 bytes.

To save a replacement atomically, write it to a temporary path and then use `mv` to replace the destination. After a power loss, the destination contains the complete old file or the complete new file. Open descriptors for a replaced file continue to access the original contents.

```text
solin# echo old > note
solin# echo new > note.tmp
solin# mv note.tmp note
solin# cat note
new
solin# fsck
```

Updates write changed blocks before publishing a checksummed checkpoint. Two alternating checkpoints let the kernel mount a previous complete generation if a write is interrupted. `fsck` checks the active directory tree, block ownership, file indexes, and payload checksums.

`make run` and `make install` use the Docker volume `solin-data`. Files survive reboot, shutdown, and image rebuilds. To use a separate disk, pass the same `SOLIN_VOLUME=solin-second` to both targets.

The launcher converts earlier disk formats offline, including the previous 64-entry filesystem. It migrates into a temporary image and replaces the original after conversion and installation succeed. Upgrades refresh recognized stock tools and sources, preserve user replacements and deletions, and add the SDK and userland sources. When the confirmed kernel and any previous kernel are recognized factory versions, the launcher can stage the new kernel for a trial boot from either slot. It saves the complete pre-upgrade disk before rotating those slots. For a release 29 disk the backup is `/data/solin-before-v30.img`. For a release 28 disk the backup is `/data/solin-before-v29.img`. For a release 26 or 27 disk the backup is `/data/solin-before-v28.img`. The backup for a release 25 disk is `/data/solin-before-v26.img`. Earlier disks use `/data/solin-before-v25.img`. Custom kernels, pending trials and guest-managed releases keep their existing boot selection. Release 30 updates the factory kernel, native desktop applications, and guest-build sources for font rendering and saved text size. Release 31 refreshes the desktop and its font sources on existing factory disks, keeping the release 30 kernel and the saved text-size setting. Release 32 adds the kernel support for SSH sessions and a boot-time address for the launcher’s SSH network. Upgrading a recognized release 30 or 31 factory kernel saves the old disk at `/data/solin-before-v32.img`. Release 33 adds the SFTP and user credential support and updates the guest linker for the larger kernel. A recognized release 32 factory kernel gets a trial upgrade with a backup at `/data/solin-before-v33.img`. Re-run `make install-dropbear` on a stopped SSH disk to install the SFTP executable and updated service script. On a managed disk, boot the rebuilt release 33 kernel to enable dev access. Release 34 adds the local stream socket pairs used by rsync. A recognized release 33 factory kernel gets a trial upgrade with a backup at `/data/solin-before-v34.img`. On a guest-managed disk, rebuild and activate the matched release to use the new kernel support. Release 35 adds pathname Unix sockets, descriptor passing and terminal job-control changes for SSH workstations. Upgrading a recognized release 34 factory kernel saves the previous disk at `/data/solin-before-v35.img`. Release 36 adds a larger Linux address window and X11 support for Galculator. Upgrading a recognized release 35 factory kernel saves the previous disk at `/data/solin-before-v36.img`. Release 37 makes the X11 server wait for socket readiness and batches contiguous SolinFS reads. Upgrading a recognized release 36 factory kernel saves the previous disk at `/data/solin-before-v37.img`.

Release 38 keeps transient GTK popups attached to their app and handles the X11 requests Galculator uses to dismiss tooltips and open menus. Upgrading a recognized release 37 factory kernel saves the previous disk at `/data/solin-before-v38.img`.

Release 39 presents the first X11 frame together with its window and batches subsequent drawing into updates to the affected region. Upgrading a recognized release 38 factory kernel saves the previous disk at `/data/solin-before-v39.img`.

Release 40 speeds up Linux app startup by batching file verification, reducing work in memory mapping, and polling the X11 server less often before a window opens. Upgrading a recognized release 39 factory kernel saves the previous disk at `/data/solin-before-v40.img`.

Release 41 adds an Apple silicon hardware-accelerated GUI mode and supports atomic memory access for Linux apps on that backend. Upgrading a recognized release 40 factory kernel saves the previous disk at `/data/solin-before-v41.img`.

Release 42 supports resizing an existing X11 window when requested by the app. A window wider than the desktop is scaled to fit, including Galculator's Scientific Mode on the 640×480 desktop. Upgrading a recognized release 41 factory kernel saves the previous disk at `/data/solin-before-v42.img`.

Release 43 smooths fitted X11 windows when scaling and keeps full-width windows inside the desktop when they move.

Release 44 increases X11 property and pixel backing capacity for GTK dialogs and installs the MIME data GTK uses to load PNG icons. Upgrading a recognized release 42 or 43 factory kernel saves the previous disk at `/data/solin-before-v44.img`. The launcher adds the GTK support files to disks that already have Galculator.

Release 45 installs the GdkPixbuf SVG loader for Galculator's icons and fixes a memory leak when closing its Preferences dialog. Existing stock Galculator installs pick up both fixes the next time Solin starts.

Release 46 adds optional mpv playback in the GUI, including browser audio in
hardware-accelerated mode. The launcher backs up recognized release 44 and 45
factory installs before staging the new kernel.

Release 47 adds outbound networking for the accelerated GUI and seekable SFTP
movie playback from Files. Re-run `make install-mpv` to update an earlier mpv
installation.

Release 48 opens the remote account’s starting folder when the SFTP URL omits a path.

Release 49 gives Linux apps an 88 MiB address window in the default 1 GiB VM.
mpv uses one decoder thread, a smaller initial window and a short read-ahead
buffer to reduce memory pressure during HD playback. The launcher backs up
recognized release 46–48 factory disks at `/data/solin-before-v49.img` before
staging the new kernel.

Release 50 supports SFTP names up to 255 bytes and paths up to 1,023 bytes.
Re-run `make install-mpv` to update an existing player with AC-3, E-AC-3,
DTS and TrueHD audio decoders.

Release 51 reserves 124 MiB per Linux process in the default 1.5 GiB VM
for 10-bit HD video decoding. The launcher backs up recognized release 49–50
factory disks at `/data/solin-before-v51.img`.

Release 52 lets mpv launched from the desktop use three contiguous process
regions for a 372 MiB address window. This provides room for UHD decoding in
the default VM. When the regions are busy, mpv can still use the standard
window. The launcher saves recognized release 51 factory disks at
`/data/solin-before-v52.img` before trying the new kernel.

Release 53 adds optional two-core scheduling. The launcher backs up recognized
release 52 factory disks at `/data/solin-before-v53.img` before trying the kernel.
Re-run `make install-mpv` on a stopped disk to use the 640-pixel VideoToolbox
mode with an existing mpv installation.

Release 54 speeds up large X11 frame uploads by moving local TCP data through
in-kernel buffers. Larger TCP receive buffers also give streamed media and the
host decoder more room to deliver data before a reader runs. SFTP playback
reads consecutive ranges ahead with a bounded 128 KiB buffer. The launcher
backs up recognized release 53 factory disks at `/data/solin-before-v54.img`
before trying the new kernel.

Release 55 lets TCP keep several data segments in flight. The sender retains
unacknowledged bytes for retransmission and reduces its flight limit after a
timeout. This cuts the time mpv spends sending compressed video to the host
decoder. The launcher backs up recognized release 54 factory disks at
`/data/solin-before-v55.img` before trying the new kernel.

## How it boots

QEMU loads a small bootstrap ELF, `/boot.elf`. The loader mounts the Solin filesystem, reads the selected kernel file from `/boot`, verifies its checksum and ELF load ranges, and transfers control to its entry point. Installation writes the inactive slot before publishing a pending trial. The trial becomes the confirmed kernel when init’s foreground shell reaches its first terminal read. If a candidate hangs first, QEMU’s watchdog resets the VM after about ten seconds. An interrupted or failed trial returns to the previous confirmed kernel on the next boot. User files stay on the same filesystem.

After the loader hands over, the assembly entry point in `kernel/start.S` sets up the stack, clears static storage, and calls the C kernel. The kernel initializes the PL011 serial port, installs exception vectors and identity-mapped page tables, mounts storage, and loads `/bin/init` as PID 1 in ARM64 user mode. Init runs `/bin/netup`, starts `/bin/svcd` to launch enabled services, opens the interactive shell `/bin/sh`, reaps exited children, and restarts the shell when it exits. Replace the shell executable on disk and init loads the replacement the next time it starts a shell. This version targets QEMU's fixed hardware layout and uses its own system call interface.

Docker uses Debian for the host bootstrap toolchain and QEMU. The running Solin kernel, loader, shell, and guest build tools use Solin’s own freestanding runtime routines.


## Verify the milestones

With Docker running, execute the following from the project directory. Each test uses a disposable volume.

```sh
make build
python3 tests/shell_tools.py
python3 tests/milestones.py
python3 tests/streams.py
python3 tests/native_tools.py
python3 tests/project_fs.py
python3 tests/rename_recovery.py
python3 tests/native_assembler.py
python3 tests/kernel_build.py --regressions
python3 tests/user_sdk.py
python3 tests/userland_build.py
python3 tests/system_release.py --regressions
python3 tests/network.py
python3 tests/tcp.py
python3 tests/network_config.py
python3 tests/packages.py
python3 tests/pkg_repo.py
python3 tests/package_files.py
python3 tests/package_dependencies.py
python3 tests/signed_repo.py
python3 tests/package_publisher.py
python3 tests/services.py
python3 tests/service_supervision.py
python3 tests/service_trials.py
python3 tests/service_state.py
python3 tests/service_backup.py
python3 tests/service_restore.py
python3 tests/restore_recovery.py
python3 tests/linux_compat.py
python3 tests/linux_dynamic.py
uv run tests/htop.py
```

The two signing tests use OpenSSL 3 as an independent implementation. If the default `openssl` is LibreSSL, set `OPENSSL` to the OpenSSL 3 executable before running them.

The milestone test runs two CPU-bound background jobs, interrupts a foreground job, edits and compiles source inside Solin, compares two generations of its compiler byte for byte, and executes a saved program after a cold start. The stream tests copy a 100 KiB binary through a pipeline, verify it byte for byte after reboot, run scripts from disk and standard input, and boot a replacement shell.

The native toolchain tests compare two compiler generations, inspect the ELF objects, and rebuild the linker and `cat`. The filesystem tests verify 1,000 source files after a cold start, stop QEMU on a rename checkpoint write, simulate a torn checkpoint, and check that payload corruption is detected.

The kernel build test edits the banner in Solin, compiles all units, boots a second VM with the resulting ELF, then stages a kernel that hangs before init. It verifies automatic rollback and reads a saved file afterward. With `--regressions`, it runs the earlier suites on fresh disks seeded with the guest-built kernel.

The SDK and userland tests run the guest-built `ls`, check same-second edits and header dependencies, and exercise staged pipelines. The system release test cold-boots a guest-built kernel and shell, then tries a shell that exits before showing a prompt. It also interrupts the filesystem checkpoint that switches `/bin`, then checks the recovered commands and user files. To exercise a milestone-12, milestone-15, milestone-18, milestone-21, milestone-24, milestone-27, milestone-30, milestone-33, milestone-36, static Linux compatibility, or dynamic Linux compatibility disk upgrade, pass a Docker image built from that release to `python3 tests/system_upgrade.py IMAGE`.

The networking test connects two disposable VMs, sends Ethernet frames in both directions, rebuilds and boots both kernels inside Solin, and compiles the UDP tools in the guests. It checks full-size binary, odd-length, and empty datagrams, then verifies the packets and checksums from a capture of the private link.

The TCP and HTTP test runs two Solin guests with a private packet relay in a third container (`python:3.12-slim`). It verifies the echo on the wire, boots kernels built inside the guests, and checks a 128 KiB stream while dropping selected packets and pausing the reader. It then fetches and compiles source across the link, verifies binary downloads, and interrupts transfers to check that an existing destination survives.

The network configuration test builds the guest kernel and tools, powers off both VMs, and checks saved static settings at cold boot. It uses a real two-minute DHCP lease and pauses the private DHCP/DNS service through expiry. It also checks DNS errors, hostname-based HTTP, rediscovery, and the renewal and rebinding packets on the wire.

The package tests compile and run two versions of `greet` inside Solin, interrupt package updates at the filesystem checkpoint, and check the recovered versions after cold boots. The repository test serves the packages from a second Solin VM and checks successful installs, interrupted downloads, mismatched names and versions, and incorrect checksums.

The multi-file and dependency tests also interrupt a package checkpoint, check ownership transfer and test a dependency graph whose archives together exceed the process heap. The signing tests compare Solin signatures with OpenSSL, check RFC 8032 verification vectors, and replay an older signed index after cold-booting both publisher and client.
