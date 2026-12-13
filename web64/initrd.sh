#!/bin/sh
# Packs the 64-bit toolchains (CEdev, the Ndless SDK, spasm-ng), with the shared libraries their programs and
# make need, as one gzipped initramfs image. The libraries come from the machine this runs on.
#   sh web64/initrd.sh CEdev-Linux.tar.gz ndless-sdk.tar.gz spasm.tar.gz tosh.tar.gz OUT.gz
set -e
CE=$(realpath "$1"); ND=$(realpath "$2"); SP=$(realpath "$3"); TOSH=$(realpath "$4"); OUT=$(realpath -m "$5")
R=$(mktemp -d)
mkdir -p "$R/opt" "$R/etc/profile.d" "$R/bin" "$R/lib64"
for t in "$CE" "$ND" "$SP"; do tar xzf "$t" -C "$R/opt"; done
rm -rf "${R:?}/opt/ndless-sdk/samples" "${R:?}/opt/ndless-sdk/toolchain/install/share"
# Debug data would only take up the machine's memory (the calculator's own libraries are left alone).
find "$R/opt/ndless-sdk" -type f -perm -u+x | while read -r f; do
  if file -b "$f" | grep -q "ELF 64-bit.*x86-64"; then strip "$f"; fi
done
cp "$(command -v make)" "$R/bin/make"
# tosh, the terminal's shell, with what a full-screen shell needs: a user name and the terminal's description.
tar xzf "$TOSH" -C "$R"
mkdir -p "$R/etc" "$R/lib/terminfo/x"
echo 'root:x:0:0:root:/root:/usr/bin/tosh' > "$R/etc/passwd"
cp /lib/terminfo/x/xterm-256color "$R/lib/terminfo/x/"
{ find "$R/opt" "$R/bin" "$R/usr/bin" -type f -perm -u+x -exec ldd {} \; 2>/dev/null || true; } | grep -o '/[^ )]*\.so[^ )]*' | sort -u | while read -r lib; do
  case "$lib" in "$R"/*) continue ;; esac
  mkdir -p "$R$(dirname "$lib")"; cp -L "$lib" "$R$lib"
done
printf 'export CEDEV=/opt/CEdev\nexport PATH=$PATH:/opt/CEdev/bin:/opt/CEdev/binutils/bin:/opt/ndless-sdk/bin:/opt/ndless-sdk/toolchain/install/bin:/opt/spasm/bin\n' > "$R/etc/profile.d/toolchains.sh"
(cd "$R" && find . | cpio -o -H newc -R 0:0 | gzip -9) > "$OUT"
rm -rf "${R:?}"
ls -l "$OUT"
