#define _GNU_SOURCE
/*
 * fnacl_faccessat_hook.c — 飞牛私有 pseudo-fd 兼容层（增强版）
 *
 * 背景
 * ----
 * 飞牛把私有权限语义塞进伪 dirfd：
 *   faccessat(-21586, struct_ptr, mode, flags)  // libnperm: 按指定 uid/groups 做 R/W/X 权限检查
 *   faccessat(-21582, path, 0, flags)           // libtrimacl is_support_trimacl(): 探测 trimacl 支持
 *   unlinkat(-7125, "vol1/1000/music/x", 0)      // 参数是路径字符串（相对根）
 *   renameat2 / statx / utimensat 类似
 *
 * libnperm 的 -21586 结构体布局（已对照 libnperm.so 反汇编核实）：
 *   +0  : const char *path       路径字符串指针
 *   +8  : uint32_t uflags        私有标志位
 *   +12 : uint32_t uid           要检查的目标用户 uid
 *   +16 : uint32_t ngroups       附加组个数（无附加组数组时为 0 或 0x80 标志）
 *   +24 : uint32_t *groups_ptr   附加组 gid 数组指针
 *
 * 原版 hook 的问题
 * --------------
 * 原版只把 struct 里的 path 解出来，以进程自身 root 身份调普通 faccessat：
 *   1) 没注入该 hook 的进程（如 baidu.netdisk）直接 syscall，内核返回 EBADF(9)，
 *      导致百度网盘对所有文件夹报“文件夹没有写权限”；
 *   2) 注入了的进程以 root 身份检查，普通用户的私有目录会被误判为可写。
 *
 * 本版做法
 * ------
 * 对 -21586/-21579/-21577：解析结构体取 path/uid/groups，在当前 OS 线程内通过原生
 * syscall 临时切换 setgroups/setfsgid/setfsuid（Linux 凭据 per-thread 隔离），调用内核
 * faccessat 并带 AT_EACCESS（确保按 fsuid 而非 real uid 检查），随后立刻恢复原线程凭据。
 * 全程用互斥锁保护自身调用，切凭据期间不调用 malloc/dlsym/NSS。
 *
 * 编译：
 *   aarch64-linux-gnu-gcc -shared -fPIC -O2 -o fnacl_faccessat_hook.so \
 *       fnacl_faccessat_hook.c -ldl -lpthread
 */

#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <pwd.h>
#include <grp.h>
#include <time.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <linux/stat.h>

#define FNACL_PATH_MAX 4096

/* 飞牛 libnperm / libtrimacl 私有伪 dirfd 常量 */
#define MAGIC_DFD_NPERM_ACCESS      (-21586)
#define MAGIC_DFD_TRIMACL_SUPPORT   (-21582)
#define MAGIC_DFD_NPERM_GETPERM     (-21579)
#define MAGIC_DFD_NPERM_MAYDELETE   (-21577)

#ifndef SYS_faccessat2
#define SYS_faccessat2 439
#endif
#ifndef SYS_setfsuid
#define SYS_setfsuid 151
#define SYS_setfsgid 152
#define SYS_setgroups 159
#define SYS_getgroups 158
#endif

#ifndef NGROUPS_MAX
#define NGROUPS_MAX 65536
#endif

struct nperm_access_req {
	const char *path;      /* +0 */
	uint32_t uflags;       /* +8 */
	uint32_t uid;          /* +12 */
	uint32_t ngroups;      /* +16 */
	const uint32_t *gids;  /* +24 */
};

typedef int (*faccessat_fn)(int, const char *, int, int);
typedef int (*unlinkat_fn)(int, const char *, int);
typedef int (*renameat2_fn)(int, const char *, int, const char *, unsigned int);
typedef int (*statx_fn)(int, const char *, int, unsigned int, struct statx *);
typedef int (*utimensat_fn)(int, const char *, const struct timespec *, int);

static pthread_mutex_t perm_lock = PTHREAD_MUTEX_INITIALIZER;

static int logging_enabled(void)
{
	static int cached = -1;
	if (cached < 0) {
		const char *v = getenv("FNACL_LOG");
		cached = (v && (v[0] == '1' || v[0] == 'y' || v[0] == 'Y'));
	}
	return cached;
}

static void dbg(const char *fn, int dfd, const char *real, int ret, int err)
{
	FILE *f;
	if (!logging_enabled())
		return;
	f = fopen("/tmp/fnacl.log", "a");
	if (!f)
		return;
	fprintf(f, "%s dfd=%d real=%s ret=%d errno=%d\n",
		fn, dfd, real ? real : "(null)", ret, err);
	fclose(f);
}

/* 负伪 dirfd（排除 AT_FDCWD == -100） */
static int is_fake_dfd(int dfd)
{
	return dfd < 0 && dfd != AT_FDCWD;
}

static int looks_like_ptr(const char *p)
{
	uint64_t v;
	if (!p)
		return 0;
	memcpy(&v, p, sizeof(v));
	return v > 0x10000ULL && v < 0x0001000000000000ULL;
}

static const char *to_abs(const char *s)
{
	static __thread char buf[FNACL_PATH_MAX];
	if (!s)
		return NULL;
	if (s[0] == '/')
		return s;
	if (strlen(s) + 2 > sizeof(buf))
		return s;
	buf[0] = '/';
	strncpy(buf + 1, s, sizeof(buf) - 2);
	buf[sizeof(buf) - 1] = 0;
	return buf;
}

/* 非 faccessat 的伪 dirfd 调用，第 2 参数固定是路径字符串 */
static const char *resolve_plain(const char *p)
{
	return to_abs(p);
}

/* 通用负 dirfd 兜底：尝试解析 libnperm struct 或直接字符串 */
static const char *resolve_faccessat_fallback(const char *p)
{
	const char *inner;
	if (!p)
		return p;
	if (p[0] == '/')
		return p;
	if (looks_like_ptr(p)) {
		inner = *(const char * const *)p;
		if (inner && inner[0] == '/')
			return to_abs(inner);
	}
	return to_abs(p);
}

/* ---------------- 目标 uid 的用户组缓存（仅在未切凭据时访问） ---------------- */

#define CACHE_SLOTS 128
#define CACHE_TTL_SEC 30
#define MAX_CHECK_GROUPS 128

struct group_cache_entry {
	uint32_t uid;
	time_t ts;
	uint32_t ngids;
	gid_t gids[MAX_CHECK_GROUPS];
};

static struct group_cache_entry g_cache[CACHE_SLOTS];
static uint32_t g_cache_next;

static uint32_t load_groups_for_uid(uint32_t uid, gid_t *out, uint32_t cap)
{
	time_t now = time(NULL);
	for (int i = 0; i < CACHE_SLOTS; i++) {
		if (g_cache[i].uid == uid && g_cache[i].ngids > 0 &&
		    now - g_cache[i].ts < CACHE_TTL_SEC) {
			uint32_t n = g_cache[i].ngids < cap ? g_cache[i].ngids : cap;
			memcpy(out, g_cache[i].gids, n * sizeof(gid_t));
			return n;
		}
	}

	struct passwd pwd, *pw = NULL;
	char buf[4096];
	if (getpwuid_r((uid_t)uid, &pwd, buf, sizeof(buf), &pw) != 0 || !pw)
		return 0;

	gid_t tmp[MAX_CHECK_GROUPS];
	int ng = MAX_CHECK_GROUPS;
	if (getgrouplist(pw->pw_name, (gid_t)pwd.pw_gid, tmp, &ng) == -1)
		ng = MAX_CHECK_GROUPS;
	if (ng < 1)
		return 0;

	int slot = (int)(g_cache_next++ % CACHE_SLOTS);
	g_cache[slot].uid = uid;
	g_cache[slot].ts = now;
	g_cache[slot].ngids = (uint32_t)ng;
	memcpy(g_cache[slot].gids, tmp, (size_t)ng * sizeof(gid_t));

	uint32_t n = (uint32_t)ng < cap ? (uint32_t)ng : cap;
	memcpy(out, tmp, n * sizeof(gid_t));
	return n;
}

/*
 * 以目标 uid 身份检查 path 的 mode（R_OK/W_OK/X_OK 组合）。
 * 返回 0 表示允许，-1 表示拒绝（errno 已设置）。
 */
static int check_access_as(uint32_t uid, const char *path, int mode,
			   int ng_from_req, const uint32_t *gids_from_req)
{
	gid_t t_gids[MAX_CHECK_GROUPS];
	gid_t target_gids[MAX_CHECK_GROUPS];
	int t_ng = 0;
	long orig_fsuid, orig_fsgid;
	long rc = -1;
	int saved_errno = EACCES;

	pthread_mutex_lock(&perm_lock);

	orig_fsuid = syscall(SYS_setfsuid, (long)-1);
	orig_fsgid = syscall(SYS_setfsgid, (long)-1);
	t_ng = (int)syscall(SYS_getgroups, (long)MAX_CHECK_GROUPS, t_gids);

	/* 组装目标用户的 fsgid 与附加组 */
	uint32_t n_target = 0;
	gid_t target_fsgid = (gid_t)uid;
	struct passwd pwd, *pw = NULL;
	char pwbuf[1024];

	/* 注意：getpwuid_r 在切凭据前已完成于 load_groups_for_uid；这里只在必要时查主 gid */
	if (ng_from_req > 0 && ng_from_req <= MAX_CHECK_GROUPS && gids_from_req) {
		n_target = (uint32_t)ng_from_req;
		memcpy(target_gids, gids_from_req, n_target * sizeof(gid_t));
	} else {
		n_target = load_groups_for_uid(uid, target_gids, MAX_CHECK_GROUPS);
	}
	/* 主 gid 取 groups 列表第一个（或 getgrouplist 首项）；权限判定主要依赖 fsuid + group_info */
	if (n_target > 0)
		target_fsgid = target_gids[0];
	(void)pwd; (void)pw; (void)pwbuf;

	if (uid != 0) {
		gid_t fallback_gid[1];
		const void *grp_arg;
		fallback_gid[0] = (gid_t)uid;
		grp_arg = n_target > 0 ? (const void *)target_gids : (const void *)fallback_gid;
		syscall(SYS_setgroups, (long)(n_target > 0 ? n_target : 1), grp_arg);
		syscall(SYS_setfsgid, (long)target_fsgid);
		syscall(SYS_setfsuid, (long)uid);
		/* 若切换失败（调用者非 root），退回当前 euid 检查避免提权绕过 */
		long cur_fsuid = syscall(SYS_setfsuid, (long)-1);
		if (cur_fsuid != (long)uid) {
			syscall(SYS_setfsuid, orig_fsuid);
			syscall(SYS_setfsgid, orig_fsgid);
			if (t_ng >= 0)
				syscall(SYS_setgroups, (long)t_ng, t_gids);
			goto check_current;
		}
	}

	{
		/* 直接发内核 faccessat syscall（arm64: 48 或 439），带 AT_EACCESS 使用 fsuid/fsgid */
		long krc = syscall(SYS_faccessat2, AT_FDCWD, path, mode & 7, AT_EACCESS);
		if (krc == 0) {
			rc = 0;
			saved_errno = 0;
		} else {
			rc = -1;
			saved_errno = errno;
		}
	}

	syscall(SYS_setfsuid, orig_fsuid);
	syscall(SYS_setfsgid, orig_fsgid);
	if (t_ng >= 0)
		syscall(SYS_setgroups, (long)t_ng, t_gids);

	pthread_mutex_unlock(&perm_lock);
	if (rc != 0)
		errno = saved_errno;
	else
		errno = saved_errno;
	return (int)rc;

check_current:
	{
		long krc = syscall(SYS_faccessat2, AT_FDCWD, path, mode & 7, AT_EACCESS);
		rc = (krc == 0) ? 0 : -1;
		saved_errno = (krc == 0) ? 0 : errno;
	}
	pthread_mutex_unlock(&perm_lock);
	errno = saved_errno;
	return (int)rc;
}

/* ---------------- faccessat ---------------- */

int faccessat(int dfd, const char *pathname, int mode, int flags)
{
	static faccessat_fn real;
	const char *real_path;
	int ret, saved;

	if (!real)
		real = (faccessat_fn)dlsym(RTLD_NEXT, "faccessat");

	if (!is_fake_dfd(dfd))
		return real(dfd, pathname, mode, flags);

	/* 1. libtrimacl is_support_trimacl(-21582, path, 0, flags)：返回 0 表示支持 trimacl */
	if (dfd == MAGIC_DFD_TRIMACL_SUPPORT) {
		real_path = pathname ? pathname : "";
		ret = real(AT_FDCWD, real_path, 0, 0);
		saved = errno;
		dbg("faccessat", dfd, real_path, ret, saved);
		errno = saved;
		return ret;
	}

	/* 2. libnperm trim_access / check_perm(-21586, struct_ptr, mode, flags) */
	if (dfd == MAGIC_DFD_NPERM_ACCESS &&
	    pathname && (uintptr_t)pathname > 0x10000ULL) {
		struct nperm_access_req req;
		memcpy(&req, pathname, sizeof(req));
		if (req.path && req.path[0]) {
			real_path = to_abs(req.path);
			ret = check_access_as(req.uid, real_path, mode,
					      (int)req.ngroups, req.gids);
			saved = errno;
			dbg("faccessat_nperm", dfd, real_path, ret, saved);
			errno = (ret == 0) ? 0 : (saved ? saved : EACCES);
			return ret;
		}
	}

	/* 3. libnperm trim_get_perm(-21579)：返回允许的权限位掩码（R=4,W=2,X=1，非负值） */
	if (dfd == MAGIC_DFD_NPERM_GETPERM &&
	    pathname && (uintptr_t)pathname > 0x10000ULL) {
		struct nperm_access_req req;
		memcpy(&req, pathname, sizeof(req));
		if (req.path && req.path[0]) {
			real_path = to_abs(req.path);
			int perm = 0;
			if (check_access_as(req.uid, real_path, 4, (int)req.ngroups, req.gids) == 0)
				perm |= 4;
			if (check_access_as(req.uid, real_path, 2, (int)req.ngroups, req.gids) == 0)
				perm |= 2;
			if (check_access_as(req.uid, real_path, 1, (int)req.ngroups, req.gids) == 0)
				perm |= 1;
			dbg("faccessat_getperm", dfd, real_path, perm, 0);
			errno = 0;
			return perm;
		}
	}

	/* 4. libnperm trim_may_delete(-21577)：近似按目录写权限（W_OK）判定 */
	if (dfd == MAGIC_DFD_NPERM_MAYDELETE &&
	    pathname && (uintptr_t)pathname > 0x10000ULL) {
		struct nperm_access_req req;
		memcpy(&req, pathname, sizeof(req));
		if (req.path && req.path[0]) {
			real_path = to_abs(req.path);
			ret = check_access_as(req.uid, real_path, 2, (int)req.ngroups, req.gids);
			saved = errno;
			dbg("faccessat_maydelete", dfd, real_path, ret, saved);
			errno = saved;
			return ret;
		}
	}

	/* 5. 其他伪 dirfd 兜底：沿用原版路径解析，避免返回 EBADF */
	real_path = resolve_faccessat_fallback(pathname);
	mode &= 7;
	flags &= (AT_SYMLINK_NOFOLLOW | AT_EACCESS | AT_EMPTY_PATH);
	ret = real(AT_FDCWD, real_path, mode, flags);
	saved = errno;
	dbg("faccessat", dfd, real_path, ret, saved);
	errno = saved;
	return ret;
}

/* ---------------- unlinkat ---------------- */

int unlinkat(int dfd, const char *pathname, int flags)
{
	static unlinkat_fn real;
	const char *real_path;
	int ret, saved;

	if (!real)
		real = (unlinkat_fn)dlsym(RTLD_NEXT, "unlinkat");

	if (!is_fake_dfd(dfd))
		return real(dfd, pathname, flags);

	real_path = resolve_plain(pathname);
	ret = real(AT_FDCWD, real_path, flags);
	saved = errno;
	dbg("unlinkat", dfd, real_path, ret, saved);
	errno = saved;
	return ret;
}

/* ---------------- renameat2 ---------------- */

int renameat2(int olddfd, const char *oldname,
	      int newdfd, const char *newname, unsigned int flags)
{
	static renameat2_fn real;
	const char *n;
	char obuf[FNACL_PATH_MAX];
	int ret, saved;

	if (!real)
		real = (renameat2_fn)dlsym(RTLD_NEXT, "renameat2");

	if (!is_fake_dfd(olddfd) && !is_fake_dfd(newdfd))
		return real(olddfd, oldname, newdfd, newname, flags);

	snprintf(obuf, sizeof(obuf), "%s", resolve_plain(oldname) ?: "");
	n = resolve_plain(newname);

	ret = real(AT_FDCWD, obuf, AT_FDCWD, n, flags);
	saved = errno;
	dbg("renameat2", olddfd, n, ret, saved);
	errno = saved;
	return ret;
}

/* ---------------- statx ---------------- */

int statx(int dfd, const char *pathname, int flags, unsigned int mask,
	  struct statx *statxbuf)
{
	static statx_fn real;
	const char *real_path;
	int ret, saved;

	if (!real)
		real = (statx_fn)dlsym(RTLD_NEXT, "statx");

	if (!is_fake_dfd(dfd))
		return real(dfd, pathname, flags, mask, statxbuf);

	real_path = resolve_plain(pathname);
	ret = real(AT_FDCWD, real_path, flags, mask, statxbuf);
	saved = errno;
	dbg("statx", dfd, real_path, ret, saved);
	errno = saved;
	return ret;
}

/* ---------------- utimensat ---------------- */

int utimensat(int dfd, const char *pathname, const struct timespec times[2],
	      int flags)
{
	static utimensat_fn real;
	const char *real_path;
	int ret, saved;

	if (!real)
		real = (utimensat_fn)dlsym(RTLD_NEXT, "utimensat");

	if (!is_fake_dfd(dfd))
		return real(dfd, pathname, times, flags);

	real_path = resolve_plain(pathname);
	ret = real(AT_FDCWD, real_path, times, flags);
	saved = errno;
	dbg("utimensat", dfd, real_path, ret, saved);
	errno = saved;
	return ret;
}
