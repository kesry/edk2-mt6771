# ccci_mdinit — minimal modem bring-up for the A3

A single-file C daemon that powers on the MT6771 modem and bridges its AT channel
to a pty. This is the Alpine-side half of the modem port; the kernel half
(`eccci`) is still to be ported — see `docs/modem-port.md` and
`docs/modem-userspace.md`.

## Why it exists

LK already does the hard part: it reads the `md1img` partition, copies the modem
image into reserved memory, builds a tag list describing that memory layout, and
publishes the tag list address in `/chosen/ccci,modem_info_v2`. From there the AP
side has to:

1. read `/sys/kernel/ccci/lk_md` (the driver's view of what LK reported)
2. hold `/dev/ccci_monitor` open (closing it stops the modem)
3. `ioctl(CCCI_IOC_DO_START_MD)` to let the kernel FSM power MD1 on
4. poll `/sys/kernel/ccci/boot` until `md1:2` (`MD_STATE_READY`)
5. bridge `/dev/ttyC0` — a plain AT byte stream — to a pty

Step 5 is the interesting one. `port_cfg.c:132` gives `ttyC0` the
`PORT_F_WITH_CHAR_NODE` flag **without** `PORT_F_USER_HEADER`, so the CCCI header
is added and stripped by the driver and userspace only ever sees `AT\r\n` and
`OK\r\n`. No private protocol has to be implemented to talk to the modem.

## Usage

```
ccci_mdinit                 boot the modem and bridge the AT channel
ccci_mdinit --status        print driver/LK/state, change nothing
ccci_mdinit --no-bridge     boot the modem, leave the AT channel unclaimed
ccci_mdinit --dry-run       check everything, do not touch the modem
```

Exit codes: `0` ok (including "this kernel has no CCCI driver", which is not an
error), `1` failure, `2` usage.

Once it is running, the AT channel is at `/dev/ttyGS_modem0`:

```sh
printf 'AT\r\n' > /dev/ttyGS_modem0 &
timeout 2 cat /dev/ttyGS_modem0      # expect: AT / OK
```

or `picocom -b 115200 /dev/ttyGS_modem0`.

## The process name is load-bearing

`ccci_fsm_ioctl.c:422` only accepts `CCCI_IOC_DO_START_MD` from a process whose
`comm` is `ccci_mdinit`:

```c
char *VALID_USER = "ccci_mdinit";
if (strncmp(current->comm, VALID_USER, strlen(VALID_USER)) == 0) { ... }
else CCCI_ERROR_LOG(md_id, FSM, "drop invalid user:%s call MD start ioctl\n", ...);
```

The binary is installed as `/usr/sbin/ccci_mdinit` and also calls
`prctl(PR_SET_NAME, "ccci_mdinit")`, so renaming the file is not enough to break
it — but keeping the name is what the kernel expects.

## Building

The image build cross-compiles it (see `Tools/build-rootfs-alpine.sh`):

```sh
aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror -D_GNU_SOURCE \
    -o ccci_mdinit a3-ccci-mdinit.c
```

`-static` because the image should not need a matching libc at runtime, and
`-Werror` because a warning here is a bug worth failing the build over.

To build locally on an aarch64 host with a native compiler, drop the `aarch64-`
prefix.

## Files

| File | Installed as |
|---|---|
| `a3-ccci-mdinit.c` | `/usr/sbin/ccci_mdinit` |
| `ccci-mdinit.openrc` | `/etc/init.d/ccci-mdinit` |

The service is **not** in the default runlevel yet: until the kernel driver
exists the daemon has nothing to do, and a service that can only report "no
driver" has no business in a boot path.

## Deliberately not done yet

- **ModemManager integration.** The pty is published at a stable path, but
  ModemManager enumerates devices through udev and a pty is not udev-visible, so
  MM will not pick it up on its own. That needs a real tty device (a small
  line-discipline or tty driver) or an MM-side port configuration; neither is
  part of this minimal step.
- **Data.** `ccmni0..ccmni20` are ordinary netdevs, but bringing up a data
  session needs the 3GPP activation flow (`AT+CGDCONT` / `AT+CGACT`) and a
  NetworkManager plugin or a small helper.
- **`ccci_fsd`.** The modem asks the AP for files (RF calibration in
  `/mnt/vendor/nvdata`); without a userspace file server it will boot but may not
  transmit. See `docs/modem-userspace.md` §5.
- **RPC.** `ccci_rpcd` needs the vendor `libccci_tc1_srv.so`; not needed to prove
  the link works.
