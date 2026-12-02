# Solin

Solin is a small, single-core ARM64 operating system for the QEMU `virt` machine. It boots a user-space shell from disk, streams data between isolated programs through pipes, and can assemble, compile, link, install, and boot its own kernel from source inside the guest. Its original C-subset compiler can also rebuild itself.

## Run

Start Docker and run `make run` from this directory. The first build downloads the compiler and emulator. At the serial prompt, try the following commands.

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

Omit `PROGRAM` to install the sample. To install your own compiled program, set `PROGRAM` to the path of a Solin ELF on your host and `NAME` to the filename you want in Solin. If the file is missing or unreadable, `make install` reports its path and stops before starting Docker.

To modify the sample, edit [user/hello.c](user/hello.c) and run `make install NAME=greet` followed by `make run`. The installer can replace an existing executable. It reports a name conflict if the name belongs to a text file. In Solin, `rm NAME` deletes either kind of file and `write NAME TEXT` replaces its contents with text. Deleting the sample persists across boots.

Programs use the [Solin startup code](user/start.S) and [linker script](user/link.ld.S). The loader accepts static little-endian AArch64 ELF64 files up to 512 KiB. Each process has its own page tables, up to 256 KiB of read-only executable code, up to 256 KiB of writable data/BSS, a 64 KiB stack, and a 1 MiB heap. Existing one-segment Solin executables still run. The kernel checks the file checksum, segment bounds, and entry point before entering ARM64 user mode (EL0).

`/bin/cat` and `/bin/ls` are executables that use the file and directory system calls. Replace `/bin/cat` with another Solin program and the next `cat` command runs that file. Native programs can use the calls declared in [user/api.h](user/api.h).

Each process has 16 descriptor slots. Standard input, output, and error use slots 0, 1, and 2. `fd_open`, `fd_read`, `fd_write`, and `fd_close` support incremental I/O. Reads return zero at EOF. Check the returned byte count when writing to a pipe. `fd_pipe` creates a read/write pair, and `process_spawn` maps selected descriptors to the child's standard streams. Inherited file descriptors share an offset. An open file remains accessible after another program removes its name.

## Background jobs

Append `&` to an external command to launch a background job. For example, `spin &` starts a CPU-bound loop and prints its PID. Run `ps`, then `kill PID` using the number it reports. A foreground `spin` can be interrupted with Ctrl-C.

The 100 Hz scheduler shares one CPU among ten user processes. Init and the interactive shell occupy two slots, leaving eight available for jobs and pipeline stages. Each process has private registers, memory, and a zero-initialized bump-allocated heap that is reclaimed on exit. Only the foreground process group can read the serial console. Ctrl-C interrupts the foreground pipeline. Background output shares that console with the shell.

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

## Filesystem

The first 128 MiB of the sparse VirtIO disk hold the Solin filesystem, including the installed kernels in `/boot/kernel-a.elf` and `/boot/kernel-b.elf`. Two 512-byte boot records after the filesystem track the selected kernel and trial status. It allocates 4 KiB blocks for directory metadata, file indexes, and file contents as they are needed. Directory pages grow in groups of 16 entries, up to 2,048 named entries in this implementation. Regular files can reach 2 MiB. Executables are limited to 512 KiB by the loader. Each path component can be up to 31 characters. The shell accepts lines up to 2,047 bytes, and a single path argument to a syscall is limited to 191 bytes.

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

The launcher converts earlier disk formats offline, including the previous 64-entry filesystem. It migrates into a temporary image and replaces the original after conversion and installation succeed. Upgrades refresh recognized stock tools, preserve user replacements, and install the new compiler headers and sample sources.

## How it boots

QEMU loads a small bootstrap ELF, `/boot.elf`. The loader mounts the Solin filesystem, reads the selected kernel file from `/boot`, verifies its checksum and ELF load ranges, and transfers control to its entry point. Installation writes the inactive slot before publishing a pending trial. The trial becomes the confirmed kernel when init’s foreground shell reaches its first terminal read. If a candidate hangs first, QEMU’s watchdog resets the VM after about ten seconds. An interrupted or failed trial returns to the previous confirmed kernel on the next boot. User files stay on the same filesystem.

After the loader hands over, the assembly entry point in `kernel/start.S` sets up the stack, clears static storage, and calls the C kernel. The kernel initializes the PL011 serial port, installs exception vectors and identity-mapped page tables, mounts storage, and loads `/bin/init` as PID 1 in ARM64 user mode. Init starts `/bin/sh`, reaps exited children, and restarts the shell when it exits. Replace the shell executable on disk and init loads the replacement the next time it starts a shell. This version targets QEMU's fixed hardware layout and uses its own system call interface.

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
```

The milestone test runs two CPU-bound background jobs, interrupts a foreground job, edits and compiles source inside Solin, compares two generations of its compiler byte for byte, and executes a saved program after a cold start. The stream tests copy a 100 KiB binary through a pipeline, verify it byte for byte after reboot, run scripts from disk and standard input, and boot a replacement shell.

The native toolchain tests compare two compiler generations, inspect the ELF objects, and rebuild the linker and `cat`. The filesystem tests verify 1,000 source files after a cold start, stop QEMU on a rename checkpoint write, simulate a torn checkpoint, and check that payload corruption is detected.

The kernel build test edits the banner in Solin, compiles all units, boots a second VM with the resulting ELF, then stages a kernel that hangs before init. It verifies automatic rollback and reads a saved file afterward. With `--regressions`, it runs the earlier suites on fresh disks seeded with the guest-built kernel.
