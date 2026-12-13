// SPDX-License-Identifier: GPL-2.0
/*
 * timeOS file system time machine.
 *
 * Every change to the root file system (create, write, truncate, remove, mkdir, rename) is journaled together
 * with the state it replaced, so any change can be undone, redone, rewound by count or time, or just peeked at.
 * Changes made close together by the same command (process group) form one step ("one command = one undo").
 *
 * Control file:  /proc/timemachine         write a command, then read the answer back.
 * State file:    /proc/timemachine_state   read = the whole history as a blob, write = load it back
 *                                          (used at shutdown / boot so history survives a reboot).
 *
 * Permissions.  Every user may write commands (the shell's undo/peek/... talk to the control file), but:
 *  - each change remembers who made it (fsuid); a user other than root only sees, peeks at, restores, undoes and
 *    redoes their own changes - a step that holds someone else's change is refused;
 *  - peek/restore of a file's current content only works for a user allowed to read that file;
 *  - protect/unprotect: root, or the owner of the file or folder;  arm/pause/resume: root only;
 *  - the answer to a command can only be read back by the user who wrote that command (or root).
 * "root" here means CAP_SYS_ADMIN.
 */
#include <linux/fs.h>
#include <linux/fs_struct.h>
#include <linux/file.h>
#include <linux/namei.h>
#include <linux/mount.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>
#include <linux/timekeeping.h>
#include <linux/math64.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/string.h>
#include <linux/init.h>
#include <linux/cred.h>
#include <linux/capability.h>
#include <linux/uidgid.h>
#include <linux/timemachine.h>
#include "internal.h"

#define TM_JMAX     512
#define TM_PATH     256
#define TM_MAXSNAP  (1024 * 1024)
#define TM_GAP_MS   300
#define TM_MARKS    8
#define TM_PROT     16
#define TM_SAVE_MAX (32 * 1024 * 1024)   /* file contents kept in a saved history, at most */

struct tm_state { bool ex, dir, lost; umode_t mode; char *data; size_t size; };
struct tm_ent {
	char path[TM_PATH], path2[TM_PATH];
	char op;                       /* c created, w changed, r removed, m moved (path -> path2), d mkdir */
	u32 grp;
	u64 ms;                        /* wall clock, so ages stay right after a reboot */
	char comm[TASK_COMM_LEN];      /* which program made the change */
	kuid_t uid;                    /* ... and as which user (fsuid) */
	struct tm_state b, a;          /* state before / after (after is captured when undone) */
};
struct tm_mark { char name[24]; s32 pos; };  /* pos = number of applied entries */

static struct tm_mark M[TM_MARKS];
static int nmarks;
static struct tm_ent J[TM_JMAX];
static int jn, jpos;                  /* [0,jpos) applied, [jpos,jn) can be redone */
static u32 grp_cur, grp_seq;
static u64 last_ms;
static pid_t last_pg;
static DEFINE_MUTEX(tm_lock);
static struct task_struct *tm_owner;
static struct vfsmount *tm_mnt;
static struct super_block *tm_sb;
static bool armed;                    /* recording starts when userspace says boot is done: echo arm > /proc/timemachine */
static char *out; static size_t olen, ocap;
static kuid_t out_uid;                /* who may read the answer in `out` */
static bool caller_root;              /* the user running the current command (set under tm_lock in tm_write) */
static kuid_t caller_uid;

/* may the user running the current command see / act on this change? */
static bool mine(const struct tm_ent *e) { return caller_root || uid_eq(e->uid, caller_uid); }

static char P[TM_PROT][TM_PATH];      /* protected files / folders */
static int nprot;
static DEFINE_SPINLOCK(prot_lock);

static u64 tm_now(void) { return ktime_to_ms(ktime_get_real()); }

static void marks_drop_above(int pos)
{
	int i, k = 0;

	for (i = 0; i < nmarks; i++)
		if (M[i].pos <= pos) M[k++] = M[i];
	nmarks = k;
}
static void marks_shift(void)
{
	int i, k = 0;

	for (i = 0; i < nmarks; i++)
		if (--M[i].pos >= 0) M[k++] = M[i];
	nmarks = k;
}

/* ---------------- output buffer ---------------- */
static void oreset(void) { kfree(out); out = NULL; olen = ocap = 0; }
static void oapp(const char *s, size_t n)
{
	if (olen + n + 1 > ocap) {
		size_t nc = (olen + n + 1) * 2;
		char *np = krealloc(out, nc, GFP_KERNEL);

		if (!np)
			return;
		out = np; ocap = nc;
	}
	memcpy(out + olen, s, n);
	olen += n; out[olen] = 0;
}
static __printf(1, 2) void oprintf(const char *fmt, ...)
{
	char tmp[600]; va_list ap; int n;

	va_start(ap, fmt);
	n = vscnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	oapp(tmp, n);
}

/* ---------------- state capture / apply ---------------- */
static void st_free(struct tm_state *s) { kvfree(s->data); memset(s, 0, sizeof(*s)); }

/* deep copy; on allocation failure the copy is marked lost */
static void st_copy(struct tm_state *dst, const struct tm_state *src)
{
	*dst = *src;
	dst->data = NULL;
	if (src->data && src->size) {
		dst->data = kvmalloc(src->size, GFP_KERNEL);
		if (dst->data) memcpy(dst->data, src->data, src->size);
		else { dst->lost = true; dst->size = 0; }
	}
}

static void st_from_path(const struct path *p, struct tm_state *s)
{
	struct inode *ino = d_inode(p->dentry);

	memset(s, 0, sizeof(*s));
	if (!ino)
		return;
	s->ex = true; s->mode = ino->i_mode & 07777;
	if (S_ISDIR(ino->i_mode)) { s->dir = true; return; }
	if (!S_ISREG(ino->i_mode)) { s->lost = true; return; }
	if (i_size_read(ino) > TM_MAXSNAP) { s->lost = true; return; }
	s->size = i_size_read(ino);
	if (s->size) {
		struct file *f = dentry_open(p, O_RDONLY | O_LARGEFILE, current_cred());
		loff_t pos = 0; ssize_t r;

		if (IS_ERR(f)) { s->lost = true; s->size = 0; return; }
		s->data = kvmalloc(s->size, GFP_KERNEL);
		if (!s->data) { fput(f); s->lost = true; s->size = 0; return; }
		r = kernel_read(f, s->data, s->size, &pos);
		fput(f);
		if (r < 0) { kvfree(s->data); s->data = NULL; s->lost = true; s->size = 0; }
		else s->size = r;
	}
}

static void st_from_name(const char *name, struct tm_state *s)
{
	struct path p;

	memset(s, 0, sizeof(*s));
	if (kern_path(name, 0, &p))
		return;
	st_from_path(&p, s);
	path_put(&p);
}

/* the current content of a file is read by the kernel without the usual checks: only hand it to a user who may
 * read the file anyway */
static bool may_read(const char *name)
{
	struct path p; int r;

	if (caller_root)
		return true;
	if (kern_path(name, LOOKUP_FOLLOW, &p))
		return true;                       /* nothing there: nothing to leak */
	r = inode_permission(mnt_idmap(p.mnt), d_inode(p.dentry), MAY_READ);
	path_put(&p);
	return r == 0;
}

/* protect / unprotect: root, or the owner of an existing file or folder */
static bool may_protect(const char *name)
{
	struct path p; bool ok;

	if (caller_root)
		return true;
	if (kern_path(name, 0, &p))
		return false;
	ok = uid_eq(d_inode(p.dentry)->i_uid, caller_uid);
	path_put(&p);
	return ok;
}

static bool exists(const char *name)
{
	struct path p;

	if (kern_path(name, 0, &p))
		return false;
	path_put(&p);
	return true;
}

/* Linux 7.x: the filename_*() calls leave the name to the caller; CLASS() frees it on return */
static int tm_k_rmdir(const char *p)  { CLASS(filename_kernel, n)(p); return filename_rmdir(AT_FDCWD, n); }
static int tm_k_unlink(const char *p) { CLASS(filename_kernel, n)(p); return filename_unlinkat(AT_FDCWD, n); }
static int tm_k_mkdir(const char *p, umode_t mode) { CLASS(filename_kernel, n)(p); return filename_mkdirat(AT_FDCWD, n, mode); }
static int tm_k_rename(const char *from, const char *to)
{
	CLASS(filename_kernel, a)(from);
	CLASS(filename_kernel, b)(to);
	return filename_renameat2(AT_FDCWD, a, AT_FDCWD, b, 0);
}

static void fs_remove(const char *name)
{
	struct path p; bool dir;

	if (kern_path(name, 0, &p))
		return;
	dir = d_is_dir(p.dentry);
	path_put(&p);
	if (dir) tm_k_rmdir(name);
	else tm_k_unlink(name);
}

static void apply_state(const char *name, const struct tm_state *s)
{
	bool there = exists(name);

	if (!s->ex) {
		if (there) fs_remove(name);
		return;
	}
	if (s->dir) {
		if (!there) tm_k_mkdir(name, s->mode);
		return;
	}
	if (s->lost && there)            /* too big to have been saved: leave current content alone */
		return;
	{
		struct file *f = filp_open(name, O_WRONLY | O_CREAT | O_TRUNC | O_LARGEFILE, s->mode ? s->mode : 0644);
		loff_t pos = 0;

		if (IS_ERR(f))
			return;
		if (s->size)
			kernel_write(f, s->data, s->size, &pos);
		filp_close(f, NULL);
	}
}

/* ---------------- journal ---------------- */
static void ent_free(struct tm_ent *e) { st_free(&e->b); st_free(&e->a); }

static struct tm_ent *jnew(const char *path, char op)
{
	struct tm_ent *e; u64 now = tm_now(); pid_t pg = task_pgrp_nr(current);

	if (jn > jpos) {
		while (jn > jpos)
			ent_free(&J[--jn]);               /* a new change drops the redo future */
		marks_drop_above(jpos);
	}
	if (jn == TM_JMAX) {
		ent_free(&J[0]);
		memmove(&J[0], &J[1], sizeof(J[0]) * (TM_JMAX - 1));
		jn--; jpos = jn;
		marks_shift();
	}
	if (!grp_cur || pg != last_pg || now - last_ms > TM_GAP_MS)
		grp_cur = ++grp_seq;
	last_pg = pg; last_ms = now;
	e = &J[jn]; memset(e, 0, sizeof(*e));
	strscpy(e->path, path, TM_PATH);
	e->op = op; e->grp = grp_cur; e->ms = now;
	e->uid = current_fsuid();
	get_task_comm(e->comm, current);
	jn = ++jpos;
	return e;
}

/* only the user's own places are journaled; hidden files/dirs (.cache, .config, .X11-unix ...) are system noise */
static bool tm_tracked(const char *p)
{
	static const char *const roots[] = { "/root/", "/home/", "/etc/", "/srv/", "/opt/", "/usr/local/" };
	size_t i;

	for (i = 0; i < ARRAY_SIZE(roots); i++)
		if (!strncmp(p, roots[i], strlen(roots[i])))
			break;
	if (i == ARRAY_SIZE(roots))
		return false;
	for (; *p; p++)
		if (p[0] == '/' && p[1] == '.')
			return false;
	return true;
}

static bool dpath(struct dentry *d, char *buf)
{
	char *p = dentry_path_raw(d, buf, TM_PATH);

	if (IS_ERR(p))
		return false;
	memmove(buf, p, strlen(p) + 1);
	return true;
}

static bool on_root(struct dentry *d) { return tm_sb && d->d_sb == tm_sb && tm_owner != current; }

/* -EPERM if d is a protected file or lies inside a protected folder */
static int tm_guard(struct dentry *d)
{
	char path[TM_PATH]; int i, r = 0;

	if (!READ_ONCE(nprot) || !on_root(d) || !dpath(d, path))
		return 0;
	spin_lock(&prot_lock);
	for (i = 0; i < nprot; i++) {
		size_t l = strlen(P[i]);

		if (!strncmp(path, P[i], l) && (path[l] == 0 || path[l] == '/')) { r = -EPERM; break; }
	}
	spin_unlock(&prot_lock);
	return r;
}

static bool tm_enter(struct dentry *d)
{
	if (!armed || !on_root(d))
		return false;
	return mutex_trylock(&tm_lock);       /* never wait: the caller may hold directory locks */
}

static void record(struct dentry *d, char op, bool existed, const struct path *known)
{
	char path[TM_PATH]; struct tm_ent *e;

	if (!dpath(d, path) || !tm_tracked(path))
		return;
	if (op == 'w' && jpos > 0 && !strcmp(J[jpos-1].path, path) && J[jpos-1].grp == grp_cur &&
	    tm_now() - last_ms <= TM_GAP_MS && task_pgrp_nr(current) == last_pg) {
		last_ms = tm_now();                 /* same step already holds the original content */
		return;
	}
	e = jnew(path, op);
	if (existed) {
		struct path p;

		if (known) st_from_path(known, &e->b);
		else if (tm_mnt) { p.mnt = tm_mnt; p.dentry = d; st_from_path(&p, &e->b); }
	}
}

int tm_pre_write(struct file *f)
{
	struct dentry *d = f->f_path.dentry;

	if (!S_ISREG(d_inode(d)->i_mode))
		return 0;
	if (tm_guard(d))
		return -EPERM;
	if (!tm_enter(d))
		return 0;
	record(d, 'w', true, &f->f_path);
	mutex_unlock(&tm_lock);
	return 0;
}
int tm_pre_truncate(struct dentry *d)
{
	if (!S_ISREG(d_inode(d)->i_mode))
		return 0;
	if (tm_guard(d))
		return -EPERM;
	if (!tm_enter(d))
		return 0;
	record(d, 'w', true, NULL);
	mutex_unlock(&tm_lock);
	return 0;
}
int tm_pre_create(struct dentry *d, bool dir)
{
	if (tm_guard(d))
		return -EPERM;
	if (!tm_enter(d))
		return 0;
	record(d, dir ? 'd' : 'c', false, NULL);
	mutex_unlock(&tm_lock);
	return 0;
}
int tm_pre_remove(struct dentry *d)
{
	struct inode *ino = d_inode(d);

	if (tm_guard(d))
		return -EPERM;
	if (!ino || !(S_ISREG(ino->i_mode) || S_ISDIR(ino->i_mode)) || !tm_enter(d))
		return 0;
	record(d, 'r', true, NULL);
	mutex_unlock(&tm_lock);
	return 0;
}
int tm_pre_rename(struct dentry *old, struct dentry *new)
{
	struct inode *ino = d_inode(old);
	char op_[TM_PATH], np_[TM_PATH]; struct tm_ent *e;

	if (tm_guard(old) || tm_guard(new))
		return -EPERM;
	if (!ino || !(S_ISREG(ino->i_mode) || S_ISDIR(ino->i_mode)) || !tm_enter(old))
		return 0;
	if (d_inode(new) && S_ISREG(d_inode(new)->i_mode))
		record(new, 'r', true, NULL);             /* the file this rename overwrites */
	if (dpath(old, op_) && dpath(new, np_) && (tm_tracked(op_) || tm_tracked(np_))) {
		e = jnew(op_, 'm');
		strscpy(e->path2, np_, TM_PATH);
	}
	mutex_unlock(&tm_lock);
	return 0;
}

/* ---------------- undo / redo / rewind ---------------- */
/* Steps form one shared stack.  A user other than root may only take back (or bring back) a step made up of their
 * own changes: -2 = the step holds another user's change, *what = the program that made it. */
static bool group_mine(int from, int dir, char *what, size_t max)
{
	u32 g = J[from].grp; int i;

	for (i = from; i >= 0 && i < jn && J[i].grp == g; i += dir)
		if (!mine(&J[i])) { strscpy(what, J[i].comm, max); return false; }
	return true;
}

static int undo_group(char *what, size_t max)
{
	u32 g; int cnt = 0;

	if (jpos == 0)
		return -1;
	if (!group_mine(jpos - 1, -1, what, max))
		return -2;
	g = J[jpos-1].grp;
	while (jpos > 0 && J[jpos-1].grp == g) {
		struct tm_ent *e = &J[--jpos];

		if (!cnt) strscpy(what, e->path, max);
		if (e->op == 'm') {
			if (exists(e->path2))
				tm_k_rename(e->path2, e->path);
		} else {
			st_free(&e->a);
			st_from_name(e->path, &e->a);        /* remember the "after" so redo can restore it */
			apply_state(e->path, &e->b);
		}
		cnt++;
	}
	return cnt;
}
static int redo_group(char *what, size_t max)
{
	u32 g; int cnt = 0;

	if (jpos >= jn)
		return -1;
	if (!group_mine(jpos, 1, what, max))
		return -2;
	g = J[jpos].grp;
	while (jpos < jn && J[jpos].grp == g) {
		struct tm_ent *e = &J[jpos++];

		if (!cnt) strscpy(what, e->path, max);
		if (e->op == 'm')
			tm_k_rename(e->path, e->path2);
		else
			apply_state(e->path, &e->a);
		cnt++;
	}
	return cnt;
}

/* "N" = N steps, "Ns" = N seconds ago; returns false if unparsable */
static bool parse_when(const char *a, int *steps, u64 *ms)
{
	size_t l = strlen(a), i;
	unsigned long v;

	if (!l) return false;
	for (i = 0; i + 1 < l; i++) if (a[i] < '0' || a[i] > '9') return false;
	if (a[l-1] != 's' && (a[l-1] < '0' || a[l-1] > '9')) return false;
	v = simple_strtoul(a, NULL, 10);
	if (a[l-1] == 's') {
		u64 now = tm_now(), back = (u64)v * 1000;
		*steps = 0; *ms = back >= now ? 0 : now - back;
	} else { *steps = v; *ms = 0; }
	return true;
}

/* the moment just before the Nth newest step began */
static u64 steps_to_ms(int steps)
{
	u32 g = 0; int i, count = 0, first = jpos;

	for (i = jpos - 1; i >= 0; i--) {
		if (J[i].grp != g) { if (++count > steps) break; g = J[i].grp; }
		first = i;
	}
	return first < jpos && J[first].ms > 0 ? J[first].ms - 1 : tm_now();
}

static void ago(char *b, size_t n, u64 ms)
{
	u64 now = tm_now();
	/* 32 bits, divided with div_u64: a 32-bit kernel has no 64-bit division to link against */
	u32 s = now > ms ? (u32)div_u64(now - ms, 1000) : 0;

	if (s < 60) scnprintf(b, n, "%us ago", s);
	else if (s < 3600) scnprintf(b, n, "%um%02us ago", s / 60, s % 60);
	else if (s < 86400) scnprintf(b, n, "%uh%02um ago", s / 3600, s / 60 % 60);
	else scnprintf(b, n, "%ud ago", s / 86400);
}

static const char *opname(char op)
{
	return op == 'c' ? "created" : op == 'd' ? "mkdir" : op == 'w' ? "changed" : op == 'r' ? "removed" : "moved";
}

static void cmd_changes(void)
{
	int i, k, from = jn > 25 ? jn - 25 : 0;

	if (!jn && !nmarks) { oprintf("no file changes yet\n"); return; }
	for (i = from; i <= jn; i++) {
		struct tm_ent *e = &J[i]; char ag[24];

		for (k = 0; k < nmarks; k++)
			if (M[k].pos == i) oprintf("  ---- mark: %s ----\n", M[k].name);
		if (i == jn)
			break;
		if (!mine(e))
			continue;
		ago(ag, sizeof(ag), e->ms);
		if (e->op == 'm') oprintf("%s moved    %s -> %s  %s  [%s]\n", i < jpos ? " " : "x", e->path, e->path2, ag, e->comm);
		else oprintf("%s %-8s %-30s %s  [%s]\n", i < jpos ? " " : "x", opname(e->op), e->path, ag, e->comm);
	}
	oprintf("(x = undone; 'redo' brings it back)\n");
}

/* one line per step (= per command), newest first */
static void cmd_timeline(void)
{
	int i = jn - 1, shown = 0;

	if (!jn) { oprintf("no file changes yet\n"); return; }
	while (i >= 0 && shown < 15) {
		u32 g = J[i].grp; int first = i, cnt = 0; char ag[24];

		while (first >= 0 && J[first].grp == g) { first--; cnt++; }
		first++;
		if (!mine(&J[first])) {                 /* another user's step: they see it, you don't */
			oprintf("%s (a step by another user)\n", first < jpos ? " " : "x");
			i = first - 1; shown++;
			continue;
		}
		ago(ag, sizeof(ag), J[first].ms);
		oprintf("%s %-12s [%s] %s %s\n", first < jpos ? " " : "x", ag, J[first].comm, opname(J[first].op),
			J[first].path);
		if (cnt > 1) oprintf("                 ... and %d more change%s in that step\n", cnt - 1, cnt == 2 ? "" : "s");
		i = first - 1; shown++;
	}
	oprintf("(each line is one step: 'undo' takes back the top one; x = undone)\n");
}

/* everything that changed since a moment, one line per file */
static void cmd_since(const char *arg)
{
	int steps, i, j, shown = 0; u64 ms;

	if (!parse_when(arg, &steps, &ms)) { oprintf("since 5m is not supported; use seconds (since 300s) or steps (since 3)\n"); return; }
	if (steps) ms = steps_to_ms(steps);
	for (i = 0; i < jpos; i++) {
		bool later = false;

		if (J[i].ms <= ms || !mine(&J[i]))
			continue;
		for (j = i + 1; j < jpos; j++)
			if (mine(&J[j]) && !strcmp(J[j].path, J[i].path)) { later = true; break; }
		if (later)
			continue;                           /* show each file once, with its latest change */
		if (J[i].op == 'm') oprintf("  moved    %s -> %s\n", J[i].path, J[i].path2);
		else oprintf("  %-8s %s\n", opname(J[i].op), J[i].path);
		shown++;
	}
	if (!shown) oprintf("nothing changed in that time\n");
	else oprintf("(%d file%s; 'rewind' or 'restore FILE when' to go back)\n", shown, shown == 1 ? "" : "s");
}

/* every saved version of one file, newest first: #1 is the version before the latest change */
static void cmd_history(const char *path)
{
	int i, k = 0;

	for (i = jpos - 1; i >= 0; i--) {
		struct tm_ent *e = &J[i]; char ag[24];

		if (!mine(e))
			continue;
		if (e->op == 'm') {
			if (!strcmp(e->path, path) || !strcmp(e->path2, path)) {
				ago(ag, sizeof(ag), e->ms);
				oprintf("      moved %s -> %s  %s  [%s]\n", e->path, e->path2, ag, e->comm);
			}
			continue;
		}
		if (strcmp(e->path, path))
			continue;
		ago(ag, sizeof(ag), e->ms);
		k++;
		oprintf("  #%-3d %-8s %-14s [%s]  before: %s", k, opname(e->op), ag, e->comm,
			!e->b.ex ? "did not exist\n" : e->b.dir ? "a folder\n" : e->b.lost ? "too big to keep\n" : "");
		if (e->b.ex && !e->b.dir && !e->b.lost) oprintf("%zu bytes\n", e->b.size);
	}
	if (!k) oprintf("no history for %s\n", path);
	else oprintf("(peek FILE #N shows the version from before change #N; restore FILE #N brings it back)\n");
}

/* The state of `path` at `when`: "N" steps, "Ns" seconds or "#N" = before the Nth newest change of this file.
 * Fills a private copy (caller frees with st_free). false = bad `when`. */
static bool denied;                            /* state_at: the caller may not read that file */
static bool state_at(const char *path, const char *when, struct tm_state *out_st)
{
	int steps = 0, i; u64 ms = 0;
	struct tm_state cur; const struct tm_state *use = NULL;

	denied = false;
	if (when[0] == '#') {
		int want = simple_strtoul(when + 1, NULL, 10), k = 0;

		if (want < 1) return false;
		for (i = jpos - 1; i >= 0; i--)
			if (J[i].op != 'm' && mine(&J[i]) && !strcmp(J[i].path, path) && ++k == want) { use = &J[i].b; break; }
		if (!use) return false;
	} else {
		if (!parse_when(when, &steps, &ms))
			return false;
		if (steps) ms = steps_to_ms(steps);
		for (i = 0; i < jpos; i++)
			if (J[i].ms > ms && mine(&J[i]) && !strcmp(J[i].path, path) && J[i].op != 'm') { use = &J[i].b; break; }
	}
	if (!use) {                                    /* unchanged since then: the file as it is now */
		if (!may_read(path)) {
			*out_st = (struct tm_state){ .ex = true, .lost = true };
			denied = true;
			return true;
		}
		st_from_name(path, &cur); use = &cur;
	}
	st_copy(out_st, use);                          /* the journal may be reshaped by whoever uses this */
	if (use == &cur) st_free(&cur);
	return true;
}

static void cmd_peek(char *arg)
{
	char *when = strchr(arg, ' '); struct tm_state s;

	if (when) { *when++ = 0; while (*when == ' ') when++; }
	if (!when || !*when || arg[0] != '/' || !state_at(arg, when, &s)) {
		oprintf("peek FILE 30s   show FILE as it was 30 seconds ago\npeek FILE 2     ... 2 steps ago\n"
			"peek FILE #3    ... before its 3rd newest change (see: history FILE)\n");
		return;
	}
	if (denied) oprintf("%s: permission denied\n", arg);
	else if (!s.ex || s.dir) oprintf("%s did not exist (as a file) then\n", arg);
	else if (s.lost) oprintf("(that version was too big to keep)\n");
	else {
		oapp(s.data ? s.data : "", s.size);
		if (s.size && s.data[s.size-1] != '\n') oapp("\n", 1);
	}
	st_free(&s);
}

/* put `path` into state `past` as a step of its own (undoable). Takes ownership of past. */
static void bring_back(const char *path, struct tm_state *past)
{
	struct tm_state now; struct tm_ent *e;

	st_from_name(path, &now);
	grp_cur = 0;
	e = jnew(path, !past->ex ? 'r' : !now.ex ? 'c' : 'w');
	e->b = now;                                    /* ownership moves into the journal */
	apply_state(path, past);
	st_free(past);
}

/* bring ONE file back from the past, leaving everything else alone. The restore is itself a step you can undo. */
static void cmd_restore(char *arg)
{
	char *when = strchr(arg, ' '); struct tm_state past, now;

	if (when) { *when++ = 0; while (*when == ' ') when++; }
	if (!when || !*when || arg[0] != '/' || !state_at(arg, when, &past)) {
		oprintf("restore FILE 30s   put just FILE back the way it was 30 seconds ago\n"
			"restore FILE 2     ... 2 steps ago\nrestore FILE #3    ... before its 3rd newest change (see: history FILE)\n");
		return;
	}
	if (denied) { oprintf("%s: permission denied\n", arg); st_free(&past); return; }
	if (past.dir || past.lost) { oprintf("can't restore that: %s\n", past.dir ? "it is a directory" : "that version was too big to keep"); st_free(&past); return; }
	st_from_name(arg, &now);
	if (now.dir) { oprintf("%s is a directory now\n", arg); st_free(&past); st_free(&now); return; }
	if (past.ex == now.ex && past.size == now.size && (!past.size || !memcmp(past.data, now.data, past.size))) {
		oprintf("%s is already the same as it was then\n", arg);
		st_free(&past); st_free(&now);
		return;
	}
	st_free(&now);
	oprintf(past.ex ? "restored %s from the past. 'undo' takes it back.\n" :
		"%s did not exist then, so it was removed. 'undo' takes it back.\n", arg);
	bring_back(arg, &past);
}

/* removed files that are still gone, newest first */
static void cmd_trash(void)
{
	int i, j, shown = 0;

	for (i = jpos - 1; i >= 0 && shown < 30; i--) {
		struct tm_ent *e = &J[i]; char ag[24]; bool dup = false;

		if (e->op != 'r' || !e->b.ex || !mine(e) || exists(e->path))
			continue;
		for (j = i + 1; j < jpos; j++)
			if (J[j].op == 'r' && !strcmp(J[j].path, e->path)) { dup = true; break; }
		if (dup)
			continue;
		ago(ag, sizeof(ag), e->ms);
		oprintf("  %s%s  removed %s by [%s]%s\n", e->path, e->b.dir ? "/" : "", ag, e->comm,
			e->b.lost ? "  (too big to keep)" : "");
		shown++;
	}
	if (!shown) oprintf("the trash is empty - nothing removed is still missing\n");
	else oprintf("(undelete FILE brings one back without undoing anything else)\n");
}

static void cmd_undelete(const char *arg)
{
	const char *base = strrchr(arg, '/') ? strrchr(arg, '/') + 1 : arg;
	int i, pass; struct tm_state past;

	if (!*base) { oprintf("undelete FILE   (see: trash)\n"); return; }
	for (pass = 0; pass < 2; pass++)            /* exact path first, then just the file name */
		for (i = jpos - 1; i >= 0; i--) {
			struct tm_ent *e = &J[i]; const char *eb = strrchr(e->path, '/') + 1;

			if (e->op != 'r' || !e->b.ex || !mine(e) || (pass ? strcmp(eb, base) : strcmp(e->path, arg)) || exists(e->path))
				continue;
			if (e->b.lost) { oprintf("%s was too big to keep, sorry\n", e->path); return; }
			{
				char path[TM_PATH];

				strscpy(path, e->path, sizeof(path));
				st_copy(&past, &e->b);
				bring_back(path, &past);
				if (exists(path)) oprintf("brought back %s. 'undo' removes it again.\n", path);
				else oprintf("could not bring back %s - its folder is gone too; undelete the folder first\n", path);
			}
			return;
		}
	oprintf("nothing called %s in the trash (see: trash)\n", base);
}

/* ---------------- protect ---------------- */
static void cmd_protect(const char *arg, bool on)
{
	int i, k;

	if (arg[0] != '/' || strlen(arg) >= TM_PATH) { oprintf("protect FILE|FOLDER   refuse every change until 'unprotect'\n"); return; }
	if (!may_protect(arg)) {
		oprintf("%s: only its owner or root can %s it\n", arg, on ? "protect" : "unprotect");
		return;
	}
	spin_lock(&prot_lock);
	for (i = 0; i < nprot; i++)
		if (!strcmp(P[i], arg)) break;
	if (on && i == nprot && nprot < TM_PROT) { strscpy(P[nprot], arg, TM_PATH); WRITE_ONCE(nprot, nprot + 1); k = 1; }
	else if (on) k = i < nprot ? 2 : 3;
	else if (i < nprot) { for (; i + 1 < nprot; i++) memcpy(P[i], P[i+1], TM_PATH); WRITE_ONCE(nprot, nprot - 1); k = 4; }
	else k = 5;
	spin_unlock(&prot_lock);
	switch (k) {
	case 1: oprintf("protected %s - changes are refused (Operation not permitted) until 'unprotect %s'\n", arg, arg); break;
	case 2: oprintf("%s is already protected\n", arg); break;
	case 3: oprintf("too many protected paths (max %d)\n", TM_PROT); break;
	case 4: oprintf("%s can be changed again\n", arg); break;
	default: oprintf("%s was not protected\n", arg);
	}
}
static void cmd_protected(void)
{
	int i;

	if (!nprot) { oprintf("nothing is protected. try:  protect hello.txt\n"); return; }
	for (i = 0; i < nprot; i++)
		oprintf("  %s\n", P[i]);
}

/* named save points for the whole file system */
static void cmd_mark(const char *name)
{
	int i;

	if (!*name || strlen(name) >= sizeof(M[0].name) || strchr(name, ' ')) { oprintf("mark NAME   (one word, up to 23 characters)\n"); return; }
	for (i = 0; i < nmarks; i++)
		if (!strcmp(M[i].name, name)) break;
	if (i == nmarks) {
		if (nmarks == TM_MARKS) { oprintf("too many marks (max %d); each name is reusable\n", TM_MARKS); return; }
		nmarks++;
	}
	strscpy(M[i].name, name, sizeof(M[i].name));
	M[i].pos = jpos;
	oprintf("marked '%s' - 'goto %s' returns the whole file system to this moment\n", name, name);
}
static void cmd_marks(void)
{
	int i;

	if (!nmarks) { oprintf("no marks. try:  mark before-experiment\n"); return; }
	for (i = 0; i < nmarks; i++)
		oprintf("  %-23s %s\n", M[i].name, M[i].pos == jpos ? "(you are here)" : M[i].pos < jpos ? "in the past" : "in the (undone) future");
}
static void cmd_goto(const char *name)
{
	int i, steps = 0, r = 0; char w[TM_PATH];

	for (i = 0; i < nmarks; i++)
		if (!strcmp(M[i].name, name)) break;
	if (i == nmarks) { oprintf("no mark called '%s' (see: marks)\n", name); return; }
	while (jpos > M[i].pos && (r = undo_group(w, sizeof(w))) >= 0) steps++;
	while (r != -2 && jpos < M[i].pos && (r = redo_group(w, sizeof(w))) >= 0) steps++;
	if (r == -2) {
		oprintf("stopped after %d step%s: the next step holds a change by another user ([%s]) - only root can "
			"take that back\n", steps, steps == 1 ? "" : "s", w);
		return;
	}
	oprintf(steps ? "went to '%s' (%d step%s). Undone steps stay available with 'redo' or 'goto'.\n" : "already at '%s'\n",
		name, steps, steps == 1 ? "" : "s");
}

static void cmd_rewind(const char *arg)
{
	int steps, done = 0; u64 ms; char last[TM_PATH] = "";

	if (!*arg) {
		oprintf("rewind N     undo the last N steps at once\nrewind 30s   put every file back the way it was 30 seconds ago\n");
		return;
	}
	if (!parse_when(arg, &steps, &ms) || (steps == 0 && arg[strlen(arg)-1] != 's')) {
		oprintf("rewind: expected N or Ns, e.g. rewind 3  or  rewind 30s\n");
		return;
	}
	while (jpos > 0) {
		char w[TM_PATH]; int r;
		if (steps > 0 ? done >= steps : J[jpos-1].ms <= ms) break;
		r = undo_group(w, sizeof(w));
		if (r == -2) {
			oprintf("stopped: the next step back holds a change by another user ([%s]) - only root can take that back\n", w);
			break;
		}
		if (r < 0) break;
		strscpy(last, w, sizeof(last)); done++;
	}
	if (!done) oprintf("nothing to rewind\n");
	else oprintf("rewound %d step%s (back to before: %s). 'redo' goes forward again.\n", done, done == 1 ? "" : "s", last);
}

/* ---------------- /proc/timemachine ---------------- */
static ssize_t tm_write(struct file *f, const char __user *ubuf, size_t len, loff_t *pos)
{
	char *line, what[TM_PATH]; int n;
	size_t count = len;                     /* report the whole write as consumed, or writers retry forever */

	if (len == 0 || len > 1023)
		return -EINVAL;
	line = memdup_user_nul(ubuf, len);
	if (IS_ERR(line))
		return PTR_ERR(line);
	while (len && (line[len-1] == '\n' || line[len-1] == '\r')) line[--len] = 0;

	mutex_lock(&tm_lock);
	tm_owner = current;                     /* our own file operations must not be journaled */
	oreset();
	caller_root = capable(CAP_SYS_ADMIN);
	caller_uid = current_fsuid();
	out_uid = caller_uid;
	if (!caller_root && (!strcmp(line, "arm") || !strcmp(line, "pause") || !strcmp(line, "resume"))) {
		oprintf("%s: only root can do that\n", line);
	} else if (!strcmp(line, "arm")) {
		tm_mnt = current->fs->root.mnt;     /* the root as it is now: the disk after switch_root, or RAM */
		tm_sb = current->fs->root.dentry->d_sb;
		armed = true;
		oprintf("time machine armed: recording changes under /root /home /etc /srv /opt /usr/local\n");
	} else if (!strcmp(line, "pause") || !strcmp(line, "resume")) {
		armed = line[0] == 'r';                 /* tpm pauses recording around installs: it has its own undo */
		oprintf("time machine %s\n", armed ? "recording" : "paused");
	} else if (!strcmp(line, "undo")) {
		n = undo_group(what, sizeof(what));
		if (n == -2) oprintf("the last step holds a change by another user ([%s]) - only root can undo it\n", what);
		else if (n < 0) oprintf("nothing to undo\n");
		else oprintf("undone: %s%s\n", what, n > 1 ? " (and the rest of that step)" : "");
	} else if (!strcmp(line, "redo")) {
		n = redo_group(what, sizeof(what));
		if (n == -2) oprintf("the next step holds a change by another user ([%s]) - only root can redo it\n", what);
		else if (n < 0) oprintf("nothing to redo\n");
		else oprintf("redone: %s%s\n", what, n > 1 ? " (and the rest of that step)" : "");
	} else if (!strcmp(line, "changes")) cmd_changes();
	else if (!strcmp(line, "timeline")) cmd_timeline();
	else if (!strcmp(line, "trash")) cmd_trash();
	else if (!strcmp(line, "protected")) cmd_protected();
	else if (!strcmp(line, "marks")) cmd_marks();
	else if (!strncmp(line, "rewind", 6)) cmd_rewind(line[6] ? line + 7 : "");
	else if (!strncmp(line, "peek ", 5)) cmd_peek(line + 5);
	else if (!strncmp(line, "restore ", 8)) cmd_restore(line + 8);
	else if (!strncmp(line, "history ", 8)) cmd_history(line + 8);
	else if (!strncmp(line, "undelete ", 9)) cmd_undelete(line + 9);
	else if (!strncmp(line, "protect ", 8)) cmd_protect(line + 8, true);
	else if (!strncmp(line, "unprotect ", 10)) cmd_protect(line + 10, false);
	else if (!strncmp(line, "since ", 6)) cmd_since(line + 6);
	else if (!strncmp(line, "mark ", 5)) cmd_mark(line + 5);
	else if (!strncmp(line, "goto ", 5)) cmd_goto(line + 5);
	else oprintf("commands: undo redo rewind since timeline changes history peek restore trash undelete\n"
		     "          mark goto marks protect unprotect protected\n");
	grp_cur = 0;                             /* the next user change starts a fresh step */
	tm_owner = NULL;
	mutex_unlock(&tm_lock);
	kfree(line);
	return count;
}

static ssize_t tm_read(struct file *f, char __user *ubuf, size_t len, loff_t *pos)
{
	ssize_t r;

	mutex_lock(&tm_lock);
	if (uid_eq(current_fsuid(), out_uid) || capable(CAP_SYS_ADMIN))
		r = simple_read_from_buffer(ubuf, len, pos, out ? out : "", olen);
	else
		r = 0;                              /* the last answer belongs to another user */
	mutex_unlock(&tm_lock);
	return r;
}

static const struct proc_ops tm_pops = {
	.proc_write = tm_write,
	.proc_read = tm_read,
	.proc_lseek = default_llseek,
};

/* ---------------- /proc/timemachine_state: save / load the whole history ----------------
 * Format (native endian, same machine): header, marks, protected paths, then per entry a tm_dent followed by the
 * before- and after-contents.  /etc is not kept: it comes fresh from the system image on every boot. */
#define TM_MAGIC1 0x31534d54u                  /* "TMS1": entries without the user (loaded as root's) */
#define TM_MAGIC  0x32534d54u                  /* "TMS2": each entry also holds the uid that made it */
struct tm_dhdr { u32 magic, n, pos, grp_seq, nmarks, nprot; };
struct tm_dst { u8 ex, dir, lost, pad; u32 mode; u64 size; };
struct tm_dent { char path[TM_PATH], path2[TM_PATH], comm[TASK_COMM_LEN]; u8 op, pad[3]; u32 grp; u64 ms; struct tm_dst b, a;
		 u32 uid, pad2; };
#define TM_DENT1_SIZE offsetof(struct tm_dent, uid)   /* size of a TMS1 entry */
struct tm_blob { char *buf; size_t len, cap; bool wrote; };

static bool blob_reserve(struct tm_blob *bl, size_t n)
{
	if (bl->len + n > bl->cap) {
		size_t nc = max(bl->cap * 2, bl->len + n + 4096);
		char *nb = kvmalloc(nc, GFP_KERNEL);

		if (!nb)
			return false;
		if (bl->buf) memcpy(nb, bl->buf, bl->len);
		kvfree(bl->buf);
		bl->buf = nb; bl->cap = nc;
	}
	return true;
}
static bool blob_put(struct tm_blob *bl, const void *p, size_t n)
{
	if (!blob_reserve(bl, n))
		return false;
	memcpy(bl->buf + bl->len, p, n);
	bl->len += n;
	return true;
}

static bool kept(const struct tm_ent *e)
{
	return strncmp(e->path, "/etc/", 5) && (e->op != 'm' || strncmp(e->path2, "/etc/", 5));
}

static bool st_put(struct tm_blob *bl, struct tm_dst *d, const struct tm_state *s, size_t *budget)
{
	memset(d, 0, sizeof(*d));
	d->ex = s->ex; d->dir = s->dir; d->lost = s->lost; d->mode = s->mode;
	if (s->data && s->size) {
		if (s->size > *budget) d->lost = 1;
		else { d->size = s->size; *budget -= s->size; }
	}
	return true;
}

static int tm_dump(struct tm_blob *bl)
{
	static int before[TM_JMAX + 1];             /* before[i] = how many kept entries precede entry i */
	struct tm_dhdr h = { .magic = TM_MAGIC, .grp_seq = grp_seq };
	size_t budget = TM_SAVE_MAX; int i;

	for (i = 0; i < jn; i++)
		before[i + 1] = before[i] + kept(&J[i]);
	h.n = before[jn]; h.pos = before[jpos]; h.nmarks = nmarks; h.nprot = nprot;
	if (!blob_put(bl, &h, sizeof(h)))
		return -ENOMEM;
	for (i = 0; i < nmarks; i++) {
		struct tm_mark m = M[i];

		m.pos = before[m.pos];
		if (!blob_put(bl, &m, sizeof(m)))
			return -ENOMEM;
	}
	if (nprot && !blob_put(bl, P, sizeof(P[0]) * nprot))
		return -ENOMEM;
	for (i = 0; i < jn; i++) {
		struct tm_ent *e = &J[i]; struct tm_dent d;

		if (!kept(e))
			continue;
		memset(&d, 0, sizeof(d));
		memcpy(d.path, e->path, TM_PATH); memcpy(d.path2, e->path2, TM_PATH); memcpy(d.comm, e->comm, TASK_COMM_LEN);
		d.op = e->op; d.grp = e->grp; d.ms = e->ms;
		d.uid = from_kuid(&init_user_ns, e->uid);
		st_put(bl, &d.b, &e->b, &budget);
		st_put(bl, &d.a, &e->a, &budget);
		if (!blob_put(bl, &d, sizeof(d)) ||
		    (d.b.size && !blob_put(bl, e->b.data, d.b.size)) ||
		    (d.a.size && !blob_put(bl, e->a.data, d.a.size)))
			return -ENOMEM;
	}
	return 0;
}

static bool st_get(const char **p, const char *end, const struct tm_dst *d, struct tm_state *s)
{
	memset(s, 0, sizeof(*s));
	s->ex = d->ex; s->dir = d->dir; s->lost = d->lost; s->mode = d->mode & 07777;
	if (!d->size)
		return true;
	if (d->size > TM_MAXSNAP || d->size > end - *p)
		return false;
	s->data = kvmalloc(d->size, GFP_KERNEL);
	if (!s->data)
		return false;
	memcpy(s->data, *p, d->size);
	s->size = d->size; *p += d->size;
	return true;
}

static int tm_load(const char *p, size_t len)
{
	const char *end = p + len; struct tm_dhdr h; u32 i; size_t dsize;

	if (len < sizeof(h))
		return -EINVAL;
	memcpy(&h, p, sizeof(h)); p += sizeof(h);
	dsize = h.magic == TM_MAGIC1 ? TM_DENT1_SIZE : sizeof(struct tm_dent);
	if ((h.magic != TM_MAGIC && h.magic != TM_MAGIC1) || h.n > TM_JMAX || h.pos > h.n || h.nmarks > TM_MARKS || h.nprot > TM_PROT)
		return -EINVAL;
	while (jn) ent_free(&J[--jn]);
	jpos = 0; nmarks = 0;
	if (h.nmarks * sizeof(M[0]) > end - p)
		return -EINVAL;
	memcpy(M, p, h.nmarks * sizeof(M[0])); p += h.nmarks * sizeof(M[0]);
	for (i = 0; i < h.nmarks; i++) {
		M[i].name[sizeof(M[i].name) - 1] = 0;
		if (M[i].pos < 0 || M[i].pos > h.n) return -EINVAL;
	}
	if (h.nprot * sizeof(P[0]) > end - p)
		return -EINVAL;
	spin_lock(&prot_lock);
	memcpy(P, p, h.nprot * sizeof(P[0]));
	for (i = 0; i < h.nprot; i++) P[i][TM_PATH - 1] = 0;
	nprot = h.nprot;
	spin_unlock(&prot_lock);
	p += h.nprot * sizeof(P[0]);
	for (i = 0; i < h.n; i++) {
		struct tm_dent d; struct tm_ent *e = &J[i];

		if (dsize > end - p)
			goto bad;
		memset(&d, 0, sizeof(d));                       /* TMS1: uid stays 0 = root */
		memcpy(&d, p, dsize); p += dsize;
		memset(e, 0, sizeof(*e));
		e->uid = make_kuid(&init_user_ns, d.uid);
		if (!uid_valid(e->uid))
			e->uid = GLOBAL_ROOT_UID;
		memcpy(e->path, d.path, TM_PATH); e->path[TM_PATH - 1] = 0;
		memcpy(e->path2, d.path2, TM_PATH); e->path2[TM_PATH - 1] = 0;
		memcpy(e->comm, d.comm, TASK_COMM_LEN); e->comm[TASK_COMM_LEN - 1] = 0;
		e->op = d.op; e->grp = d.grp; e->ms = d.ms;
		jn = i + 1;
		if (!strchr("cwrmd", d.op) || !d.op || !st_get(&p, end, &d.b, &e->b) || !st_get(&p, end, &d.a, &e->a))
			goto bad;
	}
	jpos = h.pos; nmarks = h.nmarks; grp_seq = h.grp_seq; grp_cur = 0; last_ms = 0;
	return 0;
bad:
	while (jn) ent_free(&J[--jn]);
	jpos = 0; nmarks = 0;
	return -EINVAL;
}

static int tms_open(struct inode *inode, struct file *f)
{
	struct tm_blob *bl = kzalloc(sizeof(*bl), GFP_KERNEL);
	int r = 0;

	if (!bl)
		return -ENOMEM;
	if (f->f_mode & FMODE_READ) {
		mutex_lock(&tm_lock);
		r = tm_dump(bl);
		mutex_unlock(&tm_lock);
		if (r) { kvfree(bl->buf); kfree(bl); return r; }
	}
	f->private_data = bl;
	return 0;
}
static ssize_t tms_read(struct file *f, char __user *ubuf, size_t len, loff_t *pos)
{
	struct tm_blob *bl = f->private_data;

	return simple_read_from_buffer(ubuf, len, pos, bl->buf, bl->len);
}
static ssize_t tms_write(struct file *f, const char __user *ubuf, size_t len, loff_t *pos)
{
	struct tm_blob *bl = f->private_data;

	if (bl->len + len > TM_SAVE_MAX + (size_t)TM_JMAX * sizeof(struct tm_dent) + 65536)
		return -EFBIG;
	if (!blob_reserve(bl, len))
		return -ENOMEM;
	if (copy_from_user(bl->buf + bl->len, ubuf, len))
		return -EFAULT;
	bl->len += len; bl->wrote = true;
	return len;
}
static int tms_release(struct inode *inode, struct file *f)
{
	struct tm_blob *bl = f->private_data;

	if (bl->wrote) {
		mutex_lock(&tm_lock);
		if (armed) pr_warn("timemachine: history can only be loaded before 'arm'\n");
		else if (tm_load(bl->buf, bl->len)) pr_warn("timemachine: saved history is damaged, starting fresh\n");
		else pr_info("timemachine: loaded %d saved changes\n", jn);
		mutex_unlock(&tm_lock);
	}
	kvfree(bl->buf);
	kfree(bl);
	return 0;
}

static const struct proc_ops tms_pops = {
	.proc_open = tms_open,
	.proc_read = tms_read,
	.proc_write = tms_write,
	.proc_release = tms_release,
	.proc_lseek = default_llseek,
};

static int __init tm_init(void)
{
	tm_mnt = current->fs->root.mnt;         /* the root file system is the one with a time machine */
	tm_sb = current->fs->root.dentry->d_sb;
	proc_create("timemachine", 0666, NULL, &tm_pops);
	proc_create("timemachine_state", 0600, NULL, &tms_pops);
	pr_info("timemachine: recording changes to the root file system\n");
	return 0;
}
late_initcall(tm_init);
