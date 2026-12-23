# TRUNCATE Clause

## Syntax

```ebnf
TRUNCATE [domain::]* name ;

domain ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
name ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
```

See also: [DELETE](delete.md), [TRANSACTION](transaction.md)

## What it does

`DELETE` does not reclaim anything. It flags the row deleted and leaves its
chunks where they are, which is what lets the store be read back at an earlier
point in time and what stops a rollback handing space to the allocator while
another session is working beside it. Those rows are invisible to every query
and still occupy the page files.

`TRUNCATE` is the operation that gives that history up in exchange for the
space. It reclaims every settled deleted row of one table, and each reclaimed
row is coalesced with the free space next to it, so a page that ends up empty
goes back to the allocator for any table to use.

```parsi
TRUNCATE demo::sales;
```

It names a table and nothing else. There is no `WHERE`: it does not choose
between rows, it removes what `DELETE` already removed.

A NULL is no obstacle to it, and an empty String is not one: a row that holds either is
truncated as any other. (A NULL in an indexed column is refused where the row is written,
`NULL value`, so none is met here.)

## What it reclaims

Both kinds of dead version, not just the obvious one:

- **Settled deletes** — rows `DELETE` removed, once the delete has committed.
- **Superseded versions** — the old version an `UPDATE` leaves behind. Only a
  superseded version ever carries the `UPDATED` state (a commit stamps the new
  version `INSERTED`), so the state alone marks it dead. Skipping these was
  measured before it was fixed: a row claimed and released a thousand times
  left a thousand old versions no truncate would touch — 22 pages carrying
  4 live rows — and a polling workload paid for all of them on every read.

## What it will not touch

- **Live rows.** A row's current version is never reclaimed. Running
  `TRUNCATE` on a table with no dead versions does nothing at all.
- **Deaths that are still open.** Only a committed delete or update is
  reclaimable, since an open one may still roll back and the rollback would
  have nothing to restore. A `DELETE` and a `TRUNCATE` in the same
  transaction therefore reclaim nothing — the truncate has to come after the
  commit, in a later transaction.
- **Rows a running transaction holds.** Anything under a lock is left alone.
- **Versions somebody may still read.** A statement that is under way, and a
  `SNAPSHOT` transaction that is open, read the store as of the moment they
  began. A version that died after that moment is kept for them, and the next
  truncate takes it.

## Its indexes are rebuilt

A truncate is the one moment the table is at its smallest, so each of its
indexes is built again over the rows that are left: on fresh pages, whole,
beside the index it replaces, which goes back to the allocator afterwards. Keys
the table no longer holds go with it.

## Rows a release before 1.0.9 doubled

Through 1.0.8 two clients that updated one row at the same moment could leave it in the
table twice, both versions live; and two that inserted one `UNIQUE` key could both have it.
Neither happens now, and a store that has such rows keeps them: which is right is not in
the store. Since 1.2.0 a `TRUNCATE` counts them, on the server's own console:

```
Warning: TRUNCATE DEMO::SALES: 2 row(s) stand in 4 versions, made by a release before 1.0.9
for two sessions that updated one row at once; 0 deleted. ...
```

The two versions name the one they were both made from, which no `TRUNCATE` takes away while
two of them live; and where the table has a `UNIQUE` or `PRIMARY KEY`, they have one there in
common (1.2.3). A store truncated by a release before 1.2.0 may have lost that proof, and its
twins are two rows like any others then. And one that 1.2.0 has truncated without the word
below may have lost which of the two was committed last where an `UPDATE` had since written
both: 1.2.1 writes it down before it takes the versions between away, and 1.2.0 did not.

**Where it is not sure it says so**, and nothing it says so of is ever deleted:

```
Warning: TRUNCATE DEMO::SALES: 2 row(s) may stand in 4 versions, or be 4 rows: a release
before 1.2.1 left no proof of which, and none is deleted. Compare them
```

That is a row to which the two clients gave two names, where the name is the table's only
`UNIQUE` key; one of a table with no such key that 1.2.0 has truncated since; or no doubled row
at all, but two, in a store whose machine's clock was once set back under an earlier release:
its stamps went back with it, and a row in the place of one that was freed looks like its
other version. Look at them, and delete by hand what is one too many.

**In a table with no `UNIQUE` key the stamps are all there is.** If the machine's clock was
ever set back while a release before 1.2.1 had the store, compare the rows of such a table
before you give the word below, whatever the line says.

**To make them one**, the version committed last being kept -- what the row would be had the
second client waited -- a transaction asks its `TRUNCATE`s for it:

```parsi
PROCEDURE demo::settle_sales()
RETURNS Long
REQUIRES demo::sales
BEGIN CPP
#include "typelong.hpp"
#include "engine.hpp"
static Zigurat::Long settle(int on) { return Zigurat::Long((long)engine_settle_forks(on)); }
END
BEGIN
    DECLARE was AS Long = `settle(1);
    TRUNCATE demo::sales;
    TRANSACTION COMMIT;
    RETURN was;
END
```

What goes is deleted in that transaction, as a `DELETE` deletes it: a rollback brings it
back, and the next `TRUNCATE` frees it. Look at the rows first; whatever the other client's
update did to its version goes with it. A row of which another transaction has a version in
hand is left for the next time, and the line says how many were. Rows that share a `UNIQUE`
key are only counted, `N row(s) have a UNIQUE key another row has too (SALES_NAME)`: change or
delete one of each.

## Beside other sessions

Since 1.0.5 a table can be truncated while other sessions read and write it.

- **They wait for it.** The whole of it runs under the store's one guard: a
  session meets the table as it was or as it is, never in between. The wait is
  the rebuild, which is a fraction of a second for a hundred thousand rows.
- **It stands when it returns.** Nothing a truncate does belongs to the
  transaction it ran in, so a rollback after it undoes none of it, and a
  process that dies in the middle leaves each index as it was or as it is.
- **What others have in hand is not lost.** A row another transaction has
  inserted, updated or deleted and not committed is in the rebuilt indexes, and
  is right there whichever way that transaction ends.
- **A cursor that was part way through goes on.** It finishes over the pages it
  began in, which are kept until it does.

Through 1.0.4 none of that held. Every read through an index of the table found
nothing until the truncating transaction committed, and a truncate that was
rolled back, or whose client went away first, left the indexes empty for good:
see `MVCCS-cicili/README.md`, "TRUNCATE beside other sessions".

## When to run it

**Whenever the application rewrites rows, on a schedule.** Nothing calls
`TRUNCATE` for you: there is no background vacuum, and a store that is never
truncated grows for as long as it is used.

It is easy to miss because the workload does not look like deleting. A
procedure that updates a row by removing the old version and inserting a
replacement leaves a dead row behind every time it runs. The table's live
contents stay the same size; what grows is the number of dead versions every
index entry has to walk past to reach them, and so every read gets slower.

**Measured.** A client that keeps a suspended interpreter's state in a table
rewrites it once per turn. Twelve interpreters over four such states took
**12 seconds against an empty store and 60 against one a few hundred test runs
had been through** — identical work, identical live data, five times the wall
clock. One `TRUNCATE` over its four tables brought it back to 16 seconds.

If the answer to "when was this store last truncated" is "never", that is
almost certainly where an unexplained slowdown is coming from.

## What it costs

The store cannot be read back to a time before the truncate for the rows it
reclaimed — that is the whole trade. Nobody who was reading them loses them (see
above); nobody can ask for them afterwards.

Everybody else waits while the indexes are rebuilt. Measured on a Linux box with
four processors, a table of 100 000 rows with four indexes takes 0.25 to 0.39
seconds (1.1 to 1.5 through 1.0.4). It is the rows that stay which cost: 100 000
dead ones side by side go in 0.05 seconds (3.7 through 1.0.4).

The file does not shrink. Pages are returned to the allocator rather than to the
filesystem, so the space is reused by the next insert instead of being handed
back to the operating system.

## Example

Reclaiming after a batch delete, in two transactions because the delete has to
settle first:

```parsi
PROCEDURE demo::purge_old_sales(before AS Long)
RETURNS Void
REQUIRES demo::sales
BEGIN
    DELETE FROM demo::sales WHERE year < before;
    TRANSACTION COMMIT;

    TRUNCATE demo::sales;
END
```
