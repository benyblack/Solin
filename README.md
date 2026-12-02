# Solin

Solin is a small, single-core ARM64 operating system for the QEMU `virt` machine. Its kernel and interactive shell are written here in assembly and freestanding C.

## Run

Start Docker and run `make run` from this directory. The first build downloads the compiler and emulator. At the serial prompt, try the following commands.

```text
solin# write hello my first Solin file
solin# reboot
Rebooting.
Solin | ARM64
Type help for commands.
solin# cat hello
my first Solin file
solin# poweroff
```

`help` lists the commands. Use `ls` to list files, `rm NAME` to delete one, and `uptime` to see whole seconds since the last boot.

## Storage

The shell stores up to 16 single-line text files on an 8 KiB virtual disk. Names can be up to 31 characters. The entire input line, including the command and name, can be up to 191 characters. Writing an existing name replaces its contents.

`make run` keeps the disk in the Docker volume `solin-data`. Files survive reboot, shutdown, and image rebuilds. To start a separate disk, run `make run SOLIN_VOLUME=solin-second`.

The kernel drives a VirtIO block device and alternates between two checksummed snapshots. On boot it loads the newest valid copy. An empty disk starts with zero files. If the disk cannot be read or contains data with no valid copy, the shell reports that storage is unavailable and disables file changes.

## How it boots

QEMU loads `/solin.elf` into guest RAM. The assembly entry point in `kernel/start.S` sets up the stack, clears static storage, and calls the C kernel. The kernel initializes the PL011 serial port and starts the shell. Commands run directly inside the kernel. This version targets QEMU's fixed hardware layout and has no process isolation or Linux binary compatibility.

Docker uses Debian to run GCC, the linker, and QEMU on the host side. The guest consists of the Solin ELF alone and uses no C runtime library.
