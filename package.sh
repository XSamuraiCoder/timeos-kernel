#!/bin/sh
# package.sh MODROOT BZIMAGE RELEASE UTSVERSION OUTDIR - the tpm packages of a built kernel:
#   linux  the kernel and its modules        kvm  the KVM modules of that same kernel
# (a .tpm is a gzipped tar of PKGINFO, files/ and scripts/)
set -e
MR=$1; BZ=$2; KV=$3; UTS=$4; OUT=$5
PV=7.3.8-r2
W=$(mktemp -d); L=$W/linux; K=$W/kvm
M=files/usr/lib/modules/$KV
mkdir -p "$L/files/boot/timeos" "$L/files/usr/lib/modules" "$L/scripts" "$K/$M/kernel" "$K/scripts"
cp "$BZ" "$L/files/boot/timeos/vmlinuz"; echo "$UTS" > "$L/files/boot/timeos/version"; echo "$KV" > "$L/files/boot/timeos/release"
cp -a "$MR/lib/modules/$KV" "$L/files/usr/lib/modules/"
rm -f "$L/$M/build" "$L/$M/source"
# move the KVM modules (and irqbypass, which only KVM uses) out of the kernel package
for d in arch/x86/kvm virt/lib; do
  [ -d "$L/$M/kernel/$d" ] || continue
  mkdir -p "$K/$M/kernel/${d%/*}"; mv "$L/$M/kernel/$d" "$K/$M/kernel/$d"
done
[ -n "$(find "$K" -name 'kvm-intel.ko*')" ] || { echo "package.sh: no KVM modules were built"; exit 1; }
printf 'name=linux\nversion=%s\ndesc="the timeOS kernel %s (with the file system time machine) and its modules"\ndepends=""\n' "$PV" "$KV" > "$L/PKGINFO"
printf 'name=kvm\nversion=%s\ndesc="KVM hardware virtualization for the timeOS kernel %s (Intel and AMD)"\ndepends="linux"\n' "$PV" "$KV" > "$K/PKGINFO"
printf '#!/bin/sh\ndepmod -a %s 2>/dev/null\necho "kernel %s installed - it is used once it has a boot entry"\n' "$KV" "$KV" > "$L/scripts/post-install"
printf '#!/bin/sh\ndepmod -a %s 2>/dev/null\n[ "$(uname -r)" = %s ] && { modprobe kvm_intel 2>/dev/null || modprobe kvm_amd 2>/dev/null; }\nexit 0\n' "$KV" "$KV" > "$K/scripts/post-install"
chmod 755 "$L/scripts/post-install" "$K/scripts/post-install"
for p in linux kvm; do tar -C "$W/$p" --owner=0 --group=0 --numeric-owner -czf "$OUT/$p-$PV.tpm" PKGINFO files scripts; done
rm -rf "$W"
