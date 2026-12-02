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

## Shell tools

These commands are built into the Solin shell. Type `help` at the `solin#` prompt to list them.

| Command | Behavior |
| --- | --- |
| `ls [-l] [PATH]` | Lists the root by default, or the children of a directory. A trailing `/` marks a directory. Use `-l` for type and modification time in Unix seconds (zero for older entries without timestamps). |
| `cat PATH` | Prints a text file. |
| `echo TEXT` | Prints text to the serial console. |
| `mkdir PATH` | Creates a directory inside an existing parent. |
| `rm PATH` | Removes a file or an empty directory. |
| `touch PATH` | Creates an empty file or updates an existing entry's modification time while preserving its contents. |
| `ps` | Shows the shell's PID and state. User programs run synchronously, so at the prompt the shell is the sole running task. |
| `uname` | Prints the OS name and CPU architecture. |
| `free` | Reports configured guest RAM, reserved RAM, and unassigned RAM in KiB. Reservations include the boot area, kernel image and buffers, and both stacks. |
| `uptime` | Prints whole seconds since boot. |
| `poweroff` | Shuts down the VM. |
| `reboot` | Restarts the VM with the same disk. |

Paths start at the root. For example, use `mkdir notes`, `write notes/today hello`, then `cat /notes/today`.

## Run a user program

A new disk comes with a file called `hello`. Use `ls` to see it and `run NAME` to launch it. Solin reads the executable from its VirtIO disk each time you run it.

```text
solin# ls
hello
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

Omit `PROGRAM` to install the sample. To install your own compiled program, set `PROGRAM` to the path of a Solin ELF on your host and `NAME` to the filename you want in Solin. If the file is missing or unreadable, `make install` reports its path and stops before starting Docker.

To modify the sample, edit [user/hello.c](user/hello.c) and run `make install NAME=greet` followed by `make run`. The installer can replace an existing executable. It reports a name conflict if the name belongs to a text file. In Solin, `rm NAME` deletes either kind of file and `write NAME TEXT` replaces its contents with text. Deleting the sample persists across boots.

Programs use the [Solin startup code](user/start.S) and [linker script](user/link.ld.S). The loader accepts static little-endian AArch64 ELF64 executables up to 16 KiB, with one read-only executable load segment at the Solin user address. Code and constants share a 4 KiB page. Each launch starts with a cleared 16 KiB writable stack. The kernel checks the file checksum, segment bounds, and entry point before entering ARM64 user mode (EL0). The shell resumes when the program exits or faults.

## Filesystem

Solin uses a custom filesystem on a 520 KiB virtual disk. Its VirtIO block driver reads and writes disk sectors. The filesystem holds up to 16 entries in total across all directories, including text files, executables, and directories themselves. Each path component can be up to 31 characters. The entire shell input line, including the command and path, can be up to 191 characters.

The first 8 KiB holds two checksummed snapshots of directory metadata and text contents. Each change writes the next snapshot, and Solin mounts the newest valid one at boot. The remaining 512 KiB holds executable data. When you enter `run PATH`, Solin reads the program from disk and verifies its checksum before execution.

`make run` and `make install` use the Docker volume `solin-data`. Files survive reboot, shutdown, and image rebuilds. To use a separate disk, pass the same `SOLIN_VOLUME=solin-second` to both targets.

Existing flat disks retain their files at the root. The first launch with an older 8 KiB disk upgrades a copy and adds the sample when a directory slot and the name `hello` are available.

## How it boots

QEMU loads `/solin.elf` into guest RAM. The assembly entry point in `kernel/start.S` sets up the stack, clears static storage, and calls the C kernel. The kernel initializes the PL011 serial port, installs exception vectors and identity-mapped page tables, mounts storage, and starts the shell. The shell and its built-in commands run inside the kernel. This version targets QEMU's fixed hardware layout and uses its own system call interface.

Docker uses Debian to run GCC, the linker, and QEMU on the host side. The guest kernel and user executable are both freestanding and use no C runtime library.
