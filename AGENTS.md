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
