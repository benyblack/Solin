# Solin

Solin is a small, single-core ARM64 operating system for the QEMU `virt` machine. It can run multiple isolated user programs, edit C source, and rebuild its small C compiler from inside the guest.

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

Type `help` at the `solin#` prompt for shell commands. For an external command such as `cat`, the shell searches `/bin` and passes the command name and arguments to the program. A path containing `/` runs directly. Use `run PATH [ARGS]` for explicit root-relative lookup and to display a nonzero exit status.

| Command | Behavior |
| --- | --- |
| `ls [-l] [PATH]` | Lists the root by default, or the children of a directory. A trailing `/` marks a directory. Use `-l` for type and modification time in Unix seconds (zero for older entries without timestamps). |
| `cat PATH` | Prints a text file. |
| `echo TEXT` | Prints text to the serial console. |
| `mkdir PATH` | Creates a directory inside an existing parent. |
| `rm PATH` | Removes a file or an empty directory. |
| `touch PATH` | Creates an empty file or updates an existing entry's modification time while preserving its contents. |
| `ps` | Shows the PIDs, states, and names of the shell and live user programs. |
| `kill PID` | Stops a user process by its PID. |
| `uname` | Prints the OS name and CPU architecture. |
| `free` | Reports configured guest RAM, reserved RAM, and unassigned RAM in KiB. Reservations include the boot area, kernel, and process memory pool. |
| `uptime` | Prints whole seconds since boot. |
| `poweroff` | Shuts down the VM. |
| `reboot` | Restarts the VM with the same disk. |

Paths start at the root. For example, use `mkdir notes`, `write notes/today hello`, then `cat /notes/today`.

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

Omit `PROGRAM` to install the sample. To install your own compiled program, set `PROGRAM` to the path of a Solin ELF on your host and `NAME` to the filename you want in Solin. If the file is missing or unreadable, `make install` reports its path and stops before starting Docker.

To modify the sample, edit [user/hello.c](user/hello.c) and run `make install NAME=greet` followed by `make run`. The installer can replace an existing executable. It reports a name conflict if the name belongs to a text file. In Solin, `rm NAME` deletes either kind of file and `write NAME TEXT` replaces its contents with text. Deleting the sample persists across boots.

Programs use the [Solin startup code](user/start.S) and [linker script](user/link.ld.S). The loader accepts static little-endian AArch64 ELF64 files up to 512 KiB. Each process has its own page tables, up to 256 KiB of read-only executable code, up to 256 KiB of writable data/BSS, a 64 KiB stack, and a 1 MiB heap. Existing one-segment Solin executables still run. The kernel checks the file checksum, segment bounds, and entry point before entering ARM64 user mode (EL0).

`/bin/cat` and `/bin/ls` are executables that use the file and directory system calls. Replace `/bin/cat` with another Solin program and the next `cat` command runs that file. Native programs can use the calls declared in [user/api.h](user/api.h).

## Background jobs

Append `&` to an external command to launch a background job. For example, `spin &` starts a CPU-bound loop and prints its PID. Run `ps`, then `kill PID` using the number it reports. A foreground `spin` can be interrupted with Ctrl-C.

The scheduler shares one CPU among up to eight user processes using a 100 Hz timer. Each process has private registers, memory, and a zero-initialized bump-allocated heap that is reclaimed on exit. Only the foreground program can read the serial console. Background output shares that console with the shell.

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

Solin's compiler supports a single-file C subset with integer and character types, pointers, functions, locals, globals, enums, conditionals, and `while` loops. It accepts up to 48 KiB of source. Use `console_write` for output and `file_read` and `file_write` for whole-file I/O. The subset omits the preprocessor and C standard library. See [the compiler](user/cc.c) and [its execution runtime](user/cc_vm.c).

The initial `/bin/cc` is built with GCC. The guest compiler emits bytecode and packages it with a native ARM64 runtime from `/bin/ccvm` into a standalone Solin ELF. Each generated ELF includes its own runtime. The rebuilt compiler can compile itself again and produce an identical executable. Building the kernel, native runtime template, and initial boot image still uses the host toolchain.

## Filesystem

Solin uses a custom filesystem on a sparse virtual disk. It supports 64 named entries total across directories, regular files, and executables. Each path component can be up to 31 characters. The entire shell input line, including the command and path, can be up to 191 characters. Programs can read or write binary files up to 512 KiB using system calls.

The disk has two 16 KiB snapshots for metadata and short text written by the shell. Each file slot has two 512 KiB payload areas. Updates write the inactive payload first and then publish a checksummed snapshot. On boot the kernel mounts the newest valid snapshot. On a file read it also verifies the payload checksum.

`make run` and `make install` use the Docker volume `solin-data`. Files survive reboot, shutdown, and image rebuilds. To use a separate disk, pass the same `SOLIN_VOLUME=solin-second` to both targets.

The launcher upgrades older 8 KiB and 520 KiB disks offline. It converts a copy, preserves existing entries, installs missing system programs, and replaces the old image after the conversion succeeds. On current disks the programs in `/bin` remain ordinary files across boots.

## How it boots

QEMU loads `/solin.elf` into guest RAM. The assembly entry point in `kernel/start.S` sets up the stack, clears static storage, and calls the C kernel. The kernel initializes the PL011 serial port, installs exception vectors and identity-mapped page tables, mounts storage, and starts the shell. The shell and its built-in commands run inside the kernel. This version targets QEMU's fixed hardware layout and uses its own system call interface.

Docker uses Debian to run GCC, the linker, and QEMU on the host side. The guest kernel and user executable are both freestanding and use no C runtime library.


## Verify the milestones

With Docker running, execute the following from the project directory. Each test uses a disposable volume.

```sh
make build
python3 tests/shell_tools.py
python3 tests/milestones.py
```

The milestone test runs two CPU-bound background jobs, interrupts a foreground job, edits and compiles source inside Solin, compares two generations of its compiler byte for byte, and executes a saved program after a cold start.
