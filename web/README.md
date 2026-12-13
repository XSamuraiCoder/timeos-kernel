# timeOS in the browser

A small 32-bit timeOS kernel that runs in [v86](https://github.com/copy/v86), an x86 PC written in WebAssembly, with
BusyBox for commands, the time machine (`tm timeline`, `tm undo`) and, as a second initramfs, the CE C Toolchain
built for 32-bit x86 in `/opt/CEdev`.

GitHub Actions builds it (`.github/workflows/web.yml`): `bzImage` and `cedev.cpio.xz` are the `timeos-web` artifact of
a run. The run boots them and compiles a calculator program inside the machine.

CEdev comes from `cedev/i686.sh` on the `CEdev` branch of
[custom-TI-toolchains](https://github.com/XSamuraiCoder/custom-TI-toolchains). v86 can't run 64-bit programs, so
CEdev's own Linux release wouldn't start.

## Credits

- [Linux](https://kernel.org) (GPL-2.0), with timeOS's time machine.
- [BusyBox](https://busybox.net) (GPL-2.0): the commands.
- [v86](https://github.com/copy/v86) by copy and others (BSD-2-Clause), with [SeaBIOS](https://www.seabios.org) (LGPL-3.0): the PC it runs on.
- The [CE C/C++ Toolchain](https://github.com/CE-Programming/toolchain) by the CE Programming team (LGPL-3.0), with
  [llvm-project](https://github.com/CE-Programming/llvm-project) (Apache-2.0 with LLVM exceptions),
  [binutils](https://github.com/CE-Programming/binutils-gdb) (GPL-3.0) and GNU make (GPL-3.0).
