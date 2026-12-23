# Concurrency

What the server does when more than one client is talking to it at once: what
holds, what it costs, and where the limits are.

## The shape of it

A connection to the binary port gets **one worker thread and one transaction**,
and keeps both for its whole life. So:

* `SERVER/POOL_SIZE` is the most clients that can be connected at once, not a
  throughput knob. See [configuration.md](configuration.md).
* Every call down one connection is part of the same transaction until the
  client commits or rolls back. See [transaction.md](transaction.md).

Zeytun is the other way round: an HTTP request is one transaction, opened before
the page runs and committed when it returns.

## What is shared, and what protects it

Each thread has its own transaction — `Memory::transaction` is
`static thread_local` — but **not its own page store**. `_hexmap_io` and
`_data_io` are one pair of streams shared by every thread in the process.

A seek and the read that follows it are therefore one operation. Let another
thread in between them and the read comes back from that thread's file position:
the bytes are taken for a chunk header, a size, an address, and what surfaces is

```
hexmap ends inside the chunk at 29987569464559153
```

with an address out of nowhere — or a `Pointer` assembled from somebody else's
offset, a walk into it, and the server gone.

`Streams` (the engine, `MVCCS-cicili/mvccs-lib.cicili`) is what stops that. It is a guard over
both mutexes with two properties that a plain `lock_guard` pair cannot have:

* **It nests.** `online_insert` holds the streams and then calls `object.map()`,
  which is the row's indexes — and an index has to take them itself, because
  procedure code reaches `cursor_equal` directly with nothing held. `std::mutex`
  is not recursive, so an index that locked unconditionally would deadlock the
  write path. A guard on a thread that already holds them owns nothing and does
  nothing.
* **It can be handed back.** A scan cannot hold the streams across a caller's
  callback: the callback is procedure code and the ordinary thing for it to do
  is update the row it was just handed. `Memory::_cursor` and
  `BTreeIndex::_cursor_output` release them around it; `_check_lock` releases
  them while it waits for somebody else's row lock. `Memory::Streams::held()` is
  null exactly while this thread holds nothing, so anything reached inside one
  of those windows takes them properly.

Everything that touches the store goes through it: the table API, the B-tree
indexes, sequences, commit, rollback and truncate.

**The indexes did not, until recently.** `BTreeIndex` reached into `Memory`'s
streams directly and took no lock at all, so any `WHERE indexed_column == value`
from two connections at once was the race above. It never showed in the test
suite because nothing in the tree used an index from two threads; it showed the
moment a real client did. `Test/test_contention.cpp` is that case, and several
more like it.

## What the isolation levels mean here

| level | what a scan does |
|---|---|
| `READ UNCOMMITTED` | takes rows as it finds them, staged or not |
| `READ COMMITTED` | takes the version of every row that was current when the statement began, and waits for nobody |
| `REPEATABLE READ` | takes the rows that were there when the statement began, each as it is now, and marks them: one another transaction is writing, or has marked, is waited for |
| `SNAPSHOT` | takes the version of every row that was current when the transaction began, and waits for nobody |
| `SERIALIZABLE` | reads as `REPEATABLE READ` does, one transaction at a time, server wide |

### Two clients write one row

The second waits for the first. When the first has committed, there is a new row,
and what the second does is its level's to say:

| the second's level | what becomes of its `UPDATE` or `DELETE` |
|---|---|
| `READ UNCOMMITTED`, `READ COMMITTED` | done, on the new row: the `WHERE` is asked of it again and the `SET` worked out from it. If the row is gone, or the `WHERE` no longer holds of it, it is not written |
| `REPEATABLE READ`, `SNAPSHOT`, `SERIALIZABLE` | refused: `row changed by another transaction: roll back and try again` |

If the first rolls back instead, the second goes on with the row as it was. (At
`READ UNCOMMITTED` a row somebody is deleting is gone already, whatever comes of
it.) This is what PostgreSQL does. Two clients that each run `UPDATE
counters SET n = n + 1 WHERE id == 1;` add two between them, with nothing asked
of either.

The three upper levels refuse because of what the transaction may have READ. It
read `n`, worked something out, and is about to write the answer; if the row has
changed since its first statement, the answer is about a row that is no more. At
`READ COMMITTED` a transaction that works like that writes over the other's change
-- say it in one `UPDATE`, or ask for a higher level.

Whoever is refused rolls back and begins again, and a procedure can do that by
itself. The refusal's code is 9391, which means that and nothing else:

```parsi
WHILE done == 0 BEGIN
    TRY BEGIN
        TRANSACTION ISOLATION LEVEL SNAPSHOT;
        SELECT had = n FROM counters WHERE id == p_id;
        UPDATE counters SET n = had + p_by WHERE id == p_id;
        TRANSACTION COMMIT;
        SET done = 1;
    END CATCH ex AS Exception BEGIN
        TRANSACTION ROLLBACK;
        IF ex.code() <> 9391 BEGIN THROW ex; END
    END
END
```

**Through 1.0.8 the second write was made on the row as it had been.** The table
then held two live rows where there was one, or the second write was dropped and
nothing said, as the two levels fell: of 1 500 cases of two writers, 446 ended
wrong. A store may still hold such twins; nothing splits a row now, and nothing
joins the ones there are.

### Two clients want one UNIQUE key

The second waits here too, at every level: refused with `unique key` if the first
commits, and let if it rolls back. Through 1.0.8 it asked as a reader does, which
at `READ COMMITTED` and `SNAPSHOT` does not see a row that is not committed: both
had the key.

A write that is refused leaves nothing of itself. A procedure that catches
`unique key` (code 1063) goes on with its transaction, and commits without that
row; through 1.0.8 the row stayed.

### Two that wait for each other

One client has row 1 and wants row 2, the other has row 2 and wants row 1. The one
whose wait would close the circle is refused at once, with the same code 9391:
`two transactions wait for each other: roll back and try again`. The other goes on.
A turn at `SERIALIZABLE` is no part of this: a circle through that ends by its
timeout.

### READ COMMITTED does not wait, and that matters

A reader at this level never queues behind a writer. It does not need to: an
update writes the new version to a *new* address and leaves the old one where it
is until it commits, so the version the reader is entitled to see is already
sitting at the address it is looking at.

It used to wait, because reads went through `_check_lock` — which is a *writer's*
question, "may I have this row?", and the only answer to that is to wait. The
cost was not just latency. The wait was long enough for the writer to commit
while the reader stood there, so the version being waited on was retired and its
replacement was at an address the scan had already gone past: **a transaction
that had done nothing but read saw neither version of a row that existed
throughout**. A client polling for the presence of a row that was being rewritten
was told, for the whole length of the rewrite, that it did not exist.

`Memory::_read_committed` is the rule now, and it is short: your own staged work
counts, anybody else's does not, and what is left is whatever was committed at
this address. A writer still waits for a writer, and it still times out rather than wedging.

### A statement sees one version of the store

Not waiting is not enough on its own, because **a scan spans time**. It visits
addresses in order and takes a while about it, while a writer puts a replacement
row wherever the allocator has room. If the two interleave freely, a scan can
pass a replacement before it is committed and then find the original retired —
the row missing — or see the original and then reach the committed replacement,
and count the same row twice. Neither is a torn read; both are wrong. Measured
before the fix: 865 double counts in a single run of three scanners against one
writer.

So a reader decides every row against a single point in time, taken once when the
statement begins (`Memory::Statement`, held by table scans and index walks
alike). Each version of a row carries when it was committed and when it was
superseded, and `Memory::_alive_at` asks the obvious question of the two. An
update stamps the old version's death and the new one's birth with the **same**
commit time, so the two conditions change over at the same instant: exactly one
version of a row satisfies them for any given time, and never both.

**That needed a better clock.** The stamps were `std::time(0)` — one second — and
two versions of a row born and retired inside the same second are
indistinguishable, which under any load at all is all of them.
`Memory::version_time` is microseconds and strictly increasing within the
process, so no two commits ever share a stamp. It goes in the same 8-byte
`time_t` fields, so the on-disk control block is the shape it always was; a store
written by an older build has second-scale stamps in it, which read as "committed
long ago" and "retired long ago" — both the right answer.

One trap worth knowing about, because it cost an afternoon: `modify_time` only
means *died* when `offline_state` says so. `_offline_update` rewrites a row in
place and stamps `modify_time` on it while it is still perfectly current — that
is how the index catalogue records a root address and how a B-tree key records
its value chain. Reading that stamp as a death makes every index invisible, so a
reopened store looks empty and quietly builds itself a fresh, blank one.

### Claiming a job

`SERIALIZABLE` is a semaphore of one and only against other `SERIALIZABLE`
transactions — `READ COMMITTED` never waits for it. That makes it affordable
over a short critical section and ruinous over a long one.

A queue's claim does not need it. The condition goes into the `UPDATE`, which asks
it of the row as it is when its turn comes, and the claimer looks at whose the job
is now:

```parsi
PROCEDURE work::claim(p_name AS String, p_worker AS String)
RETURNS Long
REQUIRES work::jobs
BEGIN
    DECLARE idle AS String = 'idle';
    DECLARE mine AS Long = 0;
    UPDATE work::jobs SET status = p_worker WHERE name == p_name AND status == idle;
    SELECT mine = mine + 1 FROM work::jobs WHERE name == p_name AND status == p_worker;
    RETURN mine;
END
```

Of two clients arriving together one has the row. The other waits for it, finds
`status` no longer `idle`, writes nothing, and is told 0. Nobody is refused and no
two other jobs wait for each other.

A `SELECT` first and an `UPDATE` of what it found is not a claim at `READ
COMMITTED`, whatever the engine: both see `idle`, and both write. At
`SERIALIZABLE` it is one again, a server wide. (Through 1.0.8 a level a procedure
had asked for was lost with its first row, on every transaction of a connection
but its first, so a claim written that way was not one.)

**Several jobs, any of them.** A worker holds its job to the end of its transaction,
and until then every other session reads the row as it was, `idle`; so each of them
picks that one, and waits. What SQL calls `SKIP LOCKED` is the engine's
`engine_skip_held`: said 1, the statements after it pass by the rows another
transaction has in hand, until 0 is said or the transaction ends. Parsi has no word
for it, so it is reached through a `BEGIN CPP` block:

```parsi
PROCEDURE work::next(p_worker AS String)
RETURNS String
REQUIRES work::jobs
BEGIN CPP
#include "typelong.hpp"
#include "engine.hpp"
static Zigurat::Long wrote() { return Zigurat::Long((long)engine_rows_written()); }
static Zigurat::Long free_only(int on) { return Zigurat::Long((long)engine_skip_held(on)); }
END
BEGIN
    DECLARE idle   AS String = 'idle';
    DECLARE empty  AS String = '';
    DECLARE found  AS String = '';
    DECLARE before AS Long = 0;
    DECLARE done   AS Long = 0;
    DECLARE was    AS Long = `free_only(1);
    WHILE done == 0 BEGIN
        SET found = empty;
        SELECT found = name FROM work::jobs WHERE status == idle;
        IF found == empty BEGIN
            SET done = 1;
        END ELSE BEGIN
            SET before = `wrote();
            UPDATE work::jobs SET status = p_worker WHERE name == found AND status == idle;
            DECLARE now AS Long = `wrote();
            IF now > before BEGIN SET done = 1; END
        END
    END
    SET was = `free_only(0);
    RETURN found;
END
```

`engine_rows_written` counts what this thread has written, so the difference says
whether the `UPDATE` had the row. A row taken between the look and the write is
passed by too, and the loop looks again. `''` means that no job is free now, not that
none is left: one in somebody's hands comes back if its holder rolls back.

A level lasts for one transaction. Commit, and the connection is back at the
configured default.

## Waits are bounded, all of them

| wait | bound | on timeout |
|---|---|---|
| a row lock held by another transaction | `Memory::lock_wait_timeout_ms` (10s) | raises `lock wait timeout` |
| a turn at `SERIALIZABLE` | the same | raises `serializable wait timeout` |
| another's insert of a `UNIQUE` key | the same | raises `lock wait timeout` |

None waits for ever, because each can be held by a client that has simply
stopped talking. A transaction that gives up rolls back and the caller may
retry.

## Latency: Nagle is off on every accepted connection

Both protocols this server speaks are conversations of small messages — read a
request, write a reply, wait for the next. That is precisely the pattern
Nagle's algorithm coalesces and the peer's delayed ACK then stalls, and neither
side is at fault alone:

* Nagle holds a small write until the previous one is acknowledged.
* Delayed ACK holds the acknowledgement for up to 40ms, hoping to piggyback it
  on a reply.
* The reply is the write being held.

Nothing is wrong, nothing errors, nothing times out — and every exchange costs
40ms. `TCPServer::run` therefore calls `Socket::set_nodelay` on each connection
before handing it to the handler, best effort: a socket that will not take the
option still works, it is merely slow.

**What it cost before that line existed.** One turn of a client's worker is a few
dozen exchanges. Twelve of them took a minute to do a second's work, and the
test that runs twelve at once failed on its own timeout with no error anywhere
to say why. A client that speaks this protocol should set `TCP_NODELAY` at its
end too; the server setting it fixes only the half the server sends.

## Deleted rows are kept, and `TRUNCATE` is what reclaims them

Under MVCC a deleted row is not gone: it is kept so that a transaction entitled
to an earlier view of the store can still read it. **Nothing removes it
afterwards.** There is no background vacuum — `TRUNCATE` is the vacuum, and
something has to call it.

This is easy to miss because it does not look like deleting. A workload that
rewrites a row — delete the old version, insert a replacement — leaves a dead
row behind every time it does so, and a workload that rewrites the same row
thirty times leaves twenty-nine. The table's live contents never grow; what
grows is everything an index entry has to walk past to reach them.

**Measured, downstream:** twelve interpreters over four machine states took
**14 seconds on one run and 32 on the fifth**, identical work each time, while
the store file grew 72KB. Not more data to find — more dead data to walk past.

**And it could not be reclaimed**, because `TRUNCATE` refuses any table holding
a NULL column: see `doc/truncate.md`. A store that has been written to for long
enough therefore has no way back, which makes reading a NULL column the more
urgent of the two bugs.

`TRUNCATE` frees only rows that are committed as deleted and that no running
statement or snapshot is still entitled to; live rows are untouched. It is safe
against a table in use, since 1.0.5 for its indexes too, and is a vacuum rather
than an emptying — see
`doc/truncate.md`. **An application that rewrites rows needs to run it on a
schedule.** The freed space returns to the allocator's free list for reuse; the
file does not shrink.

## A scan copies the page list before it walks it

`_page_list` is a `std::multimap` that `_allocate_page` and `_free_key` modify
under `_page_list_access`. `Memory::_cursor` and `Memory::_dead_pointers` walked
it holding **no lock at all**.

Inserting into a multimap does not invalidate an iterator, which is what makes
this easy to get wrong. But it does rotate the red-black tree, and an iterator
being incremented follows the very parent and child pointers a rotation is
rewriting — so a walk running beside an insert can land in a subtree belonging to
a different hash key. A scan then reads rows that are not its table's, and a
`TRUNCATE` frees rows belonging to a table nobody named.

Both now copy the matching entries under the lock and walk the copy. The lock is
held across the **copy and not the walk**: the callback runs with the streams
handed back and is free to insert, which takes this same lock, so holding it for
the length of a scan would deadlock against the first callback that allocates a
page. A page allocated after the copy is not scanned, which is what a statement's
fixed view means anyway.

## Open: a reader can see another session's staged row

`Test/test_concurrency.cpp`'s `readers_do_not_queue_behind_staged_writes` fails
about **one run in three**, and has since well before the page-list fix above —
measured at `416b86f` as 8 failures in 24 runs.

Four sessions each stage an insert at `READ COMMITTED` and then scan; each must
see only its own row. Intermittently one sees another's. What is established:

* **It is not a transaction-id collision.** All four ids print distinct on a
  failing run.
* **It is not the page-list race.** Fixing that left the rate unchanged.
* **`_read_committed` approves it legitimately.** Logged at the moment of the
  dirty read, the control block reads `offline_state = INSERTED` with a
  `create_time` earlier than the reader's snapshot — so `_alive_at` is right to
  call it alive. A row that is only staged is presenting a control block that
  says committed.

So the fault is upstream of the visibility rules, in what a staged insert leaves
in its control block or in when that becomes durable — not in the rules
themselves.

**This matters beyond the bug.** At a one-in-three false-failure rate this suite
cannot validate a concurrency change: it reports a failure often enough that any
new work looks broken, and a genuine regression looks like the usual flake. It
should be fixed before anything else in this file is touched.

## What is still true and worth knowing

* **A statement is the unit of consistency at `READ COMMITTED`, not a
  transaction.** Two scans in one transaction can see different states of the
  store, which is what the level means; a transaction that needs one view
  throughout is asking for `SNAPSHOT` or `REPEATABLE READ`.
* **A range read through an index can end early beside a writer.** A cursor over
  a tree gives the store back around each row's callback. If another session's
  insert splits the very node it stands in while it is out, its walk ends where
  the node was cut and says nothing: 64 rows of 100 in the case that showed it.
  It is the range cursors alone (`<`, `<=`, `>`, `>=`, `!=`, and a walk of the
  whole index) on an index kept as a tree — a `UNIQUE` or a composite one, or
  any under `MVCCS_LOG_INDEX=0`. An equality, a scan of the table and a range
  over any other index are not touched by it, and no `TRUNCATE` is needed for it.
  Not fixed.
* **`_offline_update` is outside MVCC.** It rewrites a row in place rather than
  writing a new version, so a reader holding an older statement sees the new
  bytes. It is for metadata that is true the moment it is written — an index's
  root address, a B-tree key's value chain — and not for rows.
* **An exception ends the connection.** The request loop writes
  `EXCEPTION_THROWN` and breaks, so any refusal — including a lock timeout — is
  fatal to that connection rather than to the call. A client that means to carry
  on has to redial.
* **A stale compiled object is fatal to the server.** Parsi objects in
  `home/ld` are compiled against the engine's headers, and a change to those
  headers changes the symbols they import. Loading one that no longer matches
  ends the process with a `symbol lookup error` from the dynamic linker, not a
  catchable exception. Recompile the objects after building the engine.
* **Abandoned transactions hold their locks** until the thread that owned them
  ends.

## Testing it

`Test/test_concurrency.cpp` drives Memory's own API from several threads.
`Test/test_contention.cpp` drives the indexes, which is where the sharp edges
were, and the transaction's own state. `Test/test_isolation.cpp` covers what
each level promises a single reader.

```sh
home/bin/Test Contention
home/bin/Test Isolation
home/bin/Test Concurrency
```

## A private reader's buffer is not the file

Found by a downstream twelve-worker test as a transient `no suspended
machine' -- a claim-holder's own `machine_find' answering zero rows for a
header that was there before the statement and there again one statement
later, 7-69 times a run -- and pinned by this suite's `rewrite vs index'
case, which reproduced the family standalone on every run: a row vanishing
from an index it was never absent from, and the writer refused by its own
unique key after its read of a row it had itself committed came back
zeroed, so its unmap descended with `k=0', matched no key, said nothing,
and left the old entry alive for the uniqueness check to find.

A probe inside `read_row' caught the cause in the act: the first eight
bytes of a row -- which always begin with a nonzero type tag -- read as
zeros THROUGH A PRIVATE READER STREAM (good, not eof, position correct),
correct on the immediate re-seek, correct on disk all along. A private
reader was a `filestream', and a `std::filebuf' does not reload its cached
get area on a seek that lands inside it: a reader whose block was cached
while a fresh page held only its zero-fill keeps serving that zero-fill
for a row committed and fsynced underneath it, once, until the buffer
turns over. The write side was never wrong; one stale read wears every
costume above.

Three changes close it, all in `MVCCS-cicili/mvccs-lib.cicili':

* **private readers are read-only `mapstream's** -- MAP_SHARED is coherent
  with the file at every write, and the mapped length refreshes by fstat
  (`mapbuf.refresh'), which is the behaviour a private reader needed and
  a `filebuf' never promised;
* **the cursor's unlocked callback window reads privately.** The streams
  guard is handed back around a row callback so procedure code can nest
  its own engine work -- and any read the callback itself performs must
  not seek the canonical streams, whose positions belong to whichever
  thread now holds the lock. A thread-local flag (`tl_window_reads',
  distinct from `tl_read_mode', which also means "this thread holds the
  shared rwlock" and is read by the exclusive guard's deadlock check)
  routes `hex_in'/`data_in' to the private reader for the window's length;
  a callback that writes takes its own guard, which routes its reads back
  to the canonical stream it is then the sole holder of;
* **`visible', the value-chain walk and the node/key reads go through
  `hex_in'/`data_in'** instead of seeking `m->hexmap_io'/`m->data_io'
  directly -- the accessors answer the canonical stream exactly when this
  thread holds the write guard, and the private reader in shared mode and
  in the window.

Measured: `contention_test' zero failures over twenty rc-checked runs,
filestream and mapstream stores both; that downstream twelve-worker test,
three runs at totals exactly 34/24/60/59 with zero `no suspended machine', zero
`missing chunk', zero lost connections; its embedded twin the same. The
open staged-row note above predates this finding and its suite is retired;
whether it was another face of the same stale read is not established
here, only suspected.
