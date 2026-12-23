#!/bin/sh
# Transpile + compile + link the Cicili MVCCS. Run from anywhere.
# The transpiler runs from its own checkout (its builtins live there) and
# changes into each target's directory itself, so "./" imports resolve
# beside the target.
# NO ABSOLUTE PATH TO ANYBODY'S HOME. This file and everything it names
# used to spell one developer's checkout -- /home/user/... -- into
# .cicili includes, link flags, test sources and the drift check below,
# 51 times across this directory. The workspace therefore built on
# exactly one machine, and the first attempt to build it anywhere else
# died at `cannot find -lMVCCS' with the real cause fifty lines up. The
# headers this engine needs are published into ../home/include by every
# other project's `headers' target, and this one now includes them the
# way the rest of the repository does: by name, found relatively.
CICILI=${CICILI:-$HOME/cicili}
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$ROOT/tools/cc/env.sh"
LIBDIR=$(cd "$HERE/.." && pwd)/home/lib
mkdir -p "$LIBDIR"
set -e
cd "$CICILI"
# LD_LIBRARY_PATH rather than an rpath: the rpath these two carried was
# an absolute path into one developer's home, and a RELATIVE rpath would
# resolve against whatever directory the caller happened to be in. A
# test binary this script runs itself does not need a promise that
# outlives the script.
LIB_ENV="$(cd "$HERE/.." && pwd)/home/lib"
LD_LIBRARY_PATH="$LIB_ENV${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export LD_LIBRARY_PATH
# MVCCS_DEBUG TURNS THE ENGINE'S TRACING ON WITHOUT EDITING A LINE OF IT.
# Cicili's info!/warn!/debug! macros compile away to NOTHING at level 0, so
# an ordinary build carries no trace code at all and this is the only way to
# get any:
#
#   MVCCS_DEBUG=info  sh build.sh   the store's lifecycle: opens and what
#                                   they repaired, every commit's stamp
#   MVCCS_DEBUG=warn  sh build.sh   and the rare paths: a torn record
#                                   salvaged, a keyless page refreed, a
#                                   commit that had to wait for the clock,
#                                   a streams guard waited for or held
#                                   longer than a millisecond
#   MVCCS_DEBUG=debug sh build.sh   and every read with the stream and guard
#                                   it used, every cursor window, every
#                                   synthesised clock value, and every guard
#                                   acquisition with its mode, wait and
#                                   hold. Loud by design -- and loud enough
#                                   that the times it reports are its own
#                                   build's, not a shipped one's.
#
# Every line goes to stderr and carries its thread, because the questions
# these answer are all "which thread, and in what order". See the tracing
# note in mvccs-lib.cicili for which level answers which kind of question,
# and ../README.md for the two bugs that chose these points.
DEBUG_FLAG=""
case "${MVCCS_DEBUG:-}" in
  info)   DEBUG_FLAG="--info"   ;;
  warn)   DEBUG_FLAG="--warn"   ;;
  debug)  DEBUG_FLAG="--debug"  ;;
  syslog) DEBUG_FLAG="--syslog" ;;
  "")     ;;
  *) echo "MVCCS_DEBUG must be one of: info warn debug syslog" >&2; exit 1 ;;
esac
[ -n "$DEBUG_FLAG" ] && echo "== tracing compiled in at $MVCCS_DEBUG, on stderr"

sbcl --script cicili.lisp --release $DEBUG_FLAG "$HERE/mvccs.cicili"
if [ -f "$HERE/schema-test.cicili" ]; then
  sbcl --script cicili.lisp --release $DEBUG_FLAG "$HERE/schema-test.cicili"
fi

# The headers this engine includes live in ../home/include, and every
# project's `headers' target is what puts them there. The workspace's
# top-level `all: headers' does that before any project builds -- but
# THIS SCRIPT ALSO RUNS ON ITS OWN, and in a fresh clone home/include is
# empty. Found by building a relocated clone: the includes resolved on
# the development machine only because years of earlier builds had
# already filled that directory.
INCDIR=$(cd "$HERE/.." && pwd)/home/include
mkdir -p "$INCDIR"
if [ ! -f "$INCDIR/binarystream.hpp" ] || [ ! -f "$INCDIR/zexception.hpp" ]; then
  echo "== publishing the workspace headers first (home/include was empty)"
  make -C "$HERE/.." headers >/dev/null 2>&1 || true
fi
for h in zexception.hpp utility.hpp binarystream.hpp filestream.hpp \
         bufferstream.hpp textstream.hpp; do
  if [ ! -f "$INCDIR/$h" ]; then
    echo "   $h is not in $INCDIR and the engine includes it -- run 'make headers' at the workspace root" >&2
    exit 1
  fi
done
cp "$HERE/engine.hpp" "$HERE/engine-compat.hpp" "$INCDIR/"

# ---- the engine as ONE shared library: libMVCCS.so ------------------
# engine.cicili expands the engine exactly once and adds the engine_*
# wrappers; consumers compile with plain $CXX against engine.hpp.
sbcl --script cicili.lisp --release $DEBUG_FLAG "$HERE/engine.cicili"
"$CXX" -shared "$HERE/.libs/engine.o" -o "$LIBDIR/libMVCCS.so" \
  -L"$LIBDIR" -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"

# THE HEADER MAY NOT DRIFT. engine.hpp copies Pointer and BaseTable
# verbatim from the emitted engine.cpp -- a generated table subclasses
# BaseTable, so the vtable must match to the byte. A drift is a build
# failure here, never a latent crash in a procedure object. And
# engine-compat.hpp's Sequence: a generated sequence object owns the
# struct the engine writes through, so a member the engine has and the
# copy lacks is a write past the end of a static. Its header said it was
# checked here; it was not, until now.
MVCCS_HERE="$HERE" python3 - <<'PY'
import io, re, sys
import os
here    = os.environ['MVCCS_HERE']
emitted = io.open(os.path.join(here, 'engine.cpp'), encoding='utf-8').read()
header  = io.open(os.path.join(here, 'engine.hpp'), encoding='utf-8').read()
compat  = io.open(os.path.join(here, 'engine-compat.hpp'), encoding='utf-8').read()
def block(src, name):
    m = re.search(r'struct %s \{.*?\n\};' % name, src, re.S)
    return re.sub(r'\s+', ' ', m.group(0)) if m else None
bad = 0
for name, copy, label in (('Pointer', header, 'engine.hpp'),
                          ('BaseTable', header, 'engine.hpp'),
                          ('BTreeIndex', header, 'engine.hpp'),
                          ('Sequence', compat, 'engine-compat.hpp')):
    e, h = block(emitted, name), block(copy, name)
    h = h and h.replace('Zigurat::binarystream','binarystream')
    if e is None or e != h:
        print(label, 'DRIFTED from engine.cpp on struct', name); bad = 1
sys.exit(bad)
PY

# and the keystone consumer: a plain C++ compiler, engine.hpp,
# libMVCCS.so only -- no Cicili, no engine sources
"$CXX" -O3 "$HERE/consumer-test.cpp" -o "$HERE/consumer_test" -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
"$HERE/consumer_test"

# the contention suite: the old Test/test_contention.cpp scenarios, run
# through engine-compat.hpp -- the exact surface a compiled object uses --
# with each "connection" a thread holding its own transaction
"$CXX" -O3 -std=c++17 "$HERE/contention-test.cpp" -o "$HERE/contention_test" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lType -lCryptography -lpthread \
  -Wl,-rpath,"$LIBDIR"
"$HERE/contention_test"

# the carry-over acceptance: a store the OLD engine wrote, opened by the
# NEW one -- rows carry byte-identically, indexes rebuild. The old engine
# is retired, so the store is GOLDEN: the last one carryover-old.cpp ever
# wrote, checked in under golden/, handed to the reader as a scratch copy
# (the reader writes into it -- an update and an insert are part of the
# proof).
"$CXX" -O3 -std=c++17 "$HERE/carryover-new.cpp" -o "$HERE/carryover_new" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lType -lpthread \
  -Wl,-rpath,"$LIBDIR"
# a checkout without the golden pair cannot prove carry-over -- "no golden
# here" and "the reader is wrong" are different findings, so it SKIPs
if [ -f "$HERE/golden/carryover-hexmap.bin" ]; then
  cp "$HERE/golden/carryover-hexmap.bin" /tmp/mvccs-carryover-hexmap.bin
  cp "$HERE/golden/carryover-data.bin"   /tmp/mvccs-carryover-data.bin
  LD_LIBRARY_PATH="$LIBDIR" "$HERE/carryover_new"
else
  echo "carry-over: SKIP (no golden store in this checkout)"
fi

# ageing is bounded: the slowdown a working store accumulates is real,
# the reclaim pass returns the cost and converges, steady churn+reclaim
# stays flat, and the store file plateaus. The structural checks are
# deterministic; the timing ratios carry 3x headroom on purpose.
"$CXX" -O3 -std=c++17 "$HERE/ageing-test.cpp" -o "$HERE/ageing_test" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
LD_LIBRARY_PATH="$LIBDIR" "$HERE/ageing_test"

# DEFERRED INDEX MAINTENANCE, pinned both ways. A transaction's entries in
# its non-unique indexes queue during its inserts and are mapped in bulk,
# sorted, at its commit (mvccs-lib.cicili, "Deferred index maintenance");
# every answer here -- own rows before the commit, nothing for another
# transaction until it, unique refusals at the insert, deletes and updates
# of rows still queued, rollbacks that leave nothing -- must be the same
# with the queue on and with MVCCS_DEFER_INDEX=0.
"$CXX" -O3 -std=c++17 "$HERE/defer-check.cpp" -o "$HERE/defer_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
LD_LIBRARY_PATH="$LIBDIR" "$HERE/defer_check"
MVCCS_DEFER_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/defer_check"
# and the same two with every index a tree: with the log on, the plain
# index there is a log, and the queue's tree half is the composite's alone
MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/defer_check"
MVCCS_LOG_INDEX=0 MVCCS_DEFER_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/defer_check"

# THE LOG INDEX, pinned both ways and across the switch. A single-level,
# non-unique index is kept as sorted runs whose entries the rows judge
# (mvccs-lib.cicili, "THE LOG INDEX"); every cursor's answer must be the
# same with MVCCS_LOG_INDEX=0, on either store; and one store is carried
# from a tree to a log, read back, and to a tree again, each step a
# process of its own because the moves happen at an index's attach.
"$CXX" -O3 -std=c++17 "$HERE/log-check.cpp" -o "$HERE/log_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check"
STORE_MAP=1 LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check"
# and with every merge whole, in the commit that completes its set
MVCCS_LOG_MERGE=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check"
MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check"
MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" tree
LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" log
LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" reopen
MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" back
# a merge paced across commits, met half done and taken up again by the
# next process -- paced (the default), whole, and with no log at all
for knob in "" MVCCS_LOG_MERGE=0 MVCCS_LOG_INDEX=0; do
  env $knob LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" pace
  env $knob LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" pacereopen
done
# AN INDEX'S STRUCT COMES AND GOES (1.0.8): a table whose compiled object is
# closed after every transaction and opened at another address, or where
# another table's stood; and a new store's first callers, all at one moment
for knob in "" MVCCS_LOG_INDEX=0 STORE_MAP=1; do
  env $knob LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" objects
  env $knob LD_LIBRARY_PATH="$LIBDIR" "$HERE/log_check" attach
done

# THE TAIL APPEND, and the split that counts its upper half. A key above
# every key goes where the last one went while the hint recorded there
# holds (mvccs-lib.cicili, "THE TAIL APPEND"); unmap_key's merges re-split
# wider than an insert's split, which bt_split_node now counts. The same
# answers with the hint off and with every index a tree (the plain index
# then mapped in bulk at each commit), on either store, and a reopened
# store in a process of its own.
"$CXX" -O3 -std=c++17 "$HERE/tail-check.cpp" -o "$HERE/tail_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
for knob in "" MVCCS_TAIL_HINT=0 MVCCS_LOG_INDEX=0 STORE_MAP=1; do
  env $knob LD_LIBRARY_PATH="$LIBDIR" "$HERE/tail_check"
  env $knob LD_LIBRARY_PATH="$LIBDIR" "$HERE/tail_check" reopen
done

# A VACUUM BESIDE OTHER SESSIONS, and one that does not finish
# (mvccs-lib.cicili, "TRUNCATE BESIDE OTHER SESSIONS"): what everybody else
# sees of a table while its dead rows are freed and its indexes rebuilt; one
# rolled back, one refused memory at each of its requests, one killed. On the
# mapped store, which the server and cocolog open, on the file store, and
# with every index a tree.
"$CXX" -O3 -std=c++17 "$HERE/vacuum-check.cpp" -o "$HERE/vacuum_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
STORE_MAP=1 LD_LIBRARY_PATH="$LIBDIR" "$HERE/vacuum_check"
STORE_MAP=1 MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/vacuum_check"
LD_LIBRARY_PATH="$LIBDIR" "$HERE/vacuum_check"
STORE_MAP=1 LD_LIBRARY_PATH="$LIBDIR" "$HERE/vacuum_check" kill

# TWO SESSIONS AND ONE ROW, or one UNIQUE key (mvccs-lib.cicili, the section
# of that name): what the second to write does once the first has ended, at
# every pair of isolation levels and by every road to a row; and a write that
# is refused, which leaves nothing. On the mapped store, with trees alone, and
# on the file store with every entry mapped at once.
"$CXX" -O3 -std=c++17 "$HERE/update-check.cpp" -o "$HERE/update_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
STORE_MAP=1 LD_LIBRARY_PATH="$LIBDIR" "$HERE/update_check"
STORE_MAP=1 MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/update_check"
MVCCS_LOG_INDEX=0 MVCCS_DEFER_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/update_check"

# A RANGE READ WHILE THE TREE UNDER IT CHANGES (mvccs-lib.cicili, "A WALK AND
# THE SPLIT UNDER IT"): another session's inserts and the walk's own, an UPDATE
# that moves its own key, a TRUNCATE, a rolled back insert and a dropped index in
# the moment a cursor has given the store back. Each row once, and none that the
# statement made. The same three ways as above.
"$CXX" -O3 -std=c++17 "$HERE/range-check.cpp" -o "$HERE/range_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
STORE_MAP=1 LD_LIBRARY_PATH="$LIBDIR" "$HERE/range_check"
STORE_MAP=1 MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/range_check"
MVCCS_LOG_INDEX=0 MVCCS_DEFER_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/range_check"

# A WRITER KILLED AT EVERY WRITE IT MAKES, and what the next process finds
# (mvccs-lib.cicili: dump_control, record_begin, "A WRITER CUT IN THE MIDDLE
# OF A TREE"): the table as it was or as it is, every index holding its rows.
# The trees again where the plain index is one too. -rdynamic, so that a
# wrong cut names the functions the writer stood in.
"$CXX" -O3 -std=c++17 -rdynamic "$HERE/kill-check.cpp" -o "$HERE/kill_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
LD_LIBRARY_PATH="$LIBDIR" "$HERE/kill_check"
MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/kill_check" delete mixed rollback page twice-delete

# ROWS AN OLDER RELEASE DOUBLED, in a store 1.0.8 wrote (golden/README): counted
# by every TRUNCATE, left as they are, and made one where a transaction asks for it
# (mvccs-lib.cicili, "A ROW AN OLDER RELEASE DOUBLED").
"$CXX" -O3 -std=c++17 -rdynamic "$HERE/fork-check.cpp" -o "$HERE/fork_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -Wl,-rpath,"$LIBDIR"
LD_LIBRARY_PATH="$LIBDIR" "$HERE/fork_check"
MVCCS_LOG_INDEX=0 LD_LIBRARY_PATH="$LIBDIR" "$HERE/fork_check"

# THE STORE AS THE SERVER AND COCOLOG OPEN IT (1.1.0): mapped, with a journal
# under it (../StreamIO/storejournal.hpp). Every check above once more over one,
# STORE_MAP=2, and with a checkpoint every 256 KB, which then fall in the middle
# of a transaction.
for knob in A=1 ZIGURATIP_JOURNAL_LIMIT=262144; do
  for check in consumer_test defer_check log_check tail_check vacuum_check update_check range_check; do
    env STORE_MAP=2 $knob LD_LIBRARY_PATH="$LIBDIR" "$HERE/$check"
  done
done
env STORE_MAP=2 LD_LIBRARY_PATH="$LIBDIR" "$HERE/contention_test"

# A MACHINE THAT STOPS AT EVERY WRITE IT MAKES: what its disk could hold is made
# up by the dice for a stop at each call to the three files, and what the next
# process finds there is the last commit that returned, or the one under way.
# A disk that refuses, and what a process keeps in memory and leaves behind.
"$CXX" -O3 -std=c++17 -rdynamic "$HERE/journal-check.cpp" -o "$HERE/journal_check" \
  -I"$HERE" -I"$INCDIR" \
  -L"$LIBDIR" -lMVCCS -lCore -lStreamIO -lpthread -ldl -Wl,-rpath,"$LIBDIR"
LD_LIBRARY_PATH="$LIBDIR" "$HERE/journal_check"
MVCCS_LOG_INDEX=0 JOURNAL_SEED=12 LD_LIBRARY_PATH="$LIBDIR" "$HERE/journal_check" stops
