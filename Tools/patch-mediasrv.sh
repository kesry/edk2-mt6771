#!/bin/sh
# Patch mediasrv.service in place instead of shipping a drop-in.
#
# The drop-in that used to be generated set ExecStart= without first clearing the
# vendor one, so systemd saw two ExecStart lines and refused the unit:
#   mediasrv.service: Service has more than one ExecStart= setting ... Refusing.
# mediasrv is what serves music/film streams, so it never started.
#
# This rewrites the service section: one ExecStart, the soft-decode library path,
# the LD_PRELOAD hook set, and a restart policy.
#
# Usage:
#   patch-mediasrv.sh <path-to-mediasrv.service>     # inside an image tree
#   FRESH=1 patch-mediasrv.sh                        # on a running system
set -eu

LD_PRELOAD_VAL=${LD_PRELOAD_VAL:-/opt/fnnas/hook/nodri.so:/opt/fnnas/hook/nodmaheap.so:/opt/fnnas/hook/fakecompat.so}
LD_LIBRARY_VAL=${LD_LIBRARY_VAL:-/usr/trim/lib/mediasrv/lib:/usr/trim/lib}
EXEC=${EXEC:-/usr/trim/bin/mediasrv}

UNIT=${1:-}
if [ -z "$UNIT" ]; then
  UNIT=$(find /usr/lib/systemd/system /lib/systemd/system -maxdepth 1 -name 'mediasrv.service' 2>/dev/null | head -1 || true)
fi
[ -n "$UNIT" ] && [ -f "$UNIT" ] || { echo "mediasrv.service not found" >&2; exit 1; }

# A drop-in that overrides ExecStart must clear it first; ours never did.
for d in /etc/systemd/system/mediasrv.service.d "$(dirname "$UNIT")/mediasrv.service.d"; do
  if [ -d "$d" ]; then
    if grep -q '^ExecStart=' "$d"/*.conf 2>/dev/null; then
      rm -rf "$d"
      echo "removed stale drop-in $d"
    fi
  fi
done

TMP=$(mktemp)
awk -v exec="$EXEC" -v pre="$LD_PRELOAD_VAL" -v lib="$LD_LIBRARY_VAL" '
  BEGIN { in_service = 0 }
  /^\[Service\]/ {
    print
    print "Type=simple"
    print "ExecStart=" exec " -o /usr/trim/logs/mediasrv.log -a /var/run/mediasrv.socket"
    print "Environment=LD_LIBRARY_PATH=" lib
    print "Environment=LD_PRELOAD=" pre
    print "Restart=always"
    print "RestartSec=5"
    in_service = 1
    next
  }
  /^\[/ { in_service = 0 }
  in_service && /^[[:space:]]*(Type|ExecStart|Restart|RestartSec)=/ { next }
  in_service && /^[[:space:]]*Environment=(LD_PRELOAD|LD_LIBRARY_PATH)=/ { next }
  { print }
' "$UNIT" > "$TMP"

[ -s "$TMP" ] || { echo "patch produced an empty file" >&2; rm -f "$TMP"; exit 1; }
mv "$TMP" "$UNIT"
echo "patched $UNIT"
grep -c '^ExecStart=' "$UNIT" | sed 's/^/   ExecStart lines: /'
