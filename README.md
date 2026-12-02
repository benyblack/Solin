# Solin

Solin is a small, single-core ARM64 operating system for the QEMU `virt` machine. Its kernel and interactive shell are written here in assembly and freestanding C.

## Run

Start Docker and run `make run` from this directory. The first build downloads the compiler and emulator. At the serial prompt, try the following commands.

```text
solin# write note my first Solin file
solin# reboot
Rebooting.
Solin | ARM64
Type help for commands.
solin# cat note
my first Solin file
solin# poweroff
```

`help` lists the commands. Use `ls` to list files, `rm NAME` to delete one, and `uptime` to see whole seconds since the last boot.

## Run a user program

At the Solin prompt, type `run hello` to launch the bundled executable. It prints a line and exits back to the shell.

```text
solin# run hello
Hello from user mode!
solin#
```

To change the greeting, edit [user/hello.c](user/hello.c), power off the VM, and run `make run` again. The build links `hello.elf` separately from the kernel. QEMU loads it at boot, and the shell starts it on demand.

The program runs in ARM64 user mode (EL0) with a 4 KiB read-only code and constants page and a fresh 16 KiB writable stack. The kernel runs at EL1. The MMU restricts kernel memory and device registers to EL1 and prevents execution from the user stack. The sample calls `console_write` to print, then returns from `main`. Its startup code makes the exit system call. A synchronous user fault ends the program and returns control to the shell.

This first version runs one bundled program synchronously. The file store holds text only. Programs must return or fault before the shell can accept another command.

## Storage

The shell stores up to 16 single-line text files on an 8 KiB virtual disk. Names can be up to 31 characters. The entire input line, including the command and name, can be up to 191 characters. Writing an existing name replaces its contents.

`make run` keeps the disk in the Docker volume `solin-data`. Files survive reboot, shutdown, and image rebuilds. To start a separate disk, run `make run SOLIN_VOLUME=solin-second`.

The kernel drives a VirtIO block device and alternates between two checksummed snapshots. On boot it loads the newest valid copy. An empty disk starts with zero files. If the disk cannot be read or contains data with no valid copy, the shell reports that storage is unavailable and disables file changes.

## How it boots

QEMU loads `/solin.elf` into guest RAM. The assembly entry point in `kernel/start.S` sets up the stack, clears static storage, and calls the C kernel. The kernel initializes the PL011 serial port, installs exception vectors and identity-mapped page tables, mounts storage, and starts the shell. The shell and its built-in commands run inside the kernel. This version targets QEMU's fixed hardware layout and uses its own system call interface.

Docker uses Debian to run GCC, the linker, and QEMU on the host side. The guest kernel and user executable are both freestanding and use no C runtime library.
