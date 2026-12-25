#!/bin/bash
# sync-trimacl-posix.sh — 飞牛 TrimACL 权限与原生 POSIX ACL 的持久同步
#
# 作用：
#   1) 保证应用中心公共下载目录对 AppUsers 组可进入（run-as: package 的应用脚本要 exec 这里）
#   2) 保证 @appshare 根目录对 AppUsers 组可穿越但不可列目录（0710）
#   3) 把磁盘上已有的 system.trim_acl 原值重写一遍，触发 trim_acl_shim.ko 同步生成
#      原生 system.posix_acl_access / default（用于模块升级后无需重启转换存量 ACL）
set -u

say() { echo "[trim-acl-posix] $*"; }

MOUNTS=$(cat /sys/module/trim_acl_shim/parameters/mounts 2>/dev/null || echo "/vol1")
say "mounts=$MOUNTS"

for M in $(echo "$MOUNTS" | tr ',' ' '); do
    [ -d "$M" ] || continue

    if [ -d "$M/appcenter-downloads" ] || mkdir -p "$M/appcenter-downloads" 2>/dev/null; then
        chmod 0750 "$M/appcenter-downloads" 2>/dev/null || true
        if getent group AppUsers >/dev/null 2>&1; then
            setfacl -m group:AppUsers:r-x "$M/appcenter-downloads" 2>/dev/null || true
        fi
    fi

    if [ -d "$M/@appshare" ]; then
        if getent group AppUsers >/dev/null 2>&1; then
            chown root:AppUsers "$M/@appshare" 2>/dev/null || true
            chmod 0710 "$M/@appshare" 2>/dev/null || true
        else
            chmod 0711 "$M/@appshare" 2>/dev/null || true
        fi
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
