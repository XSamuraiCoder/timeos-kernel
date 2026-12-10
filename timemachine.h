/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_TIMEMACHINE_H
#define _LINUX_TIMEMACHINE_H
#include <linux/types.h>
struct file;
struct dentry;
/* called before a change to the file system; 0 = go ahead (and it is journaled), -EPERM = the path is protected */
int tm_pre_write(struct file *f);
int tm_pre_truncate(struct dentry *d);
int tm_pre_create(struct dentry *d, bool dir);
int tm_pre_remove(struct dentry *d);
int tm_pre_rename(struct dentry *old, struct dentry *new);
#endif
