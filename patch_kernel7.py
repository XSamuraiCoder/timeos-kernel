#!/usr/bin/env python3
"""Adds the timeOS file system time machine to a Linux 7.3 git checkout.  Usage: patch_kernel.py KERNEL_DIR HERE

Each patched kernel file is rebuilt from the pristine git version + the edits below, and written only if the
result differs from what is on disk - so changing an edit here re-patches cleanly, and unchanged files keep
their timestamps (make then recompiles only what really changed)."""
import sys, shutil, os, filecmp, subprocess
K, HERE = sys.argv[1], sys.argv[2]

def write_if_changed(dst, text):
    if os.path.exists(dst) and open(dst).read() == text:
        return
    open(dst, "w").write(text)
    print("updated", os.path.relpath(dst, K))

def sync(src, dst):
    src, dst = os.path.join(HERE, src), os.path.join(K, dst)
    if os.path.exists(dst) and filecmp.cmp(src, dst, shallow=False):
        return
    shutil.copyfile(src, dst)
    print("updated", os.path.relpath(dst, K))

def pristine(rel):
    return subprocess.run(["git", "-C", K, "show", "HEAD:" + rel], check=True, capture_output=True, text=True).stdout

def patch(rel, edits):
    s = pristine(rel)
    for old, new in edits:
        assert s.count(old) == 1, (rel, old[:60], s.count(old))
        s = s.replace(old, new)
    i = s.index("#include")
    s = s[:i] + "#include <linux/timemachine.h>\n" + s[i:]
    write_if_changed(os.path.join(K, rel), s)

sync("timemachine7.c", "fs/timemachine.c")
sync("timemachine.h", "include/linux/timemachine.h")

# every hook may refuse with -EPERM (protected path); each sits before any lock of the operation is taken
patch("fs/namei.c", [
    # vfs_create
    ("\terror = dir->i_op->create(idmap, dir, dentry, mode);\n",
     "\terror = tm_pre_create(dentry, false);\n\tif (error)\n\t\treturn error;\n"
     "\terror = dir->i_op->create(idmap, dir, dentry, mode);\n"),
    # lookup_open: open(O_CREAT) - how shells and editors create files
    ("\terror = dir_inode->i_op->create(idmap, dir_inode, dentry, mode);\n",
     "\terror = tm_pre_create(dentry, false);\n\tif (error)\n\t\tgoto out_dput;\n"
     "\terror = dir_inode->i_op->create(idmap, dir_inode, dentry, mode);\n"),
    # vfs_mkdir (7.x: failures leave through err, which ends the creation)
    ("\tde = dir->i_op->mkdir(idmap, dir, dentry, mode);\n",
     "\terror = tm_pre_create(dentry, true);\n\tif (error)\n\t\tgoto err;\n"
     "\tde = dir->i_op->mkdir(idmap, dir, dentry, mode);\n"),
    # vfs_unlink
    ("\tinode_lock(target);\n\tif (IS_SWAPFILE(target))\n\t\terror = -EPERM;\n\telse if (is_local_mountpoint(dentry))",
     "\terror = tm_pre_remove(dentry);\n\tif (error)\n\t\treturn error;\n"
     "\tinode_lock(target);\n\tif (IS_SWAPFILE(target))\n\t\terror = -EPERM;\n\telse if (is_local_mountpoint(dentry))"),
    # vfs_rmdir
    ("\tdget(dentry);\n\tinode_lock(dentry->d_inode);\n\n\terror = -EBUSY;\n\tif (is_local_mountpoint(dentry) ||",
     "\terror = tm_pre_remove(dentry);\n\tif (error)\n\t\treturn error;\n"
     "\tdget(dentry);\n\tinode_lock(dentry->d_inode);\n\n\terror = -EBUSY;\n\tif (is_local_mountpoint(dentry) ||"),
    # vfs_rename
    ("\terror = may_delete_dentry(rd->mnt_idmap, old_dir, old_dentry, is_dir);\n\tif (error)\n\t\treturn error;\n",
     "\terror = may_delete_dentry(rd->mnt_idmap, old_dir, old_dentry, is_dir);\n\tif (error)\n\t\treturn error;\n"
     "\terror = tm_pre_rename(old_dentry, new_dentry);\n\tif (error)\n\t\treturn error;\n"),
])
patch("fs/read_write.c", [
    # vfs_write
    ("\t\tcount =  MAX_RW_COUNT;\n\tfile_start_write(file);\n\tif (file->f_op->write)\n",
     "\t\tcount =  MAX_RW_COUNT;\n\tret = tm_pre_write(file);\n\tif (ret)\n\t\treturn ret;\n"
     "\tfile_start_write(file);\n\tif (file->f_op->write)\n"),
])
patch("fs/open.c", [
    # do_truncate (also reached by open(O_TRUNC), i.e. "> file")
    ("\tif (length < 0)\n\t\treturn -EINVAL;\n\n\tnewattrs.ia_size = length;",
     "\tif (length < 0)\n\t\treturn -EINVAL;\n\tret = tm_pre_truncate(dentry);\n\tif (ret)\n\t\treturn ret;\n\n"
     "\tnewattrs.ia_size = length;"),
])
# Intel 8087:0a2b rejects Enhanced Setup Synchronous Connection (Invalid HCI Command Parameters),
# so a Bluetooth headset's microphone gets no audio without this quirk
BT = "drivers/bluetooth/btusb_main.c"
old = "\tif (id->driver_info & BTUSB_MARVELL)\n\t\thdev->set_bdaddr = btusb_set_bdaddr_marvell;\n"
s = pristine(BT)
assert s.count(old) == 1, (BT, s.count(old))
write_if_changed(os.path.join(K, BT), s.replace(old,
    "\tif (le16_to_cpu(data->udev->descriptor.idVendor) == 0x8087 &&\n"
    "\t    le16_to_cpu(data->udev->descriptor.idProduct) == 0x0a2b)\n"
    "\t\thci_set_quirk(hdev, HCI_QUIRK_BROKEN_ENHANCED_SETUP_SYNC_CONN);\n\n" + old))

mk = os.path.join(K, "fs/Makefile")
s = open(mk).read()
if "timemachine.o" not in s:
    open(mk, "a").write("obj-y\t\t\t\t+= timemachine.o\n")
print("kernel patched")
