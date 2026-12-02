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

## Storage

The 520 KiB virtual disk holds up to 16 named files in a flat directory. Names can be up to 31 characters. The entire shell input line, including the command and name, can be up to 191 characters.

`make run` and `make install` use the Docker volume `solin-data`. Files survive reboot, shutdown, and image rebuilds. To use a separate disk, pass the same `SOLIN_VOLUME=solin-second` to both targets.

The first launch with an older 8 KiB disk upgrades a copy and preserves its text files. It adds the sample when a directory slot and the name `hello` are available. The filesystem alternates between two checksummed directory snapshots. Executables have separately checksummed payloads that the kernel reads on demand.

## How it boots

QEMU loads `/solin.elf` into guest RAM. The assembly entry point in `kernel/start.S` sets up the stack, clears static storage, and calls the C kernel. The kernel initializes the PL011 serial port, installs exception vectors and identity-mapped page tables, mounts storage, and starts the shell. The shell and its built-in commands run inside the kernel. This version targets QEMU's fixed hardware layout and uses its own system call interface.

Docker uses Debian to run GCC, the linker, and QEMU on the host side. The guest kernel and user executable are both freestanding and use no C runtime library.
