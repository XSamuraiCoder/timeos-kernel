# qemu-wasm's 9p server passes its host's error numbers to the guest as if the host were Linux. Emscripten
# numbers them differently ("no such file" is 44, not 2), so the guest couldn't create files in a shared
# folder. This adds the translation.   python3 web64/errno.py QEMU_SOURCE
import sys

LINUX = dict(EPERM=1, ENOENT=2, ESRCH=3, EINTR=4, EIO=5, ENXIO=6, E2BIG=7, ENOEXEC=8, EBADF=9, ECHILD=10,
             EAGAIN=11, ENOMEM=12, EACCES=13, EFAULT=14, EBUSY=16, EEXIST=17, EXDEV=18, ENODEV=19, ENOTDIR=20,
             EISDIR=21, EINVAL=22, ENFILE=23, EMFILE=24, ENOTTY=25, ETXTBSY=26, EFBIG=27, ENOSPC=28, ESPIPE=29,
             EROFS=30, EMLINK=31, EPIPE=32, EDOM=33, ERANGE=34, EDEADLK=35, ENAMETOOLONG=36, ENOLCK=37,
             ENOSYS=38, ENOTEMPTY=39, ELOOP=40, ENODATA=61, EOVERFLOW=75, ENOTSUP=95)
path = sys.argv[1] + "/hw/9pfs/9p-util.h"
text = open(path).read()
old = "#if defined(CONFIG_LINUX) || defined(EMSCRIPTEN)\n"
assert text.count(old) == 1
table = "".join(f"    if (err == {name}) {{ return {number}; }}\n" for name, number in LINUX.items())
open(path, "w").write(text.replace(old, "#if defined(EMSCRIPTEN)\n" + table + "#elif defined(CONFIG_LINUX)\n"))
