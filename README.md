# timeOS kernel

Linux 7.3.8 plus the timeOS file system time machine (`timemachine7.c`, hooked in by `patch_kernel7.py`).
The base configuration is Fedora's (`fedora7-x86_64.config`), with `kernel.config` and `kernel7.config` on top.

GitHub Actions builds it (`build.sh`); the result is the `timeos-kernel` artifact of a run.

**Experimental:** it compiles, but the time machine has not been tested on a booted 7.x kernel.
Keep a working kernel in your boot menu.

Licence: GPL-2.0, as the Linux kernel.
