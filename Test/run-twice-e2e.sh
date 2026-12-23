#!/bin/sh
# A store that has each of its indexes twice, and a sequence, against a real server.
#
#   Test/run-twice-e2e.sh
#
# A server of a release before 1.2.1, started with the machine's clock behind the
# store's, saw no catalogue row for an index and made a second one, with a tree of
# its own; a sequence began anew the same way. 1.2.1 let one of a pair go and had
# whoever attached the index build it again, which no compiled object did: every
# lookup by a key missed the rows of the other tree, a primary key that was taken
# was given out twice, and numbers that had been drawn were drawn again.
#
# So such a store is made by hand here (Test/twice-probe.cpp), and a server started
# over it, in each cache mode, has to find every row by each key, refuse a key that
# is taken, and go on from the number that went furthest -- with the objects as they
# were compiled -- and to say so once, and not at the start after it.
#
# It has a home, a store and ports of its own, and neither needs nor disturbs a
# server already running. Twenty seconds, most of it the compiler's.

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

WORK=$(mktemp -d "${TMPDIR:-/tmp}/ziguratip-twice.XXXXXX")
LOG="$WORK/server.log"
PROBE="$WORK/twice-probe"
SERVER_PID=
STATUS=0

stop_server() {
  if [ -n "$SERVER_PID" ]; then
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
    SERVER_PID=
  fi
}
trap 'stop_server; rm -rf "$WORK"' EXIT INT TERM

check() {
  # check <what> <expected> <got>
  if [ "$2" = "$3" ]; then
    echo "  ok   $1"
  else
    echo "  FAIL $1: want [$2], got [$3]"
    STATUS=1
  fi
}

echo "building the probe"
"${CXX:-c++}" -O2 -Wall -std=c++17 -I"$HOME_DIR/include" -L"$HOME_DIR/lib" -o "$PROBE" \
    "$HERE/twice-probe.cpp" \
    -lMVCCS -lConnector -lCore -lStreamIO -lType -lSocketIO -lCryptography \
    -lEncoding -lConfiguration -lThreading -lLibrary -lCompression -lpthread -ldl

for port in $ZPORT $HPORT; do
  if "$PROBE" up "$port" 0; then
    echo "something is already listening on $port; stop it first" >&2
    exit 1
  fi
done

mkdir "$WORK/home"
for part in bin lib include etc http; do ln -s "$HOME_DIR/$part" "$WORK/home/$part"; done
for part in ld obj tmp catalog log data; do mkdir "$WORK/home/$part"; done
export ZIGURATIP_HOME="$WORK/home"

echo "compiling Test/rpc/twice.parsi"
if ! (cd "$WORK" && "$HOME_DIR/bin/parsi" "$HERE/rpc/twice.parsi") > "$WORK/parsi.log" 2>&1; then
  echo "it does not compile" >&2
  tail -5 "$WORK/parsi.log" >&2
  exit 1
fi

start() {
  sed -e "s/^	PORT: 2160/	PORT: $ZPORT/" \
      -e "s/^	PORT: 2190/	PORT: $HPORT/" \
      -e "s/^	CACHE_MODE: .*/	CACHE_MODE: $1/" \
      "$HOME_DIR/etc/ziguratip.conf" > "$WORK/ziguratip.conf"
  "$HOME_DIR/bin/ziguratip" --config="$WORK/ziguratip.conf" > "$LOG" 2>&1 < /dev/null &
  SERVER_PID=$!
  if ! "$PROBE" up "$ZPORT" 20; then
    echo "the server did not come up:" >&2
    tail -20 "$LOG" >&2
    exit 1
  fi
}

for MODE in GLOBAL NONE; do
  echo
  echo "$MODE"
  rm -rf "$WORK/home/data"
  mkdir "$WORK/home/data"
  start "$MODE"
  check "a store of 60 rows and 7 numbers" "60 stood 7" "$("$PROBE" put "$ZPORT" 1 60) $("$PROBE" draw "$ZPORT" 7)"
  stop_server
  PAGE=$(tr -dc 0-9 < "$WORK/home/data/pagesize" 2>/dev/null || true)
  check "its indexes there twice, and its sequence" "yes" \
        "$([ "$("$PROBE" double "$WORK/home/data" "${PAGE:-8192}")" -ge 2 ] && echo yes || echo no)"

  start "$MODE"
  check "the next server says so" "1" "$(grep -c '^Indexes rebuilt: .* twice' "$LOG")"
  check "every row is found by each key" "60 by id, 60 by name, 60 in all" "$("$PROBE" look "$ZPORT" 1 60)"
  check "a key that is taken is taken" "0 stood" "$("$PROBE" put "$ZPORT" 1 60)"
  check "and one that is not is not" "20 stood" "$("$PROBE" put "$ZPORT" 61 80)"
  check "a connection is over once a call was refused, and no commit says yes on it" "refused refused refused done 0" "$("$PROBE" after "$ZPORT" 5 999)"
  check "the sequence goes on from where it had got to" "1008" "$("$PROBE" draw "$ZPORT" 1)"
  stop_server

  start "$MODE"
  check "the one after that has nothing to say" "0" "$(grep -c '^Indexes rebuilt' "$LOG" || true)"
  check "and every row, and the next number" "80 by id, 80 by name, 80 in all 1009" "$("$PROBE" look "$ZPORT" 1 80) $("$PROBE" draw "$ZPORT" 1)"
  stop_server
done

echo
if [ "$STATUS" -eq 0 ]; then echo "result   : PASS"; else echo "result   : FAIL"; fi
exit $STATUS
