#!/bin/sh
# Packs the 64-bit toolchains (CEdev, the Ndless SDK, spasm-ng) and tosh, with the shared libraries they need,
# as a system image: a squashfs disk timeOS mounts, reading files as they're used. The libraries come from
# the machine this runs on. Needs squashfs-tools.
#   sh web64/image.sh CEdev-Linux.tar.gz ndless-sdk.tar.gz spasm.tar.gz tosh.tar.gz system.img
set -e
CE=$(realpath "$1"); ND=$(realpath "$2"); SP=$(realpath "$3"); TOSH=$(realpath "$4"); OUT=$(realpath -m "$5")
R=$(mktemp -d)
mkdir -p "$R/opt" "$R/etc/profile.d" "$R/bin" "$R/lib64"
for t in "$CE" "$ND" "$SP"; do tar xzf "$t" -C "$R/opt"; done
rm -rf "${R:?}/opt/ndless-sdk/samples" "${R:?}/opt/ndless-sdk/toolchain/install/share"
# Nor what the calculator can't use: GCC's libraries for other processors (the Nspire has an ARM926), and
# the programs for looking inside object files.
find "$R/opt/ndless-sdk/toolchain/install" -type d -path '*/thumb/v[678]*' -prune -exec rm -rf {} +
rm -f "${R:?}"/opt/ndless-sdk/toolchain/install/bin/*-lto-dump "${R:?}"/opt/CEdev/binutils/bin/*-gdb
# Debug data would only take up the machine's memory (the calculator's own libraries are left alone).
find "$R/opt/ndless-sdk" -type f -perm -u+x | while read -r f; do
  if file -b "$f" | grep -q "ELF 64-bit.*x86-64"; then strip "$f"; fi
done
# tosh, the terminal's shell, with what a full-screen shell needs: a user name and the terminal's description.
tar xzf "$TOSH" -C "$R"
# make goes in /usr, which the machine takes from this image.
cp "$(command -v make)" "$R/usr/bin/make"
mkdir -p "$R/etc" "$R/lib/terminfo/x"
echo 'root:x:0:0:root:/root:/usr/bin/tosh' > "$R/etc/passwd"
# Some of the Ndless SDK's tools are bash scripts (tosh is bash), and env is looked for in /usr/bin.
ln -s /usr/bin/tosh "$R/bin/bash"
ln -s /bin/busybox "$R/usr/bin/env"
cp /lib/terminfo/x/xterm-256color "$R/lib/terminfo/x/"
{ find "$R/opt" "$R/bin" "$R/usr/bin" -type f -perm -u+x -exec ldd {} \; 2>/dev/null || true; } | grep -o '/[^ )]*\.so[^ )]*' | sort -u | while read -r lib; do
  case "$lib" in "$R"/*) continue ;; esac
  mkdir -p "$R$(dirname "$lib")"; cp -L "$lib" "$R$lib"
done
printf 'export CEDEV=/opt/CEdev\nexport PATH=$PATH:/opt/CEdev/bin:/opt/CEdev/binutils/bin:/opt/ndless-sdk/bin:/opt/ndless-sdk/toolchain/install/bin:/opt/spasm/bin:/usr/bin\n' > "$R/etc/profile.d/toolchains.sh"
chmod 755 "$R"
mksquashfs "$R" "$OUT" -comp zstd -Xcompression-level 19 -b 131072 -all-root -noappend -no-progress -quiet
rm -rf "${R:?}"
ls -l "$OUT"
