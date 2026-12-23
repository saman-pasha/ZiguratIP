#!/bin/sh
# Two clients and one row, against a real server: Test/update-probe.cpp over the
# procedures of Test/rpc/update.parsi.
#
# The second to write a row waits for the first; and then it writes on the new
# row, or is refused, as its isolation level says (doc/concurrency.md). Through
# 1.0.8 it wrote on the row as it had been, and the table held two of it. The
# engine's own check is MVCCS-cicili/update-check.cpp; what this one adds is the
# way a client comes to it -- the compiler's UPDATE, a connection whose
# transactions begin by themselves, a level a procedure asks for.
#
# It has a home, a store and ports of its own, and neither needs nor disturbs a
# server already running.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
TRUNK=$(cd "$HERE/.." && pwd)
HOME_DIR="$TRUNK/home"

if [ ! -x "$HOME_DIR/bin/ziguratip" ] || [ ! -x "$HOME_DIR/bin/parsi" ]; then
  echo "build first: make -C $TRUNK" >&2
  exit 1
fi

export DYLD_LIBRARY_PATH="$HOME_DIR/lib:$DYLD_LIBRARY_PATH"
export LD_LIBRARY_PATH="$HOME_DIR/lib:$LD_LIBRARY_PATH"

ZPORT=${ZPORT:-2166}
HPORT=${HPORT:-2196}
WORK=$(mktemp -d "${TMPDIR:-/tmp}/ziguratip-update.XXXXXX")
PROBE="$WORK/update-probe"
SERVER_PID=

stop_server() {
  if [ -n "$SERVER_PID" ]; then
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
    SERVER_PID=
  fi
}
trap 'stop_server; rm -rf "$WORK"' EXIT INT TERM

echo "building the probe"
"${CXX:-c++}" -O2 -Wall -std=c++17 -I"$HOME_DIR/include" -L"$HOME_DIR/lib" -o "$PROBE" \
    "$HERE/update-probe.cpp" \
    -lConnector -lCore -lStreamIO -lType -lSocketIO -lCryptography \
    -lEncoding -lConfiguration -lThreading -lLibrary -lCompression -lpthread

if "$PROBE" up $ZPORT 0; then
  echo "something is already listening on $ZPORT; stop it first" >&2
  exit 1
fi

mkdir "$WORK/home"
for part in bin lib include etc http; do ln -s "$HOME_DIR/$part" "$WORK/home/$part"; done
for part in ld obj tmp catalog log data; do mkdir "$WORK/home/$part"; done
export ZIGURATIP_HOME="$WORK/home"

echo "compiling Test/rpc/update.parsi"
if ! (cd "$WORK" && "$HOME_DIR/bin/parsi" "$HERE/rpc/update.parsi") > "$WORK/parsi.log" 2>&1; then
  echo "it does not compile:" >&2
  tail -5 "$WORK/parsi.log" >&2
  exit 1
fi

# serve LEVEL CHECKS: a server whose configured level is LEVEL, over an empty
# store, asked CHECKS of the probe's
STATUS=0
serve() {
  rm -rf "$WORK/home/data"; mkdir "$WORK/home/data"
  sed -e "s/^	PORT: 2160/	PORT: $ZPORT/" -e "s/^	PORT: 2190/	PORT: $HPORT/" \
      -e "s/^	ISOLATION_LEVEL: .*/	ISOLATION_LEVEL: $1/" \
      "$HOME_DIR/etc/ziguratip.conf" > "$WORK/ziguratip.conf"
  "$HOME_DIR/bin/ziguratip" --config="$WORK/ziguratip.conf" > "$WORK/server.log" 2>&1 < /dev/null &
  SERVER_PID=$!
  if ! "$PROBE" up $ZPORT 20; then
    echo "the server did not come up:" >&2
    tail -20 "$WORK/server.log" >&2
    exit 1
  fi
  HPORT=$HPORT "$PROBE" "$2" $ZPORT > "$WORK/$2.txt" 2>&1 || STATUS=1
  sed 's/^/  /' "$WORK/$2.txt"
  kill -0 "$SERVER_PID" 2>/dev/null || { echo "  FAIL the server is gone"; STATUS=1; }
  stop_server
}
serve READ-COMMITTED work
echo "  -- a server whose level is SERIALIZABLE"
serve SERIALIZABLE turns

echo
if [ "$STATUS" -eq 0 ]; then echo "two clients and one row: PASS"; else echo "two clients and one row: FAILED"; fi
exit $STATUS
