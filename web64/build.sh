#!/bin/sh
# A small 64-bit timeOS kernel with BusyBox in it, for QEMU compiled to WebAssembly.
#   sh web64/build.sh [WORK]     result: WORK/bzImage
set -e
HERE=$(cd "$(dirname "$0")" && pwd); WEB="$HERE/../web"
W=${1:-$HERE/../work-web64}; mkdir -p "$W"; W=$(cd "$W" && pwd); cd "$W"
V=7.3.8
[ -f linux-$V.tar.xz ] || curl -fsSL -O https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-$V.tar.xz
sha256sum -c "$HERE/../linux.sha256"
[ -f busybox ] || curl -fsSL -o busybox https://busybox.net/downloads/binaries/1.35.0-x86_64-linux-musl/busybox
echo "6e123e7f3202a8c1e9b1f94d8941580a25135382b99e8d3e34fb858bba311348  busybox" | sha256sum -c -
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
dir /root 755 0 0
dir /root/project 755 0 0
dir /system 755 0 0
file /etc/profile $WEB/profile 644 0 0
nod /dev/console 600 0 0 c 5 1
file /bin/busybox $W/busybox 755 0 0
slink /bin/sh busybox 777 0 0
file /bin/tm $WEB/tm 755 0 0
file /init $HERE/init 755 0 0
L
cd linux-$V
make -s ARCH=x86_64 tinyconfig
scripts/config -e 64BIT
for o in TTY PRINTK SERIAL_8250 SERIAL_8250_CONSOLE BINFMT_ELF BINFMT_SCRIPT BLK_DEV_INITRD RD_ZSTD KERNEL_ZSTD PROC_FS SYSFS \
         BLOCK BLK_DEV VIRTIO_BLK MISC_FILESYSTEMS SQUASHFS SQUASHFS_ZSTD PCI VIRTIO_MENU VIRTIO_PCI NETDEVICES NETWORK_FILESYSTEMS NET_9P NET_9P_VIRTIO 9P_FS DEVTMPFS TMPFS SHMEM FUTEX EPOLL SIGNALFD TIMERFD EVENTFD POSIX_TIMERS MULTIUSER FILE_LOCKING UNIX NET INET; do
  scripts/config -e $o
done
scripts/config -d SMP -e EMBEDDED --set-str INITRAMFS_SOURCE "$W/initramfs.list" --set-str LOCALVERSION "-timeos-web" -d LOCALVERSION_AUTO
# tinyconfig builds for size, which costs a lot on an emulated processor: build for speed instead, with the
# full memory allocator, and without the guards against processor flaws the emulator doesn't have.
scripts/config -d CC_OPTIMIZE_FOR_SIZE -e CC_OPTIMIZE_FOR_PERFORMANCE -d SLUB_TINY -d CPU_MITIGATIONS
make -s ARCH=x86_64 olddefconfig
make -s ARCH=x86_64 -j"$(nproc)" LOCALVERSION= bzImage
cp arch/x86/boot/bzImage "$W/bzImage"
ls -l "$W/bzImage"
