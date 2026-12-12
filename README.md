# KoraOS userland

The programs every KoraOS system has: `init`, the screen manager `screens`,
`newcon`, the file tools (`ls`, `cat`, `cp`, `mv`, `rm`, `mkdir`, `rmdir`,
`ps`, `echo`), `display`, `font`, `tone`, the demos (`gfxdemo`, `condemo`,
`termdemo`, `jobdemo`, `pindemo`, `hello`), the console fonts (Spleen, in
`third_party/spleen`, converted to PSF2 by `scripts/bdf2psf.py`) and the
volume's own files (`fsroot/`).

It is one component of [kora](https://github.com/kora-os/kora), which builds
the whole system: work there, where this repository is the `userland`
submodule beside `kernel`, `koracli` and the emulators.

## Building

Programs build with the kernel's SDK (`cmake/koraos-sdk.cmake` in
[kora-os/kernel](https://github.com/kora-os/kernel)); `KORAOS_KERNEL` names a
kernel checkout, by default the sibling `../kernel`:

```sh
cmake -S . -B build -DKORAOS_KERNEL=../kernel
cmake --build build
cmake --install build --prefix stage     # bin/, fonts/, s/, README.TXT...
```

## Tests

```sh
tests/run-tests.sh          # host tests of the programs (ASan/UBSan)
tests/run-font-tests.py     # the BDF to PSF2 converter
tests/check-console-fds.py  # programs use stdin/stdout/stderr, not fds 0-2
```

The programs are tested on QEMU by kora's smoke test.

## License

GPL-3.0-or-later, as KoraOS. Spleen is under the BSD 2-Clause license
(`third_party/spleen`).
