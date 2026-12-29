# Tests

## Program tests (`tests/*_test.c`)

The programs are tested on the host on top of the KoraOS libc, not the
host's, from a kernel checkout (`KORAOS_KERNEL`, default `../kernel`, the
sibling submodule in kora): the libc is compiled for the host as in its own
tests (headers first on the include path, symbols renamed) and the kernel is
its fake one. libk's syscall stubs get a C twin, the kernel's
`user/tests/libk_host.c`, which passes each call to the fake kernel. A
program's `printf`, its file streams and its raw `read` then all end in one
fake console and one in-memory filesystem, which the test scripts and
inspects.

```bash
tests/run-tests.sh
```

A test includes the program's source with `main` renamed (`#define main
cp_main`), calls it, and flushes `stdout` before looking at the console,
since `main` returns to the test instead of going through `exit`. Calls the
fake kernel does not serve (spawn, waitpid, cwd, volumes) come to a handler
in the test. Add `tests/<name>_test.c` and a `run_test <name>` line in the
script, with the library sources the program links.

| Test | Covers |
|------|--------|
| `tools_test.c` | The small tools, each run with an argv and checked for its exit status, stdout, stderr (messages go there) and effect on the filesystem. `echo` and `hello`; `cat` (several files, a missing one reported in order with the output around it, a directory, binary data through short reads and writes); `ls` (directories with a slash, UTF-8 names, missing directory, failing `readdir`); `mkdir`, `rmdir`, `rm` (never a directory) and `mv` (never over an existing file), each carrying on after a failure, syncing once and reporting a failed sync; `ps` (aligned columns, unknown state); `font` (lists `sys:fonts`, sends a whole font file or none to stdout's console, paths, missing files and directories, a console that refuses it or has no fonts); `init` (no shell without a display; with one, `screens koracli`, started again as it ends until it ends within a second three times in a row (a run that lasts starts the count again), and its exit code; a manager that cannot start) |
| `demos_test.c` | The demos, with the test standing in for a framebuffer (host memory), the clock (`uptime_us`, which `koraos.h` leaves to the test under `LIBK_HOST_TEST`), threads (run to completion when created) and child programs (recorded). `gfxdemo`: gradient and colour fills inside the picture's width, no framebuffer. `termdemo`: its escape sequence stream is byte for byte the one of the original `write()`-per-piece version, in a few dozen writes. `jobdemo`: the result line (cores, times, two decimals of speedup, "1 core"), one job then one per core, bands adding up, the picture on its own pixels, copied by a stand-in screen manager at the damage, inside its width, Enter arriving as the manager's message and replied, the screen closed at Enter; `gfxdemo` ending when the manager has ended, with no request sent to it; `gfxdemo palette`: a 320x200 indexed screen, its bands drawn before the first palette and never damaged, a palette a frame that turns the hues, no manager; libscreen's indexed screens as gfxdemo uses them (VGA's palette to begin with, colours past 256 refused, colours from the palette itself, a resize that stays indexed, none on a 32-bit screen); `gfxdemo modes`: from a mode by name, its circle round in its pixels' shape, square and back, the next screen open before the last closes, round to the first, an unknown name; a job that cannot start, usage. `pindemo`: rounds and flags of each worker, one line per worker in one write, a worker on the wrong core or killed, a worker that cannot start, the defaults on four and two cores, bad specs, worker mode |
| `condemo_test.c` | `condemo` with the console library built as user programs build it (the libc's headers). As a console handler: the program spawned in the background with condemo's stdin and its port for stdout and stderr, write packets answered with their length and drawn (a newline starts a line), reads refused, every packet replied and the port deleted, a program that cannot start. The two-window demo: its report line, the left console's blue screen, DEC box, 16 colours, attributes and cursor where it reported it, the right console filling its window and clipped at it, frames, and no pixel drawn anywhere else; no framebuffer, a 16-bit one, a screen too small |
| `cp_test.c` | The actual `cp`, on file streams: short reads and writes, an existing destination refused and left untouched, a refused write leaving a partial destination, a failing sync, missing and directory sources, usage; both files closed and one sync on every path |
| `screens_test.c` | The screen manager (`src/screens.c`) on the fake kernel, the display host memory with padding that must stay untouched: requests (sizes in range, rows as long as the width), damage, Meta+M, keys and mouse events as messages, closing, lending, the pointer; screens of their own size scaled to the display (whole factors, a fractional one, larger than the display, centred between black bands), damage scaled to the display's pixels, resizing (refused sizes, another program's request, a screen behind), and mouse positions in the screen's pixels; indexed screens (pixels and indexes both, no palette or short rows refused; each byte its palette's colour, scaled and pixel for pixel, a new palette shown at once without damage, another program's refused, a 32-bit screen has none, an indexed screen stays one when resized, its palette kept, a palette changed behind the front screen shown when it comes to front); pixels that are not square (whole blocks of the display's, or as large as fits, the mouse in them, the shape kept when resized, shapes out of range refused, the modes' sizes on displays from 1024x768 to 1920x1200); a screen's keys sent to another screen's program (`SCREEN_KEYS`: refused ids, the mouse kept, a key bringing that screen to front but not a modifier or a release, closing either screen) |
| `tone_test.c` | The `tone` tool (`src/tone.c`) on a fake sound device that keeps what it is given: 440 Hz for half a second in blocks (its edges counted), square waves of whole frames checked frame by frame on both channels (1000, 8000 and 12000 Hz), a write stopped short as a break does it, no sound device (QEMU, virt), `tone info`'s rate, queue and outputs (the jack, HDMI, both), and usage (out of range, not a number) |
| `display_test.c` | The `display` tool over EDIDs built in the test (a 1920x1200 monitor, an HDMI television; the kernel's `edid_test.c` checks the decoder on the same): the display's size, the monitor and its modes, no EDID, one that does not decode, `display edid`'s hex, usage, sizes that are not one, and `display WxH` and `display full` on the kernel console, which has no screen to size |

## Fonts

```bash
tests/run-font-tests.py
```

Checks `scripts/bdf2psf.py`, the BDF to PSF2 converter: a small BDF made in
the test (a glyph's box placed by its offsets and clipped, a glyph with no
code point left out, two bytes a row, the Unicode table), BDFs it refuses,
and each vendored Spleen font converted bit for bit, the same twice.

## Console fd check

```bash
tests/check-console-fds.py
```

Programs reach the console through `stdin`, `stdout` and `stderr`, never
through `read(0, ...)` or `write(1, ...)`; the check scans `src/*.c` for a
literal 0, 1 or 2 as the fd.

## On QEMU

Kora's smoke test runs the programs on QEMU (`tests/run-qemu-smoke.py`
there): a change it should cover gets its step in a kora branch of the same
name as this one's. This repository's CI runs the tests above and builds the
programs; kora's system workflow runs the rest.
