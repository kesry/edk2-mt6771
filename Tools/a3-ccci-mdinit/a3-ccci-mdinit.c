/*
 * a3-ccci-mdinit - bring up the MT6771 modem on a Linux (non-Android) userspace.
 *
 * The modem is loaded by LK before this kernel ever runs: LK reads the md1img
 * partition, copies the image into reserved memory and publishes the memory
 * layout as a tag list whose address it puts in /chosen/ccci,modem_info_v2.
 * Everything from here on is AP-side bookkeeping:
 *
 *   1. read  /sys/kernel/ccci/lk_md        what LK reported (fails => DTB lost
 *                                          ccci,modem_info_v2)
 *   2. open  /dev/ccci_monitor             exclusive; closing it stops the modem
 *   3. ioctl CCCI_IOC_DO_START_MD          kernel FSM powers MD1 on
 *   4. poll  /sys/kernel/ccci/boot         until "md1:4" (MD_STATE_READY)
 *   5. open  /dev/ttyC0                    the AT channel, raw bytes
 *   6. bridge it to a PTY                  /dev/ttyGS_modem0
 *
 * Why the PTY: /dev/ttyC0 carries a plain AT byte stream - port_cfg.c gives it
 * PORT_F_WITH_CHAR_NODE without PORT_F_USER_HEADER, so the CCCI header is the
 * driver's business and userspace only sees "AT\r\n" and "OK\r\n". Bridging it
 * to a pty keeps the private protocol on one side of the bridge and lets any
 * ordinary AT tool (chat, picocom, a 3GPP stack) drive the other side.
 *
 * The process name matters: ccci_fsm_ioctl.c:422 only accepts
 * CCCI_IOC_DO_START_MD from current->comm == "ccci_mdinit" and drops the call
 * from anything else with "drop invalid user:%s call MD start ioctl". This
 * binary is therefore installed as /usr/sbin/ccci_mdinit, and it also sets the
 * name itself with PR_SET_NAME in case it is ever run under another name.
 *
 * Usage:
 *   ccci_mdinit                 boot the modem and bridge the AT channel
 *   ccci_mdinit --status        print driver/LK/state, change nothing
 *   ccci_mdinit --no-bridge     boot the modem, keep the AT channel unclaimed
 *   ccci_mdinit --dry-run       check everything, do not touch the modem
 *
 * Exit codes: 0 ok (or "no driver in this kernel"), 1 failure, 2 usage.
 *
 * Build (static, so the image needs no libc beyond the kernel):
 *   aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
 *       -D_GNU_SOURCE -o ccci_mdinit a3-ccci-mdinit.c
 */

/* Keep this tolerant of -D_GNU_SOURCE on the command line: gcc warns about a
 * redefinition and the build uses -Werror. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ ioctl */
/* From drivers/misc/mediatek/eccci/inc/ccci_core.h. The _IO/_IOR macros come
 * from <sys/ioctl.h>, so these stay in step with the kernel automatically. */
#define CCCI_IOC_MAGIC 'C'
#define CCCI_IOC_DO_START_MD  _IO(CCCI_IOC_MAGIC, 13)

/*
 * /sys/kernel/ccci/boot prints ccci_fsm_get_md_state(), i.e. the raw
 * enum MD_STATE from mtk_ccci_common.h:449 - NOT enum MD_STATE_FOR_USER, which
 * is a different numbering used by the CCCI_IOC_GET_MD_STATE ioctl (there READY
 * is 2). Reading the sysfs value with the FOR_USER numbers makes
 * BOOT_WAITING_FOR_HS1 look like READY: the modem was declared ready while it
 * was still waiting for the handshake, and the AT write then failed with
 * -ENODEV because port_dev_write() rejects writes in exactly those two states.
 */
#define MD_STATE_INVALID               0
#define MD_STATE_GATED                 1
#define MD_STATE_BOOT_WAITING_FOR_HS1  2
#define MD_STATE_BOOT_WAITING_FOR_HS2  3
#define MD_STATE_READY                 4
#define MD_STATE_EXCEPTION             5
#define MD_STATE_RESET                 6
#define MD_STATE_WAITING_TO_STOP       7

/* ------------------------------------------------------------------ paths */
#define PATH_VERSION "/sys/kernel/ccci/version"
#define PATH_LK_MD   "/sys/kernel/ccci/lk_md"
#define PATH_BOOT    "/sys/kernel/ccci/boot"
#define PATH_MONITOR "/dev/ccci_monitor"
#define PATH_AT      "/dev/ttyC0"
#define PTY_LINK     "/dev/ttyGS_modem0"

#define WAIT_READY_MS 90000   /* LK already loaded it; power-on is the slow part */
#define POLL_MS       250

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void logmsg(const char *fmt, ...)
{
	va_list ap;

	fputs("ccci_mdinit: ", stderr);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

/* ------------------------------------------------------------- small utils */

/* Read a sysfs/procfs file into buf. Returns length, or -1. */
static ssize_t read_file(const char *path, char *buf, size_t size)
{
	int fd;
	ssize_t n;

	if (size < 2)
		return -1;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	n = read(fd, buf, size - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	/* sysfs attributes usually end with a newline; keep the caller simple */
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = '\0';
	return n;
}

static void sleep_ms(unsigned int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	nanosleep(&ts, NULL);
}

/*
 * The kernel prints "md1:2 | md2:n/a | md3:n/a | md4:n/a | md5:n/a".
 * Returns the state number for md1, or -1 when it is not reported.
 */
static int parse_md1_state(const char *buf)
{
	const char *p = strstr(buf, "md1:");

	if (p == NULL)
		return -1;
	p += 4;
	if (strncmp(p, "n/a", 3) == 0)
		return -1;
	return (int)strtol(p, NULL, 10);
}

static const char *state_name(int s)
{
	switch (s) {
	case MD_STATE_INVALID:              return "invalid";
	case MD_STATE_GATED:                return "gated";
	case MD_STATE_BOOT_WAITING_FOR_HS1: return "boot, waiting for HS1";
	case MD_STATE_BOOT_WAITING_FOR_HS2: return "boot, waiting for HS2";
	case MD_STATE_READY:                return "ready";
	case MD_STATE_EXCEPTION:            return "exception";
	case MD_STATE_RESET:                return "reset";
	case MD_STATE_WAITING_TO_STOP:      return "waiting to stop";
	default:                            return "unknown";
	}
}

/*
 * Raw mode. Both sides of the bridge must be binary-clean: the AT channel has
 * its own framing (the driver adds and strips the CCCI header) and the pty would
 * otherwise echo bytes back and rewrite CR/LF, which corrupts every command.
 */
static void set_raw(int fd)
{
	struct termios tio;

	if (tcgetattr(fd, &tio) != 0)
		return;
	cfmakeraw(&tio);
	tio.c_cc[VMIN] = 1;
	tio.c_cc[VTIME] = 0;
	(void)tcsetattr(fd, TCSANOW, &tio);
}

/* --------------------------------------------------------------- the parts */

static int show_status(void)
{
	char buf[512];
	ssize_t n;

	n = read_file(PATH_VERSION, buf, sizeof(buf));
	if (n < 0) {
		logmsg("no %s: this kernel has no CCCI driver", PATH_VERSION);
		return 1;
	}
	printf("driver      : %s\n", buf);

	n = read_file(PATH_BOOT, buf, sizeof(buf));
	printf("boot state  : %s\n", n < 0 ? "(unreadable)" : buf);

	n = read_file(PATH_LK_MD, buf, sizeof(buf));
	if (n < 0) {
		printf("LK info     : (unreadable - is %s there?)\n", PATH_LK_MD);
	} else {
		printf("LK info     : %zd bytes\n", n);
		printf("--- lk_md ---\n%s\n-------------\n", buf);
	}

	printf("monitor     : %s\n",
	       access(PATH_MONITOR, R_OK | W_OK) == 0 ? "present" : "MISSING");
	printf("AT channel  : %s\n",
	       access(PATH_AT, R_OK | W_OK) == 0 ? "present" : "MISSING");
	return 0;
}

/* Wait for md1 to reach READY. Returns 0 on success. */
static int wait_ready(void)
{
	unsigned int waited = 0;
	char buf[512];
	int last = -2;

	while (waited < WAIT_READY_MS && !g_stop) {
		int st;

		if (read_file(PATH_BOOT, buf, sizeof(buf)) < 0) {
			logmsg("cannot read %s", PATH_BOOT);
			return -1;
		}
		st = parse_md1_state(buf);
		if (st != last) {
			logmsg("md1 state %d (%s)", st, state_name(st));
			last = st;
		}
		if (st == MD_STATE_READY)
			return 0;
		if (st == MD_STATE_EXCEPTION) {
			logmsg("md1 reported an exception; stopping");
			return -1;
		}
		sleep_ms(POLL_MS);
		waited += POLL_MS;
	}
	logmsg("timed out after %u ms waiting for md1 ready", waited);
	return -1;
}

/*
 * Create the pty pair and publish it at PTY_LINK. Returns the master fd and
 * stores the slave path in slave_out.
 */
static int make_pty(char *slave_out, size_t slave_size)
{
	char *name;
	int master;

	master = posix_openpt(O_RDWR | O_NOCTTY);
	if (master < 0) {
		logmsg("posix_openpt: %s", strerror(errno));
		return -1;
	}
	if (grantpt(master) != 0 || unlockpt(master) != 0) {
		logmsg("grantpt/unlockpt: %s", strerror(errno));
		close(master);
		return -1;
	}
	name = ptsname(master);
	if (name == NULL) {
		logmsg("ptsname: %s", strerror(errno));
		close(master);
		return -1;
	}
	snprintf(slave_out, slave_size, "%s", name);

	/*
	 * Point the well known name at the pty. ModemManager and friends look for
	 * a device reported by udev, not a symlink, so this is a convenience for
	 * AT tools and for a human typing "picocom /dev/ttyGS_modem0"; a full MM
	 * integration needs more than a pty can offer.
	 */
	unlink(PTY_LINK);
	if (symlink(slave_out, PTY_LINK) != 0)
		logmsg("cannot symlink %s -> %s: %s", PTY_LINK, slave_out,
		       strerror(errno));
	else
		logmsg("AT channel published at %s -> %s", PTY_LINK, slave_out);

	return master;
}

/*
 * Forward bytes both ways until a side closes.
 *
 * The monitor node is deliberately not part of this loop: its file_operations
 * (ccci_fsm_monitor.c) has no .poll, so poll() on it reports readable
 * unconditionally and the read that follows blocks in
 * wait_event_interruptible forever - which would wedge the daemon on the first
 * iteration. The descriptor is held open for the lifetime of the process
 * instead, because closing it is what stops the modem; its events can be watched
 * separately with "cat /dev/ccci_monitor".
 */
static int pump(int at_fd, int master_fd)
{
	unsigned char buf[1024];
	const char *name[2];
	struct pollfd pfd[2];
	int nfd = 0;
	int i_at = -1;

	pfd[nfd].fd = at_fd;
	pfd[nfd].events = POLLIN;
	i_at = nfd;
	name[nfd++] = "AT channel";

	pfd[nfd].fd = master_fd;
	pfd[nfd].events = POLLIN;
	name[nfd++] = "pty";

	while (!g_stop) {
		int r = poll(pfd, (nfds_t)nfd, 500);

		if (r < 0) {
			if (errno == EINTR)
				continue;
			logmsg("poll: %s", strerror(errno));
			return -1;
		}
		if (r == 0)
			continue;

		for (int i = 0; i < nfd; i++) {
			ssize_t n, off;
			int to;

			if (!(pfd[i].revents & (POLLIN | POLLHUP | POLLERR)))
				continue;

			n = read(pfd[i].fd, buf, sizeof(buf));
			if (n <= 0) {
				if (n < 0 && (errno == EINTR || errno == EAGAIN))
					continue;
				/*
				 * Reading a pty master with no slave open returns EIO,
				 * and that is the normal idle state here: the bridge is
				 * up before anyone opens /dev/ttyGS_modem0, and a client
				 * that closes it puts us straight back in it.
				 *
				 * It must not tear the bridge down. Exiting closes the
				 * monitor fd, and that powers the modem off again
				 * (ccci_fsm_monitor.c dev_char_close -> force_md_stop),
				 * so the modem would be up for as long as it takes
				 * nobody to connect. Wait for the next client instead.
				 *
				 * The sleep matters: with the slave closed, poll()
				 * reports POLLHUP on the master continuously, so without
				 * it this would spin.
				 */
				if (i != i_at && n < 0 && errno == EIO) {
					sleep_ms(100);
					continue;
				}
				logmsg("read on %s: %s", name[i],
				       n == 0 ? "closed" : strerror(errno));
				return -1;
			}

			to = (i == i_at) ? master_fd : at_fd;
			for (off = 0; off < n;) {
				ssize_t w = write(to, buf + off, (size_t)(n - off));

				if (w < 0) {
					if (errno == EINTR)
						continue;
					if (errno == EAGAIN) {
						sleep_ms(5);
						continue;
					}
					/*
					 * Same story on the way back: writing to the pty
					 * with no slave open is EIO. Nobody is there to
					 * read the modem's answer, so drop this chunk and
					 * stay up for the next client.
					 */
					if (to == master_fd && errno == EIO)
						break;
					logmsg("write to %s: %s",
					       i == i_at ? "pty" : "AT channel",
					       strerror(errno));
					return -1;
				}
				off += w;
			}
		}
	}
	return 0;
}

/* ------------------------------------------------------------------- main */

int main(int argc, char **argv)
{
	char buf[1024];
	char slave[128];
	ssize_t n;
	int monitor_fd = -1;
	int at_fd = -1;
	int master_fd = -1;
	int status_only = 0, no_bridge = 0, dry_run = 0;
	int rc = 1;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--status") == 0)
			status_only = 1;
		else if (strcmp(argv[i], "--no-bridge") == 0)
			no_bridge = 1;
		else if (strcmp(argv[i], "--dry-run") == 0)
			dry_run = 1;
		else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			printf("usage: %s [--status] [--no-bridge] [--dry-run]\n",
			       argv[0]);
			return 0;
		} else {
			fprintf(stderr,
				"usage: %s [--status] [--no-bridge] [--dry-run]\n",
				argv[0]);
			return 2;
		}
	}

	/*
	 * The kernel gate: ccci_fsm_ioctl.c:422 compares current->comm with
	 * "ccci_mdinit" before it will start the modem. The binary is installed
	 * under that name; this makes it true even when it is not.
	 */
	(void)prctl(PR_SET_NAME, "ccci_mdinit", 0, 0, 0);

	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);

	if (status_only)
		return show_status() == 0 ? 0 : 1;

	if (access(PATH_VERSION, R_OK) != 0) {
		/*
		 * Not an error: the modem driver is a separate piece of work and the
		 * image boots fine without it. Say so once and leave the boot alone.
		 */
		logmsg("no CCCI driver in this kernel (%s missing); nothing to do",
		       PATH_VERSION);
		return 0;
	}

	n = read_file(PATH_VERSION, buf, sizeof(buf));
	if (n >= 0)
		logmsg("driver version %s", buf);

	/* 1. what LK handed over --------------------------------------------- */
	n = read_file(PATH_LK_MD, buf, sizeof(buf));
	if (n < 0) {
		logmsg("cannot read %s", PATH_LK_MD);
		logmsg("the DTB probably lost /chosen/ccci,modem_info_v2 - "
		       "see docs/modem-port.md section 2");
		return 1;
	}
	logmsg("LK info: %zd bytes", n);
	if (getenv("CCCI_MDINIT_VERBOSE") != NULL)
		logmsg("--- lk_md ---\n%s\n-------------", buf);

	/* 2. claim the monitor node ----------------------------------------- */
	if (access(PATH_MONITOR, R_OK | W_OK) != 0) {
		logmsg("%s missing: the driver did not create the MD1 monitor node",
		       PATH_MONITOR);
		return 1;
	}
	if (!dry_run) {
		monitor_fd = open(PATH_MONITOR, O_RDWR);
		if (monitor_fd < 0) {
			logmsg("open %s: %s", PATH_MONITOR, strerror(errno));
			logmsg("(another ccci_mdinit may already hold it; the node "
			       "is exclusive)");
			return 1;
		}
		logmsg("holding %s", PATH_MONITOR);
	}

	/* 3. start the modem ------------------------------------------------- */
	n = read_file(PATH_BOOT, buf, sizeof(buf));
	if (n < 0) {
		logmsg("cannot read %s", PATH_BOOT);
		goto out;
	}
	logmsg("boot state before: %s", buf);

	/*
	 * BOOT_WAITING_FOR_HS1/HS2 means the FSM is already inside its start
	 * routine waiting for the modem's handshake. Sending DO_START_MD again
	 * would only queue a second start behind it.
	 */
	if (parse_md1_state(buf) == MD_STATE_BOOT_WAITING_FOR_HS1
	    || parse_md1_state(buf) == MD_STATE_BOOT_WAITING_FOR_HS2) {
		logmsg("md1 is already booting; waiting for it");
	} else if (parse_md1_state(buf) != MD_STATE_READY) {
		if (dry_run) {
			logmsg("dry run: would send CCCI_IOC_DO_START_MD");
		} else {
			logmsg("sending CCCI_IOC_DO_START_MD");
			if (ioctl(monitor_fd, CCCI_IOC_DO_START_MD, 0) != 0) {
				logmsg("ioctl CCCI_IOC_DO_START_MD: %s",
				       strerror(errno));
				goto out;
			}
		}
	} else {
		logmsg("md1 is already ready; not starting it again");
	}

	if (dry_run) {
		logmsg("dry run: stopping here");
		rc = 0;
		goto out;
	}

	/* 4. wait for READY -------------------------------------------------- */
	if (wait_ready() != 0)
		goto out;
	logmsg("md1 is ready");

	/* 5. AT channel ------------------------------------------------------ */
	if (access(PATH_AT, R_OK | W_OK) != 0) {
		logmsg("%s missing: no AT channel node", PATH_AT);
		goto out;
	}
	if (no_bridge) {
		/*
		 * Keep running. Closing the monitor descriptor stops the modem, so
		 * "boot it and exit" would power MD1 down again immediately - and
		 * leaving it up is exactly what --no-bridge is for: poke at
		 * the sysfs nodes under /sys/kernel/ccci, open /dev/ttyC0 by hand, watch the
		 * kernel log.
		 * SIGTERM still shuts it down.
		 */
		logmsg("--no-bridge: md1 stays up, %s left for someone else "
		       "(SIGTERM to power off)", PATH_AT);
		while (!g_stop)
			sleep_ms(POLL_MS);
		rc = 0;
		goto out;
	}

	at_fd = open(PATH_AT, O_RDWR | O_NOCTTY);
	if (at_fd < 0) {
		logmsg("open %s: %s", PATH_AT, strerror(errno));
		goto out;
	}
	set_raw(at_fd);

	master_fd = make_pty(slave, sizeof(slave));
	if (master_fd < 0)
		goto out;
	{
		int slave_fd = open(slave, O_RDWR | O_NOCTTY);

		if (slave_fd >= 0) {
			set_raw(slave_fd);
			close(slave_fd);
		}
	}

	logmsg("bridging %s <-> %s; SIGTERM to stop", PATH_AT, PTY_LINK);
	rc = pump(at_fd, master_fd) == 0 ? 0 : 1;

out:
	if (master_fd >= 0)
		close(master_fd);
	if (at_fd >= 0)
		close(at_fd);
	if (monitor_fd >= 0) {
		/*
		 * Closing this stops the modem (ccci_fsm_monitor.c dev_char_close
		 * calls force_md_stop). On a clean shutdown that is what we want;
		 * on a crash it is also what happens, which is why the daemon is
		 * worth supervising.
		 */
		close(monitor_fd);
	}
	return rc;
}
