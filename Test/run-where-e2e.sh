#!/bin/sh
# A WHERE by an index and without one, against a real server: Test/where-probe.cpp
# writes some four hundred questions as Parsi, over four tables of the same rows --
# one with no key, the others with keys of one, two and three columns, of every
# kind a key can be -- and asks each of them. All four must say the same.
#
# Through 1.0.11 they did not: an OR below a key's first column handed a row out
# twice, `price < 5' over a Double's key missed what is above zero, a ULong's key
# hid everything from 2^63 up, and some ordinary questions ended the compiler.
#
# It has a home, a store and ports of its own, and neither needs nor disturbs a
# server already running. The questions are compiled without optimisation, four
# files at a time: what is asked is what a walk hands out, not how fast.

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

ZPORT=${ZPORT:-2167}
HPORT=${HPORT:-2197}
WORK=$(mktemp -d "${TMPDIR:-/tmp}/ziguratip-where.XXXXXX")
PROBE="$WORK/where-probe"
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
    "$HERE/where-probe.cpp" \
    -lConnector -lCore -lStreamIO -lType -lSocketIO -lCryptography \
    -lEncoding -lConfiguration -lThreading -lLibrary -lCompression -lpthread

if "$PROBE" up $ZPORT 0; then
  echo "something is already listening on $ZPORT; stop it first" >&2
  exit 1
fi

mkdir "$WORK/home" "$WORK/src"
for part in bin lib include http; do ln -s "$HOME_DIR/$part" "$WORK/home/$part"; done
for part in ld obj tmp catalog log data; do mkdir "$WORK/home/$part"; done
cp -R "$HOME_DIR/etc" "$WORK/home/etc"
sed -e "s/^	PORT: 2160/	PORT: $ZPORT/" -e "s/^	PORT: 2190/	PORT: $HPORT/" \
    -e "s/^\(	CPP_FLAGS: .*\)-O3/\1-O0/" \
    "$HOME_DIR/etc/ziguratip.conf" > "$WORK/home/etc/ziguratip.conf"
export ZIGURATIP_HOME="$WORK/home"

"$PROBE" write "$WORK/src"
echo "compiling $(ls "$WORK/src" | wc -l | tr -d ' ') files of questions"
compile() {
  for f in "$@"; do
    if ! (cd "$WORK" && "$HOME_DIR/bin/parsi" "$f") > "$f.log" 2>&1; then echo "$f" >> "$WORK/bad"; fi
  done
}
compile "$WORK/src/tables.parsi"
set -- "$WORK"/src/ask*.parsi
n=0
for lane in 0 1 2 3; do
  mine=
  i=0
  for f in "$@"; do [ $((i % 4)) -eq $lane ] && mine="$mine $f"; i=$((i + 1)); done
  # the paths are this script's own and hold no space
  compile $mine &
done
wait
if [ -f "$WORK/bad" ]; then
  while read -r f; do echo "it does not compile: $(basename "$f")" >&2; tail -4 "$f.log" >&2; done < "$WORK/bad"
  exit 1
fi

"$HOME_DIR/bin/ziguratip" > "$WORK/server.log" 2>&1 < /dev/null &
SERVER_PID=$!
if ! "$PROBE" up $ZPORT 20; then
  echo "the server did not come up:" >&2
  tail -20 "$WORK/server.log" >&2
  exit 1
fi

STATUS=0
"$PROBE" work $ZPORT > "$WORK/work.txt" 2>&1 || STATUS=1
sed 's/^/  /' "$WORK/work.txt"
kill -0 "$SERVER_PID" 2>/dev/null || { echo "  FAIL the server is gone"; STATUS=1; }

echo
if [ "$STATUS" -eq 0 ]; then echo "a WHERE and its keys: PASS"; else echo "a WHERE and its keys: FAILED"; fi
exit $STATUS
