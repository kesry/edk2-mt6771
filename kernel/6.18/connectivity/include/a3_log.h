/* SPDX-License-Identifier: GPL-2.0 */
/*
 * One switch for everything this port added to the connectivity stack.
 *
 * The port grew a lot of instrumentation while the A-die power-on handshake was being
 * chased: register dumps, rail readbacks, retry counters. Most of it is INFO or even
 * ERROR and therefore reaches the console, and the console is synchronous - ttyS0 at
 * 921600 baud plus the framebuffer. When the WiFi block fails to hand ownership over,
 * that instrumentation repeats every couple of seconds, the console write path can
 * block, and threads that have nothing to do with connectivity (USB, for one) stall
 * behind it.
 *
 * A3_CONN_VERBOSE = 0 (default) keeps the code but makes every A3_PR_* and A3_DBGLOG
 * a no-op. no_printk() is used rather than nothing at all so the arguments stay
 * "used" and -Werror=unused-but-set-variable does not fire; it compiles to a dead
 * branch, not to a printk.
 *
 * Turning it on is a rebuild with:
 *
 *   ccflags-y += -DA3_CONN_VERBOSE=1
 *
 * or editing the default below.
 */
#ifndef _A3_LOG_H_
#define _A3_LOG_H_

#include <linux/printk.h>

#ifndef A3_CONN_VERBOSE
#define A3_CONN_VERBOSE 0
#endif

#if A3_CONN_VERBOSE
#define A3_PR_ERR(fmt, ...)	pr_err("[A3] " fmt, ##__VA_ARGS__)
#define A3_PR_WARN(fmt, ...)	pr_warn("[A3] " fmt, ##__VA_ARGS__)
#define A3_PR_INFO(fmt, ...)	pr_info("[A3] " fmt, ##__VA_ARGS__)
#else
#define A3_PR_ERR(fmt, ...)	no_printk(fmt, ##__VA_ARGS__)
#define A3_PR_WARN(fmt, ...)	no_printk(fmt, ##__VA_ARGS__)
#define A3_PR_INFO(fmt, ...)	no_printk(fmt, ##__VA_ARGS__)
#endif

#endif /* _A3_LOG_H_ */
