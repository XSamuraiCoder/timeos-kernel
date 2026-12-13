#!/bin/sh
# Packs the official 64-bit CE C Toolchain, with the shared libraries its programs and make need, as an
# initramfs image. The libraries come from the machine this runs on.
#   sh web64/initrd.sh CEdev-Linux.tar.gz OUT.cpio.zst
set -e
TAR=$(realpath "$1"); OUT=$(realpath -m "$2")
R=$(mktemp -d)
mkdir -p "$R/opt" "$R/etc/profile.d" "$R/bin" "$R/lib64"
tar xzf "$TAR" -C "$R/opt"
cp "$(command -v make)" "$R/bin/make"
{ find "$R/opt" "$R/bin" -type f -perm -u+x -exec ldd {} \; 2>/dev/null || true; } | grep -o '/[^ )]*\.so[^ )]*' | sort -u | while read -r lib; do
  case "$lib" in "$R"/*) continue ;; esac
  mkdir -p "$R$(dirname "$lib")"; cp -L "$lib" "$R$lib"
done
printf 'export CEDEV=/opt/CEdev\nexport PATH=$PATH:/opt/CEdev/bin:/opt/CEdev/binutils/bin\n' > "$R/etc/profile.d/cedev.sh"
(cd "$R" && find . | cpio -o -H newc -R 0:0 | zstd -10 -T0 -q) > "$OUT"
rm -rf "${R:?}"
ls -l "$OUT"
