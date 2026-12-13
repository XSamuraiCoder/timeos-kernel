#!/bin/sh
# A small 32-bit timeOS kernel with BusyBox in it, for v86 (an x86 PC in WebAssembly, as on copy.sh).
#   sh web/build.sh [WORK]     result: WORK/bzImage
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
W=${1:-$HERE/../work-web}; mkdir -p "$W"; W=$(cd "$W" && pwd); cd "$W"
V=7.3.8
[ -f linux-$V.tar.xz ] || curl -fsSL -O https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-$V.tar.xz
sha256sum -c "$HERE/../linux.sha256"
[ -f busybox ] || { curl -fsSL -o busybox https://busybox.net/downloads/binaries/1.35.0-i686-linux-musl/busybox; }
echo "27e409705b29937b9a6105038d9c2e3eb8dc3e2c8d606d22872dbde7f47c000f  busybox" | sha256sum -c -
if [ ! -f linux-$V/.patched ]; then
  rm -rf "./linux-7.3.8"; tar -xJf linux-$V.tar.xz
  ( cd linux-$V; git init -q; git add -A fs include; git -c user.name=build -c user.email=build@localhost commit -qm base )
  python3 "$HERE/../patch_kernel7.py" linux-$V "$HERE/.."; touch linux-$V/.patched
fi
cat > initramfs.list <<L
dir /bin 755 0 0
dir /dev 755 0 0
dir /proc 755 0 0
dir /sys 755 0 0
dir /etc 755 0 0
dir /etc/profile.d 755 0 0
file /etc/profile $HERE/profile 644 0 0
nod /dev/console 600 0 0 c 5 1
file /bin/busybox $W/busybox 755 0 0
slink /bin/sh busybox 777 0 0
file /bin/tm $HERE/tm 755 0 0
file /init $HERE/init 755 0 0
L
cd linux-$V
make -s ARCH=i386 tinyconfig
for o in TTY PRINTK SERIAL_8250 SERIAL_8250_CONSOLE BINFMT_ELF BINFMT_SCRIPT BLK_DEV_INITRD RD_XZ RD_ZSTD KERNEL_XZ HIGHMEM4G PROC_FS SYSFS \
         PCI NETDEVICES ETHERNET NET_VENDOR_8390 NE2K_PCI PACKET DEVTMPFS TMPFS SHMEM FUTEX EPOLL SIGNALFD TIMERFD EVENTFD POSIX_TIMERS MULTIUSER FILE_LOCKING UNIX NET INET; do
  scripts/config -e $o
done
scripts/config -d 64BIT -d SMP -e M686 -e EMBEDDED --set-str INITRAMFS_SOURCE "$W/initramfs.list" \
  --set-str LOCALVERSION "-timeos-web" -d LOCALVERSION_AUTO
make -s ARCH=i386 olddefconfig
make -s ARCH=i386 -j"$(nproc)" LOCALVERSION= bzImage
cp arch/x86/boot/bzImage "$W/bzImage"
ls -l "$W/bzImage"
