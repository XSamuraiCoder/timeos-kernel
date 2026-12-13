# timeOS, 64-bit, in the browser (trial)

QEMU compiled to WebAssembly ([ktock/qemu-wasm](https://github.com/ktock/qemu-wasm), GPL-2.0, a patched
[QEMU](https://www.qemu.org/)) boots a 64-bit timeOS with BusyBox. The workflow builds both, boots them in
headless Chromium and prints how long booting and building a CE program take.

The page must be cross-origin isolated (COOP and COEP headers), because QEMU uses threads.

The toolchains are in a system image (`image.sh`), a squashfs disk timeOS mounts.

With the system image, the shell is tosh, made by XSamuraiCoder: GNU bash 5.3 (GPL-3.0-or-later) with
builtins that draw icons, pictures and charts. Its source is in `tosh/`. The icons in `tosh/fonts` include
Google's Material Icons (Apache-2.0).
