#!/bin/sh
# Packs CEdev (32-bit) as a second initramfs the kernel unpacks over its own:  sh web/initrd.sh CEdev-linux-i686.tar.gz OUT
set -e
TAR=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
mkdir -p "$2"; OUT=$(cd "$2" && pwd)
R=$(mktemp -d)
mkdir -p "$R/opt" "$R/etc"
tar xzf "$TAR" -C "$R/opt"
printf 'export CEDEV=/opt/CEdev\nexport PATH=$PATH:/opt/CEdev/bin:/opt/CEdev/binutils/bin\n' > "$R/etc/profile"
(cd "$R" && find . | cpio -o -H newc -R 0:0 | xz -9 --check=crc32 -T0) > "$OUT/cedev.cpio.xz"
rm -rf "${R:?}"
ls -l "$OUT/cedev.cpio.xz"
