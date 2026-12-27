#!/bin/bash
# install-trim-acl.sh — 一键安装 trim_acl_shim.ko（飞牛私有 ACL/xattr + POSIX ACL 桥 + /dev/trim-trashbin）
#
# 通常在设备上运行，配合 CI 产出的 trim-acl-shim.zip（内含 .ko 与本目录脚本）：
#   unzip -o trim-acl-shim.zip -d /tmp/trim-acl
#   bash /tmp/trim-acl/install-trim-acl.sh
#
# 也可直接指定 ko 路径：
#   bash install-trim-acl.sh /path/to/trim_acl_shim.ko
set -eu

KO="${1:-$(dirname "$0")/trim_acl_shim.ko}"
DEST=/opt/fnnas/trim_acl_shim.ko
UNIT=/etc/systemd/system/a3-trimacl-shim.service
SYNC_SRC="$(dirname "$0")/sync-trimacl-posix.sh"
SYNC_DEST=/usr/local/sbin/a3-trimacl-posix-sync

say() { echo "[trim-acl] $*"; }
die() { echo "[trim-acl] FATAL: $*" >&2; exit 1; }

[ "$(id -u)" = 0 ] || die "需要 root"
[ -f "$KO" ] || die "找不到 $KO"

say "内核: $(uname -r)"
say "模块 vermagic: $(modinfo "$KO" 2>/dev/null | grep vermagic | awk '{print $2}' || echo '?')"

# 1. 安装 ko（保留旧模块备份便于回滚）
mkdir -p /opt/fnnas
if [ -f "$DEST" ]; then
  cp -a "$DEST" "$DEST.bak.$(date +%Y%m%d%H%M%S)" || true
fi
install -m 0644 "$KO" "$DEST"
say "已安装 $DEST"

if [ -f "$SYNC_SRC" ]; then
  install -m 0755 "$SYNC_SRC" "$SYNC_DEST"
  say "已安装 $SYNC_DEST"
fi

# 1b. 用户态伪 dirfd 权限 hook（libnperm/libtrimacl faccessat 兼容）
HOOK_SO_SRC="$(dirname "$0")/fnacl_faccessat_hook.so"
HOOK_SO_DEST=/opt/fnnas/fnacl_faccessat_hook.so
if [ -f "$HOOK_SO_SRC" ]; then
  if [ -f "$HOOK_SO_DEST" ]; then
    cp -a "$HOOK_SO_DEST" "$HOOK_SO_DEST.bak.$(date +%Y%m%d%H%M%S)" || true
  fi
  install -m 0755 "$HOOK_SO_SRC" "$HOOK_SO_DEST"
  say "已安装 $HOOK_SO_DEST"

  # 写入 /etc/ld.so.preload，让所有使用 libnperm 的第三方应用（如百度网盘）也自动加载
  touch /etc/ld.so.preload
  if ! grep -qxF "$HOOK_SO_DEST" /etc/ld.so.preload; then
    cp -a /etc/ld.so.preload /etc/ld.so.preload.bak.$(date +%Y%m%d%H%M%S) || true
    echo "$HOOK_SO_DEST" >> /etc/ld.so.preload
  fi
  say "已确保 /etc/ld.so.preload 包含 $HOOK_SO_DEST"
fi

# 2. systemd unit（含 trim.key 自愈与 POSIX ACL 同步）
cat > "$UNIT" <<'UNIT'
[Unit]
Description=A3 trim_acl_shim + trim.key self-heal (fnOS on mainline kernel)
After=local-fs.target
Before=trim_main.service
ConditionPathExists=/

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStartPre=/usr/local/sbin/a3-trim-keygen
ExecStartPre=-/sbin/rmmod trim_acl_shim
ExecStart=/sbin/insmod /opt/fnnas/trim_acl_shim.ko mounts=/vol1
ExecStartPost=-/usr/local/sbin/a3-trimacl-posix-sync
ExecStop=/sbin/rmmod trim_acl_shim
Restart=on-failure
RestartSec=5

[Install]
WantedBy=multi-user.target
UNIT

# keygen 不存在时，创建一个最小可用版本（按 machine-id 生成 trim.key）
if [ ! -x /usr/local/sbin/a3-trim-keygen ]; then
cat > /usr/local/sbin/a3-trim-keygen <<'KEYGEN'
#!/bin/bash
# 生成/自愈 /usr/trim/etc/trim.key.enc（284B）
set -e
K=/usr/trim/etc/trim.key.enc
[ -s "$K" ] && [ "$(stat -c %s "$K")" = 284 ] && exit 0
mkdir -p "$(dirname "$K")"
python3 - "$K" <<'PY'
import sys, hmac, hashlib, os
from cryptography.hazmat.primitives.ciphers.aead import AESGCM
out=sys.argv[1]
uuid="00000000-0000-0000-0000-000000000000"
mid=""
try: mid=open("/etc/machine-id").read().strip()[:32]
except: pass
key=hmac.new(mid.encode(), uuid.encode(), hashlib.sha256).digest()
raw=os.urandom(256)
iv=os.urandom(12)
ct=AESGCM(key).encrypt(iv, raw, None)
open(out,"wb").write(iv+ct)
PY
KEYGEN
chmod 755 /usr/local/sbin/a3-trim-keygen
say "已创建 a3-trim-keygen"
fi

# 3. 加载
systemctl daemon-reload
systemctl enable a3-trimacl-shim.service >/dev/null 2>&1 || true
systemctl restart a3-trimacl-shim.service
sleep 2

# 4. 验证
if lsmod | grep -q trim_acl_shim; then
  say "✅ 模块已加载"
else
  say "❌ 模块加载失败，日志："
  journalctl -u a3-trimacl-shim --no-pager -n 10 2>/dev/null || true
  exit 1
fi
[ -e /dev/trim-trashbin ] && say "  /dev/trim-trashbin 已创建"

# 用独立临时目录验证 TrimACL -> POSIX ACL 桥，测试完随目录删除，不碰用户目录
python3 - <<'PY' || die "TrimACL -> POSIX ACL 桥验证失败"
import os, shutil, struct, tempfile
p = tempfile.mkdtemp(prefix=".trimacl-test-", dir="/vol1")
try:
    os.chmod(p, 0o700)
    # header count=1 + 1 条 20B 记录: tag_raw=0x05(user), type=1, perm=7, inherit=7, qual=65534, level=0
    blob = struct.pack("<IHHIIII", 1, 5, 1, 7, 7, 65534, 0)
    os.setxattr(p, "system.trim_acl", blob)
    got = os.getxattr(p, "system.trim_acl")
    assert got == blob, "system.trim_acl 回读不一致"
    pacl = os.getxattr(p, "system.posix_acl_access")
    assert struct.unpack("<I", pacl[:4])[0] == 2 and b"\x02\x00\x07\x00\xfe\xff\x00\x00" in pacl, \
        f"posix_acl_access 未包含 uid 65534: {pacl.hex()}"
    print(f"[trim-acl] ✅ TrimACL -> POSIX ACL 桥验证 OK ({pacl.hex()})")
finally:
    shutil.rmtree(p, ignore_errors=True)
PY

say "完成。应用中心 run-as=package 应用安装与共享目录访问已由原生 POSIX ACL 承载。"
