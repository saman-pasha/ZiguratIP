#!/bin/sh
# LIBRARY/CACHE_MODE, each of its three modes, against a real server.
#
#   Test/run-cache-e2e.sh [MODE...]
#
# NONE is the one to develop with: an object compiled again is what a
# connection's next transaction gets, and nothing is restarted. Through 1.0.7
# the server closed an object as a call of it returned, while the transaction
# still held index entries that name it, and the first commit after an insert
# ended the server. Nothing had asked: every other test runs on GLOBAL.
#
# So every mode is given the same work -- Test/cache-probe.cpp, over the tables
# of Test/rpc/cache.parsi -- and has to answer the same, and so does a server
# started again over the store it left. Then a procedure is compiled again
# underneath it, which NONE sees at once and a cache only after a restart. And
# last a table's first callers come all at one moment, to servers on new
# stores: that stood 1.0.7 still for good, in any mode. On Linux a server that
# commits after every call is made to fail one of those commits as well, which
# the call has to say (Test/refuse-commit.cpp).
#
# It has a home, a store and ports of its own, and neither needs nor disturbs a
# server already running. Half a minute, most of it the compiler's.

set -e

HERE=$(cd "$(dirname "$0")" && pwd)
TRUNK=$(cd "$HERE/.." && pwd)
HOME_DIR="$TRUNK/home"
MODES=${*:-NONE LOCAL GLOBAL}

if [ ! -x "$HOME_DIR/bin/ziguratip" ] || [ ! -x "$HOME_DIR/bin/parsi" ]; then
  echo "build first: make -C $TRUNK" >&2
  exit 1
fi

export DYLD_LIBRARY_PATH="$HOME_DIR/lib:$DYLD_LIBRARY_PATH"
export LD_LIBRARY_PATH="$HOME_DIR/lib:$LD_LIBRARY_PATH"

ZPORT=${ZPORT:-2165}
HPORT=${HPORT:-2195}

WORK=$(mktemp -d "${TMPDIR:-/tmp}/ziguratip-cache.XXXXXX")
LOG="$WORK/server.log"
PROBE="$WORK/cache-probe"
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
    "$HERE/cache-probe.cpp" \
    -lConnector -lCore -lStreamIO -lType -lSocketIO -lCryptography \
    -lEncoding -lConfiguration -lThreading -lLibrary -lCompression -lpthread

REFUSE=
if [ "$(uname)" = Linux ]; then
  "${CXX:-c++}" -O2 -Wall -std=c++17 -shared -fPIC -I"$HOME_DIR/include" -o "$WORK/refuse.so" \
      "$HERE/refuse-commit.cpp" -L"$HOME_DIR/lib" -lCore -ldl
  REFUSE="$WORK/refuse.so"
fi

for port in $ZPORT $HPORT; do
  if "$PROBE" up "$port" 0; then
    echo "something is already listening on $port; stop it first" >&2
    exit 1
  fi
done

# ---------------------------------------------------------------------------
# A home of its own: the installed programs, and nothing else in common
# ---------------------------------------------------------------------------

mkdir "$WORK/home"
for part in bin lib include etc http; do ln -s "$HOME_DIR/$part" "$WORK/home/$part"; done
for part in ld obj tmp catalog log data; do mkdir "$WORK/home/$part"; done
export ZIGURATIP_HOME="$WORK/home"

answer_is() {
  printf 'PROCEDURE cachetest::answer()\nRETURNS Long\nBEGIN\n    RETURN %s;\nEND\n' "$1" > "$WORK/answer$1.parsi"
}
answer_is 1
answer_is 2

compile() {
  if ! (cd "$WORK" && "$HOME_DIR/bin/parsi" "$1") > "$WORK/parsi.log" 2>&1; then
    echo "it does not compile: $1" >&2
    tail -5 "$WORK/parsi.log" >&2
    exit 1
  fi
}

echo "compiling Test/rpc/cache.parsi"
compile "$HERE/rpc/cache.parsi"

# start <mode> [library]: a server over whatever store there is, the library
# preloaded into it
start() {
  sed -e "s/^	PORT: 2160/	PORT: $ZPORT/" \
      -e "s/^	PORT: 2190/	PORT: $HPORT/" \
      -e "s/^	CACHE_MODE: .*/	CACHE_MODE: $1/" \
      "$HOME_DIR/etc/ziguratip.conf" > "$WORK/ziguratip.conf"
  LD_PRELOAD="$2" REFUSE_COMMIT="$WORK/refuse" \
    "$HOME_DIR/bin/ziguratip" --config="$WORK/ziguratip.conf" > "$LOG" 2>&1 < /dev/null &
  SERVER_PID=$!
  if ! "$PROBE" up "$ZPORT" 20 || ! "$PROBE" up "$HPORT" 20; then
    echo "the server did not come up:" >&2
    tail -20 "$LOG" >&2
    exit 1
  fi
}

new_store() {
  stop_server
  rm -rf "$WORK/home/data"
  mkdir "$WORK/home/data"
}

alive() {
  if kill -0 "$SERVER_PID" 2>/dev/null; then echo up; else echo gone; fi
}

for MODE in $MODES; do
  echo
  echo "$MODE"
  compile "$WORK/answer1.parsi"
  new_store
  start "$MODE"

  "$PROBE" work "$ZPORT" "$HPORT" > "$WORK/work.txt" 2>&1 || STATUS=1
  grep -v '^counts' "$WORK/work.txt" | sed 's/^/  /'
  COUNTS=$(grep '^counts' "$WORK/work.txt" || echo "no counts: it did not get that far")
  check "the server is up" "up" "$(alive)"

  # nobody has a transaction open: what NONE still holds is the one object a
  # model in the pool came from
  if [ "$MODE" = NONE ] && [ -r "/proc/$SERVER_PID/maps" ]; then
    check "and has one of the test's objects open, the pooled model's" "CACHETEST::ASK_MODEL" \
          "$(sed -n 's/.*lib_\(CACHETEST::.*\)_\.so.*/\1/p' "/proc/$SERVER_PID/maps" | sort -u | tr '\n' ' ' | sed 's/ $//')"
  fi

  case $MODE in
    NONE) THEN="1 then 2" ;;
    *)    THEN="1 then 1" ;;
  esac
  check "a procedure compiled again, and the connection's next transaction" "$THEN" \
        "$("$PROBE" reload "$ZPORT" "cd '$WORK' && '$HOME_DIR/bin/parsi' answer2.parsi > parsi.log 2>&1")"

  stop_server
  start "$MODE"
  check "started again, it answers the same" "$COUNTS" "$("$PROBE" ask "$ZPORT")"
  check "     and with the procedure as it was compiled last" "2 then 2" "$("$PROBE" reload "$ZPORT" true)"

  for n in 1 2 3 4 5 6 7 8; do
    new_store
    start "$MODE"
    "$PROBE" first "$ZPORT" 5 > "$WORK/first.txt" 2>&1 || break
  done
  grep -v '^ok' "$WORK/first.txt" | sed 's/^/  /' || true
  check "a table's first callers all at one moment, on eight new stores" "8 answered" \
        "$n $(grep -q '^ok' "$WORK/first.txt" && echo answered || echo did not)"
  stop_server
  if [ -n "$REFUSE" ]; then
    start "$MODE" "$REFUSE"
    "$PROBE" refused "$ZPORT" "$WORK/refuse" "$HPORT" > "$WORK/refused.txt" 2>&1 || STATUS=1
    sed 's/^/  /' "$WORK/refused.txt"
    check "     and the server goes on" "up" "$(alive)"
    stop_server
  fi
done

echo
if [ "$STATUS" -eq 0 ]; then echo "cache modes: PASS"; else echo "cache modes: FAILED"; fi
exit $STATUS
