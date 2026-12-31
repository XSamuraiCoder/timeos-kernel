#!/bin/sh
# package.sh MODROOT BZIMAGE RELEASE UTSVERSION OUTDIR - the tpm package of a built kernel:
#   linux  the kernel and its modules, KVM included; its post-install makes it the "timeOS" boot entry
# (a .tpm is a gzipped tar of PKGINFO, files/ and scripts/)
set -e
MR=$1; BZ=$2; KV=$3; UTS=$4; OUT=$5
PV=7.3.8-r4
HERE=$(cd "$(dirname "$0")" && pwd)
W=$(mktemp -d); L=$W/linux
M=files/usr/lib/modules/$KV
mkdir -p "$L/files/boot/timeos" "$L/files/usr/lib/modules" "$L/scripts"
cp "$BZ" "$L/files/boot/vmlinuz-$KV"; cp "$BZ" "$L/files/boot/timeos/vmlinuz"
echo "$UTS" > "$L/files/boot/timeos/version"; echo "$KV" > "$L/files/boot/timeos/release"
cp -a "$MR/lib/modules/$KV" "$L/files/usr/lib/modules/"
rm -f "$L/$M/build" "$L/$M/source"
[ -n "$(find "$L" -name 'kvm-intel.ko*')" ] || { echo "package.sh: no KVM modules were built"; exit 1; }
printf 'name=linux\nversion=%s\ndesc="the timeOS kernel %s (with the file system time machine and KVM) and its modules"\ndepends=""\n' "$PV" "$KV" > "$L/PKGINFO"
sed "s/@KV@/$KV/" "$HERE/post-install" > "$L/scripts/post-install"
chmod 755 "$L/scripts/post-install"
chmod 755 "$W" "$L" "$L/files"
tar -C "$L" --owner=0 --group=0 --numeric-owner -czf "$OUT/linux-$PV.tpm" PKGINFO files scripts
rm -rf "$W"
