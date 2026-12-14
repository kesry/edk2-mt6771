# Modem 用户态：从 vendor.img 里逆出来的完整契约

> 数据来源：`android/vendor.img`（ext4，1.3 GB）与 `android/system.img`（ext4，3.4 GB），
> 用 `debugfs` 直接读取，未挂载。提取出来的二进制在
> `android/extracted/modem/`（未入库，见 §7）。
>
> 配套阅读：`docs/modem-port.md`（内核侧与整体路线）。

## 0. 结论摘要

1. **启动 modem 只需要 4 个进程**：`ccci_mdinit` → `ccci_fsd` → `ccci_rpcd` → RIL。
   前三个都是**独立可执行文件**，不是 .so，可以单独分析。
2. **AT 通道就是 `/dev/ttyC0`**，字符设备，**裸 AT 字节流**（CCCI 头由驱动加/去）。
   这是整条链路上最关键的发现：不需要实现私有协议就能发 AT 命令。
3. **启动 modem 有进程名门禁**：`CCCI_IOC_DO_START_MD` 只接受
   `current->comm == "ccci_mdinit"`（`ccci_fsm_ioctl.c:422`）。
4. `ccci_mdinit` / `ccci_fsd` / `ccci_rpcd` / `volte_md_status` 是 **32 位 ARM**
   二进制；只有 `md_monitor` 是 aarch64。我们的内核已有 `CONFIG_COMPAT=y`。
5. **modem 固件版本**（从 `init.md_apps.rc` 的 property 里读到）：
   `MOLY.LR12A.R2.TC16.Q.P70.PR3.SP.V1.P42`，`GEN93_USER`，2021/01/13。

---

## 1. 用户态都有什么（实测清单）

`vendor.img` 里与 modem 有关的可执行文件：

| 路径 | 大小 | 架构 | 作用 |
|---|---|---|---|
| `/vendor/bin/ccci_mdinit` | 89 KB | **ARM 32** | 上电/下电 modem，等 ready，拉起上层服务 |
| `/vendor/bin/ccci_fsd` | 149 KB | **ARM 32** | 文件服务：modem 向 AP 要文件（RF 校准、NVRAM） |
| `/vendor/bin/ccci_rpcd` | 35 KB | **ARM 32** | RPC 服务：`dlopen` 厂商 `libccci_tc1_srv.so` |
| `/vendor/bin/md_monitor` | 349 KB | aarch64 | modem 侧监控/告警 |
| `/vendor/bin/md_monitor_ctrl` | 211 KB | — | 上面那个的控制端 |
| `/vendor/bin/volte_md_status` | 18 KB | **ARM 32** | 读 `/dev/ccci_mdx_sta` 报告 VoLTE 状态 |

库：

| 路径 | 大小 | 架构 | 作用 |
|---|---|---|---|
| `/vendor/lib64/libmtk-ril.so` | **4.0 MB** | aarch64 | MTK RIL 主体（Rfx 框架，C++） |
| `/vendor/lib64/libmtk-rilop.so` | 321 KB | aarch64 | 运营商定制层 |
| `/vendor/lib64/libril.so` | 318 KB | aarch64 | AOSP RIL 框架 |
| `/vendor/lib64/libutinterface_md.so` | 1.3 MB | aarch64 | AT 通道的 UT 接口 |
| `/vendor/lib64/libccci_util.so` | 55 KB | aarch64 | CCB / 分区镜像工具 |
| `/vendor/lib/libccci_util.so` | 52 KB | **ARM 32** | 同上，32 位版 |
| `/vendor/lib64/libmtkrillog.so` | 15 KB | — | RIL 日志 |
| `/vendor/lib64/libmtkrilutils.so` | 73 KB | — | RIL 工具 |

> 注意 32/64 位并存：`ccci_mdinit` 是 32 位，链接的是 `/vendor/lib/libccci_util.so`。

---

## 2. 启动顺序（`init.*.rc` 原文）

`vendor.img:/etc/init/` 里有四个文件描述了完整流程：

### `init.cccimdinit.rc`

```ini
on post-fs-data
    mkdir /mnt/vendor/nvdata/md   0770 root system
    mkdir /mnt/vendor/nvdata/md3  0770 root system
    mkdir /data/vendor/md3        0770 root system
    chown radio radio /sys/kernel/ccci/boot
    mkdir /data/vendor/ccci_cfg   0770 system radio

service ccci_mdinit /vendor/bin/ccci_mdinit 0        # 参数 0 = MD1
    user system
    group radio system
    class core
    oneshot
```

### `init.cccifsd.rc`

```ini
service vendor.ccci_fsd /vendor/bin/ccci_fsd 0       # 参数 0 = MD1
    user radio
    group radio system root
    class core
    priority -20
    ioprio rt 4
    oneshot
```

### `init.cccirpcd.rc`

```ini
service vendor.ccci_rpcd /vendor/bin/ccci_rpcd 0
    user radio
    group radio system
    class core
    oneshot
```

### `mtkrild.rc`

```ini
service vendor.ril-daemon-mtk /vendor/bin/hw/mtkfusionrild -l libmtk-ril.so
    class main
    socket rild-oem stream 660 radio system
    socket rild-atci stream 660 root radio
    user radio
    capabilities BLOCK_SUSPEND NET_ADMIN NET_RAW
    oneshot
    disabled
```

**注意**：`insmod ccci.ko` 那两行被注释掉了（`#  Build-in Modified`），说明这个
内核把 ccci **编译进内核**（`=y`）而不是模块。

---

## 3. `ccci_mdinit` 到底做了什么

从它的字符串（按大致执行顺序）和导入符号逆出来：

### 3.1 导入的库函数（55 个）

```
open / close / read / ioctl / access / stat / mkdir / usleep / sleep
dlopen / dlsym / dlclose / dl_iterate_phdr / dladdr
property_get / property_set          ← Android property（我们要自己提供）
sysenv_get / sysenv_set              ← 厂商环境变量
NVM_GetLIDByName / NVM_GetFileDesc / NVM_CloseFileDesc   ← libnvram.so
query_prj_cfg_setting                ← libccci_util.so
ccci_ccb_init_users / ccci_ccb_check_users                ← libccci_util.so
release_wake_lock
pthread_create / pthread_mutex_lock / pthread_mutex_unlock
```

### 3.2 关键字符串（执行顺序）

```
/sys/kernel/ccci/lk_md                      ← 先读 LK 的 tag 表
detect lk info fail, exit                   ← ★ 读不到就直接退出
ro.vendor.mtk_md1_support                   ← property 判断是否支持
/sys/kernel/ccci/kcfg_setting               ← 读内核设置（传给 MD 的 runtime data）
set md boot data:mdl=%d sbp=%d dbg_dump=%d sbp_sub=%d
check_nvram_ready                           ← 等 nvdata 就绪
/sys/class/BOOT/BOOT/boot/boot_mode         ← 判断启动模式
/data/vendor/ccci_cfg                       ← 配置目录
Start MD fail, md status = %d               ← ioctl 启动
modem boot up, set runtime data
wait_property_ready
modem ready                                 ← 成功
start all ccci up layer services            ← 拉起 ccci_fsd / ccci_rpcd
vendor.ccci_fsd
modem state %d
CCCI_MD_MSG_ENTER_FLIGHT_MODE
Power off MD done
```

### 3.3 提炼出的最小启动序列

```
1. 读 /sys/kernel/ccci/lk_md        → 失败则 exit（这就是我们 DTB 缺属性时的现象）
2. 等 nvdata 挂载就绪               → /mnt/vendor/nvdata
3. 读 /sys/kernel/ccci/kcfg_setting → 拿到 mdl/sbp 等 runtime data
4. 打开 /dev/ccci_ctrl，发 ioctl：
       CCCI_IOC_DO_START_MD        → 内核 FSM 开始上电流程
5. 轮询 /sys/kernel/ccci/boot       → 等到 "md1:<ready>" 状态
6. 写 runtime data 给 MD
7. 启动 ccci_fsd、ccci_rpcd
```

---

## 4. 内核 ↔ 用户态的完整契约

### 4.1 sysfs：`/sys/kernel/ccci/`

来自 `ccci_util/ccci_util_lib_sys.c:408` 的 `ccci_default_attrs[]`：

| 节点 | 权限 | 作用 |
|---|---|---|
| `boot` | 0660 rw | **读**：`md1:<state> \| md2:… \| …`；**写**：`echo 0` 触发 MD1 启动 |
| `version` | 0444 | 驱动版本（`ccci_drv_ver`） |
| `md_en` | 0444 | 哪些 MD 被启用 |
| `debug` | 0660 | 调试等级 |
| `kcfg_setting` | 0444 rw | 内核设置（传给 MD 的 runtime data） |
| `dump_max` | — | EE dump 上限 |
| `lk_md` | 0444 | **LK 加载 MD 的信息（tag 表内容）** |
| `md_chn` | — | 通道信息 |
| `ft_info` | — | 平台特性信息 |
| `md1_postfix` | — | MD1 后缀 |

> 写 `boot` 的实现有两条路径：`ccci_util` 的 `boot_status_store()` 调
> `trigger_md_boot()`（**可用**），而 `eccci` 的 `boot_md_store()` 直接
> `return -EACCES`。所以 `/sys/kernel/ccci/boot` 的写是走 util 那条。

### 4.2 字符设备（`port_cfg.c` 的 `md1_ccci_ports[]`）

| 设备 | 端口 | 用途 |
|---|---|---|
| **`/dev/ttyC0`** | `CCCI_UART2` / `DATA_AT_CMD_Q` | **AT 命令通道（裸字节流）** |
| `/dev/ttyC1` | `CCCI_MD_LOG` | modem 日志 |
| `/dev/ttyC2` | `CCCI_IPC_UART` | IPC UART |
| `/dev/ttyC3` | `CCCI_ICUSB` | USB 通道 |
| `/dev/ccci_fs` | `CCCI_FS` | 文件服务（`ccci_fsd` 用） |
| `/dev/ccci_rpc` | `CCCI_RPC` | RPC（`ccci_rpcd` 用） |
| `/dev/ccci_ctrl` | `CCCI_CONTROL` | 主控制口（ioctl） |
| `/dev/ccci_aud` | `CCCI_PCM` | 语音 PCM |
| `/dev/ccci_ipc_2`、`_4`、`_9`、`_1220_0` | `CCCI_IPC` | IPC 通道（RIL 用） |
| `/dev/ccci_imsv/imsc/imsa/imsdc/imsm/imsem` | IMS | VoLTE |
| `/dev/ccci_md_log_ctrl`、`_rx`、`_tx` | — | 日志控制 |
| `/dev/ccci_mdx_sta` | — | 状态广播（`volte_md_status` 读） |
| `ccmni0..ccmni20` | `CCCI_CCMNI*` | **网络数据口**（普通网卡） |

### 4.3 `ttyC0` 是裸 AT 流 —— 这是关键

`port_cfg.c:132`：

```c
{CCCI_UART2_TX, CCCI_UART2_RX, DATA_AT_CMD_Q, DATA_AT_CMD_Q, 0xFF, 0xFF,
 MD1_NORMAL_HIF, PORT_F_WITH_CHAR_NODE,
 &char_port_ops, 3, "ttyC0",},
```

标志位只有 `PORT_F_WITH_CHAR_NODE`，**没有** `PORT_F_USER_HEADER`
（`port_t.h:23`：*"CCCI header will be provided by user, but not by CCCI"*）。

含义：**CCCI 头由驱动负责加/去，用户态读写的是纯 AT 字节**。所以：

```c
int fd = open("/dev/ttyC0", O_RDWR);
write(fd, "AT\r\n", 4);
read(fd, buf, sizeof(buf));      // 拿到 "AT\r\r\nOK\r\n"
```

不需要实现任何私有协议就能发 AT 命令。**这是整条链路上最重要的一条。**

### 4.4 ioctl 门禁：只认 `ccci_mdinit` 这个名字

`fsm/ccci_fsm_ioctl.c:422`：

```c
char *VALID_USER = "ccci_mdinit";
...
case CCCI_IOC_DO_START_MD:
    if (strncmp(current->comm, VALID_USER, strlen(VALID_USER)) == 0) {
        ret = fsm_append_command(ctl, CCCI_COMMAND_START, 0);
    } else {
        CCCI_ERROR_LOG(md_id, FSM,
            "drop invalid user:%s call MD start ioctl\n", current->comm);
    }
```

`current->comm` 是进程名（16 字节）。**我们的守护进程必须叫 `ccci_mdinit`**，
或者改这一行（一行 patch）。

---

## 5. `ccci_fsd`：modem 要文件，AP 得给

字符串里最关键的几行：

```
/dev/ccci_fs
/mnt/vendor/nvdata                      ← 根目录
/mnt/vendor/nvdata/md3_v
%s:mkdir /mnt/vendor/nvdata failed,ret=%d, errno=%d.
libnvram.so                             ← NVM_RestoreFromBinRegion_OneFile
NVM_GetFileDesc / NVM_GetLIDByName / NVM_CloseFileDesc
/dev/otp                                ← OTP 数据
GetFileSize / Seek / Write / Delete / Move / FindClose / FindNext / RecursiveSearch
```

所以 `ccci_fsd` 是一个**文件服务器**：modem 通过 `/dev/ccci_fs` 发文件操作请求，
它落到 `/mnt/vendor/nvdata` 上执行。RF 校准数据就在那里。

**移植含义**：`nvdata` 分区（`mmcblk0p13`，64 MB，ext4）必须挂到
`/mnt/vendor/nvdata`，否则 modem 起来也拿不到校准数据 → 能注册网络但不能通话。

---

## 6. `ccci_rpcd`：RPC 服务

```
/dev/ccci_rpc
/vendor/lib/libccci_tc1_srv.so          ← dlopen
Load tc1_rpc_srv_entry api fail
ccci_rpcd Ver:v2.00, CCCI Ver:%d
/sys/kernel/ccci/version
/sys/power/wake_lock
```

RPC 的具体处理函数在厂商的 `libccci_tc1_srv.so` 里（`tc1_rpc_srv_entry`）。
我们没有它的源码，但可以在没有 RPC 的情况下先跑（RPC 主要给 AT 之外的厂商功能用）。

---

## 7. 提取出来的文件在哪

```sh
# 提取方式（不需要挂载，不需要 root）
debugfs -R "dump /bin/ccci_mdinit  /tmp/ccci_mdinit"  android/vendor.img
debugfs -R "ls -l /bin"            android/vendor.img
debugfs -R "cat /etc/init/mtkrild.rc" android/vendor.img
```

本次提取的产物：`android/extracted/modem/`（8 个文件，约 800 KB）。

> 这些是 OPPO/MTK 的闭源二进制，**不要提交进仓库**。`.gitignore` 里
> `android/extracted/` 已被排除（`android/` 整个目录本来就不在版本控制里）。

---

## 8. 移植方案（基于上面的契约）

### 8.1 最小可行路径

```
                     ┌─────────────────────────────────────┐
  内核               │ eccci: /dev/ccci_ctrl /dev/ttyC0 …  │
                     └──────────────┬──────────────────────┘
                                    │
  我们写的 daemon      ┌────────────▼────────────┐
  （名字必须叫          │ ccci_mdinit             │  ① ioctl 上电
   ccci_mdinit）        │  · 读 /sys/…/lk_md      │  ② 等 ready
                       │  · CCCI_IOC_DO_START_MD │  ③ 起 PTY 桥
                       └────────────┬────────────┘
                                    │
                      /dev/ttyGS_modem0  (PTY)
                                    │
                       ┌────────────▼────────────┐
                       │ ModemManager / oFono    │  标准 3GPP AT
                       └─────────────────────────┘
```

**核心思路**：`/dev/ttyC0` 已经是裸 AT 流，我们只需要一个 daemon 把它桥接到一个
PTY 上，ModemManager 就能当普通 AT modem 用。私有协议止步于这一层。

### 8.2 分步

| 步 | 内容 | 验证 |
|---|---|---|
| **S1** | 内核起来，`/sys/kernel/ccci/lk_md` 能读到 25 个 tag | `cat /sys/kernel/ccci/lk_md` |
| **S2** | 写 `/sys/kernel/ccci/boot` 为 `0`，`/dev/ccci_ctrl` 出现 | `ls /dev/ccci*` |
| **S3** | 小 daemon（进程名 `ccci_mdinit`）发 `CCCI_IOC_DO_START_MD`，等到 ready | `cat /sys/kernel/ccci/boot` → `md1:ready` |
| **S4** | `open("/dev/ttyC0")` + `write("AT\r\n")` | 收到 `OK` |
| **S5** | PTY 桥 + ModemManager | `mmcli -L` 能看到 modem |
| **S6** | `ccmni0` 当网卡 + `AT+CGACT` 拿 IP | 能 ping 通 |

**S4 是整个项目的成败点**：能收到 `OK` 就说明整条链路（LK → DTB → 内核 → MD）全通。

### 8.3 需要补的 Android 兼容层

`ccci_mdinit` 依赖 Android 的 property 系统。如果**直接跑原厂 `ccci_mdinit`**
（而不是自己写），需要：

| 依赖 | 替代方案 |
|---|---|
| `property_get` / `property_set` | 用 `libproperty` 的替身，或 `dlopen` 一个 shim；property 值可以直接硬编码（`ro.vendor.mtk_md1_support=1` 等） |
| `libnvram.so` | 原厂库，可以从 vendor.img 里提取（32 位版在 `/vendor/lib/`） |
| `sysenv_get/set` | 厂商库 `libsysenv.so` |
| `/dev/otp` | 需要 `otp` 驱动（我们内核可能没有） |

**这条路（跑原厂二进制）风险高但省事**；**自己写 daemon 更可控**但要把
`ccci_mdinit` 的逻辑重写一遍（从上面的字符串看，逻辑并不复杂）。

我倾向**先自己写最小 daemon 打通 S1–S4**，成功后再决定要不要接原厂 RIL。

---

## 9. 32 位问题

`ccci_mdinit` / `ccci_fsd` / `ccci_rpcd` / `volte_md_status` 都是 **ARM 32 位 ELF**：

```
ccci_mdinit      ELF32  ARM
ccci_fsd         ELF32  ARM
ccci_rpcd        ELF32  ARM
volte_md_status  ELF32  ARM
md_monitor       ELF64  aarch64
```

我们的内核已经有 `CONFIG_COMPAT=y`（`kernel/6.18/patches/0001-a3-6.18-board-ports.patch:5560`），
所以跑 32 位二进制没问题。但如果走**自己写 daemon** 的路，就用 64 位，不受影响。

---

## 10. 待确认

1. **`nvdata` 分区内容是否完好**
   ```sh
   # 设备上
   dd if=/dev/mmcblk0p13 bs=1M count=1 | hexdump -C | head
   ```
   刷过第三方系统后可能被动过。RF 校准数据在 `/mnt/vendor/nvdata/md/`。

2. **`otp` 驱动**
   `ccci_fsd` 会开 `/dev/otp`。我们内核里有没有？`grep OTP kernel/6.18/config.fragment`。

3. **`protect_f` / `protect_s`**
   `init.cccifsd.rc` 里 `restorecon_recursive /mnt/vendor/protect_f`、`protect_s`
   —— 对应 `mmcblk0p15`（protect1，8 MB）和 `p16`（protect2，10.5 MB）。里面有
   modem 的持久化数据（比如 SIM 锁状态）。

4. **`/dev/ccci_mdx_sta` 的用法**
   `volte_md_status` 读它。这个设备是 `ccci_util_broadcast.c:663` 创建的，是个
   状态广播口（md_id == -1）。
