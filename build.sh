#!/bin/sh
# Linux 7.3.8 with the timeOS file system time machine. Result in out/. Installs nothing.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
V=7.3.8; W=$HERE/work; OUT=$HERE/out
mkdir -p "$W" "$OUT/modroot"; cd "$W"
# ccache keeps every compiled file, so a run that was cut off is not wasted. A fixed build date lets it match.
if command -v ccache >/dev/null; then
  mkdir -p "$W/ccbin"; ln -sf "$(command -v ccache)" "$W/ccbin/gcc"; PATH=$W/ccbin:$PATH
  export KBUILD_BUILD_TIMESTAMP="2026-12-09 00:00:00 UTC" KBUILD_BUILD_USER=timeos KBUILD_BUILD_HOST=build
  ccache -M 4G; ccache -z
fi
wget -q https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-$V.tar.xz
sha256sum -c "$HERE/linux.sha256"
tar -xJf linux-$V.tar.xz; rm linux-$V.tar.xz; cd linux-$V
git init -q; git add -A fs include drivers/bluetooth/btusb_main.c; git -c user.name=build -c user.email=build@localhost commit -qm base
python3 "$HERE/patch_kernel7.py" . "$HERE"
make -s defconfig
scripts/kconfig/merge_config.sh -m -O . .config "$HERE/fedora7-x86_64.config" "$HERE/kernel.config" "$HERE/kernel7.config" >/dev/null
scripts/config -e DEBUG_INFO_NONE -d DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT -d DEBUG_INFO_DWARF4 -d DEBUG_INFO_DWARF5 -d DEBUG_INFO_BTF \
  -d LOCALVERSION_AUTO --set-str LOCALVERSION "-timeos-kvm" --set-str SYSTEM_TRUSTED_KEYS "" --set-str SYSTEM_REVOCATION_KEYS ""
make -s olddefconfig
grep -q '^CONFIG_NTFS3_FS=y' .config && grep -q '^CONFIG_HYPERV_NET=y' .config || { echo "timeOS options missing from .config"; exit 1; }
for o in KVM=m KVM_INTEL=m KVM_AMD=m MODULE_SIG_KEY_TYPE_RSA=y; do   # fail now, not after two hours
  grep -q "^CONFIG_$o\$" .config || { echo "CONFIG_$o missing from .config"; exit 1; }
done
make -j"$(nproc)" LOCALVERSION= bzImage modules
KV=$(make -s LOCALVERSION= kernelrelease)
make -s LOCALVERSION= INSTALL_MOD_PATH="$OUT/modroot" INSTALL_MOD_STRIP=1 modules_install
rm -f "$OUT/modroot/lib/modules/$KV/build"
cp arch/x86/boot/bzImage "$OUT/vmlinuz-$KV"; cp .config "$OUT/config-$KV"; cp System.map Module.symvers "$OUT/"
echo "$KV" > "$OUT/release"
sh "$HERE/package.sh" "$OUT/modroot" arch/x86/boot/bzImage "$KV" "$(sed -n 's/.*UTS_VERSION "\(.*\)"/\1/p' include/generated/utsversion.h)" "$OUT"
tar -C "$OUT" -I 'zstd -T0' -cf "$OUT/modules-$KV.tar.zst" modroot; rm -rf "$OUT/modroot"
(cd "$OUT" && sha256sum * > SHA256SUMS); ls -lh "$OUT"
