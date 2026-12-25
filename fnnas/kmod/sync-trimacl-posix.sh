#!/bin/bash
# sync-trimacl-posix.sh — 飞牛 TrimACL 权限与原生 POSIX ACL 的持久同步
#
# 作用：
#   1) 保证应用中心公共下载目录可进入（0755）。应用中心执行 install_init 前会对子进程
#      setgroups(1, [pkg_gid]) 把附加组清成仅应用自身组，公共组 AppUsers 的 ACL 不生效；
#      因此父目录需要 other 的 x 权限（0755），内部脚本本身已 chown 给应用用户并 0755。
#   2) 保证 @appshare 根目录可穿越但不可列目录（root:root 0711，other 有 --x）。
#      各共享子目录权限由模块把 TrimACL 转成按具体 uid/gid 授权的 POSIX ACL 精确控制。
#   3) 把磁盘上已有的 system.trim_acl 原值重写一遍，触发 trim_acl_shim.ko 同步生成
#      原生 system.posix_acl_access / default（用于模块升级后无需重启转换存量 ACL）
set -u

say() { echo "[trim-acl-posix] $*"; }

MOUNTS=$(cat /sys/module/trim_acl_shim/parameters/mounts 2>/dev/null || echo "/vol1")
say "mounts=$MOUNTS"

for M in $(echo "$MOUNTS" | tr ',' ' '); do
    [ -d "$M" ] || continue

    if [ -d "$M/appcenter-downloads" ] || mkdir -p "$M/appcenter-downloads" 2>/dev/null; then
        setfacl -b "$M/appcenter-downloads" 2>/dev/null || true
        chown root:root "$M/appcenter-downloads" 2>/dev/null || true
        chmod 0755 "$M/appcenter-downloads" 2>/dev/null || true
    fi

    if [ -d "$M/@appshare" ]; then
        setfacl -b "$M/@appshare" 2>/dev/null || true
        chown root:root "$M/@appshare" 2>/dev/null || true
        chmod 0711 "$M/@appshare" 2>/dev/null || true
    fi
done

MOUNTS="$MOUNTS" python3 - <<'PY'
import os

mounts = [m.strip() for m in os.environ.get("MOUNTS", "/vol1").split(",") if m.strip()]
scanned = 0
synced = 0
errors = 0

for m in mounts:
    root = os.path.join(m, "@appshare")
    if not os.path.isdir(root):
        continue
    for dirpath, dirnames, filenames in os.walk(root):
        entries = [dirpath] + [os.path.join(dirpath, d) for d in dirnames + filenames]
        for p in entries:
            scanned += 1
            try:
                names = os.listxattr(p)
                if "system.trim_acl" in names or "user.trim_acl" in names:
                    raw = os.getxattr(p, "system.trim_acl")
                    os.setxattr(p, "system.trim_acl", raw)
                    synced += 1
            except OSError:
                errors += 1
        if scanned > 50000:
            break

print(f"[trim-acl-posix] 存量 ACL 同步完成: synced={synced}, errors={errors}")
PY
