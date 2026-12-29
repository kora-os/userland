# Agent Handbook: userland

KoraOS's base programs, one component of kora-os/kora (a submodule there,
beside `kernel`, `koracli` and the emulators). The kernel's handbook
(`kernel/AGENTS.md`) describes the system they run on.

- `src/*.c`: one program each, built with the kernel's SDK
  (`koraos_add_program` in `CMakeLists.txt`; `LIBS koraos_screen` for
  programs on screens). Register a new program there.
- Programs use `stdin`, `stdout` and `stderr`, never fds 0, 1 and 2
  (`tests/check-console-fds.py`), and flush `stdout` before the console
  changes hands.
- `tests/*_test.c` include the program they test and run on the host against
  the kernel's libc and fake kernel (`tests/run-tests.sh`, with
  `KORAOS_KERNEL`, default `../kernel`).
- `fsroot/` is copied to the volume's root; fonts go to `fonts/` (sys:fonts).
- A change the smoke test should cover gets its step in kora
  (`tests/run-qemu-smoke.py`), in a branch of the same name as this one's.
- Follow the clang-flavored C style of the kernel: four-space indent,
  same-line braces, snake_case.
- Tests: `tests/README.md` (program tests, fonts, the fd check).

## The programs

- init (`src/init.c`) runs `screens koracli` with a display (no shell
  without one) and starts it again when it ends.
- The screen manager is `src/screens.c`; its clients use the kernel's
  `user/libscreen` (`screen_open`, `screen_damage`, `screen_event`,
  `screen_gone`). Neither side writes into the other's memory (no MMU to
  catch it): a screen's pixels are its program's, which the manager only
  reads; keys are the manager's messages on the screen's port. Meta+M is its
  hotkey. It draws into the display's buffer not shown and flips
  (`update()`): a damage that comes while the last flip waits is replied to
  at the next frame, so programs' pixels are read only while they wait; keep
  it so, and draw the pointer alone (on the buffer shown, as a frame begins)
  without reading them. It keeps the mouse pointer, drawn over the front screen (hidden by
  typing), and sends mouse events at its position. A screen is the
  display's size or its own (`screen_open_size`, `screen_resize`,
  `SCREEN_RESIZE`): the manager scales the front one to the display (aspect
  kept, centred between black bands, a whole factor when it fits twice), and
  gives mouse positions in the screen's pixels (`tests/screens_test.c`).
  An indexed screen brings `indexes` and a `palette` instead of `pixels`;
  the manager looks each byte up as it copies it (`show()`), and
  `SCREEN_PALETTE` copies the whole screen again when it is in front.
  `SCREEN_SHAPE` gives a screen pixels that are not square, as the PCs'
  modes have (the kernel's `user/libscreen/modes.c`): `fit()` scales them by
  whole blocks of nearly that shape when they fill most of the display, else
  to fill it.
- `newcon` opens a console on a screen of its own (the kernel's
  `user/libscreen/console.c`); `condemo` draws libconsole's consoles in
  windows; `display` shows the display's size and the monitor's EDID and
  sizes the console's screen (`display WxH`, `display full`); `font` sends
  a font to the console; `tone` plays a square wave on the sound device.
- The fonts in `sys:fonts` are Spleen's BDFs (`third_party/spleen`,
  `PROVENANCE.md`), converted to PSF2 by `scripts/bdf2psf.py` at build time.
