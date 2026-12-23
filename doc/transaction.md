# TRANSACTION Clause

## Syntax

```ebnf
TRANSACTION [ COMMIT | ROLLBACK ];

TRANSACTION BEGIN
    [parsi_clause]*
END

TRANSACTION ISOLATION LEVEL [ READ UNCOMMITTED | READ COMMITTED | REPEATABLE READ | SNAPSHOT | SERIALIZABLE ] ;
```

## Example

```parsi
TRANSACTION ISOLATION LEVEL SNAPSHOT;
```

## A transaction inside a transaction

`TRANSACTION BEGIN ... END` runs its body in a transaction of its own, while the caller's
waits. The body commits with `TRANSACTION COMMIT;`, and what it committed stands whatever
becomes of the caller's transaction: a log line that outlives a rollback, a number handed
out once. What it did not commit is rolled back as the body is left, by its end, a
`RETURN`, a `BREAK` or an exception.

```parsi
TRANSACTION BEGIN
    INSERT INTO demo::log VALUES (demo::log_sequence::NEXT(), what);
    TRANSACTION COMMIT;
END
```

It is part of the procedure in everything but its transaction: a `RETURN` in it is the
procedure's, a `SELECT` whose rows go to the client sends them, an `ECHO` writes to the
page, and what it throws is thrown there.

The two are different transactions. The body does not see the caller's uncommitted rows;
and where it wants a row that the caller has written, it cannot wait for one that waits for
it, and is told so at once: `the row is in its own caller's hands`. It begins at the
configured isolation level, whatever the caller's is, and a body at `SERIALIZABLE` whose
caller has the turn runs in the caller's.

A row that the caller has only read is another matter. A body at `REPEATABLE READ` or
`SERIALIZABLE` is told the same of one that its caller read at either. At any other level the
body may write it, as any session may; and a caller at `REPEATABLE READ` that writes the row
afterwards is refused, `row changed by another transaction`. A retry runs the body again and
is refused again: let the body write other rows than its caller goes on to.

This is so since 1.2.1. In 1.1.0 and 1.2.0 the body ran on a thread of its own, which had no
connection: a `SELECT` in it failed, an `ECHO` in it ended the server, and so did a body
that had a `RETURN` and ended without it. **An object that has the clause wants compiling
again**, and is what it was until then. Before 1.1.0 the clause did not compile.

## Procedures called over the binary protocol

`TRANSACTION/MODE` in `ziguratip.conf` is `NON-AUTOCOMMIT` by default, and
nothing commits for you. The transaction belongs to the connection: a connection
holds one worker thread for its whole life and the transaction is that thread's,
so every call made down one connection is part of the same transaction.

The client ends it. `Connector::commit()` makes the work of every call so far
stand; `Connector::rollback()` discards all of it; closing without either
discards it too. That is what lets a client treat several calls as one unit:

```cpp
db.call("demo::add_visitor");   // ... and its arguments and results
db.call("demo::add_visitor");
db.commit();                    // both, or with rollback() neither
```

`Connector::auto_commit(true)` is the alternative: the server commits after
every `call`, so each one stands on its own and none can be rolled back. It holds
for the connection until `auto_commit(false)` (1.0.10; it lasted for one call), and
a call whose commit fails has failed: the client is told so where it reads the end
of the answer. A call the connection ended in the middle of is not committed.

Each of those commits ends a transaction, and the isolation level with it: a client
that wants its calls at another level says `isolate` before each.

A procedure may also commit its own work with `TRANSACTION COMMIT;`, which is
what you want when the procedure is a unit in itself — the TRUNCATE example in
[TRUNCATE](truncate.md) needs it, because a truncate only reclaims deletes that
have already settled. Be aware that it takes the decision away from the client:
what a procedure has committed, the client can no longer roll back.

Zeytun is different — an HTTP request is already one transaction, opened before
the page runs and committed when it returns cleanly — so a page needs no
`TRANSACTION COMMIT;`.

## The isolation level belongs to the transaction, not the connection

`TRANSACTION ISOLATION LEVEL ...;` applies to the transaction that runs it and
no further. Commit or roll back, and the next transaction on that connection is
back at `TRANSACTION/ISOLATION_LEVEL` from the configuration. A procedure that
needs a stronger level therefore says so every time it runs, and cannot leave a
connection stronger than the client asked for. Until the transaction ends it
stands (1.0.9): before, it was gone after the first row, on every transaction of a
connection but its first.

That is worth stating because it was not true until recently: a connection kept
whatever level a procedure had set until it hung up. With `SERIALIZABLE` the
consequence was not subtle — see below.

## What SERIALIZABLE costs

`SERIALIZABLE` admits **one transaction at a time across the whole server**, and
only against other `SERIALIZABLE` transactions: a `READ COMMITTED` transaction
never waits for one. So it is affordable over a short critical section — the
read-then-write of several rows, say — and ruinous over a long one, because
everything else at that level queues behind it. A queue's claim does not need it:
[Concurrency](concurrency.md), "Claiming a job".

A transaction waiting for its turn gives up after `lock_wait_timeout_ms` and
raises `serializable wait timeout`, the same way a row lock does. A client that
takes the level and then goes quiet delays others for that long and no longer.

The turn is a transaction's, from its first statement or first row to its commit or
rollback, or from where it asks for the level. A client that has committed, or has
connected and said nothing yet, has none. Through 1.0.10 it did where `SERIALIZABLE` is
the configured level: the commit gave the turn back and took it again for whatever came
next, so one client that stayed connected kept every other one out.

See also: [Connector](connector.md), [Configuration](configuration.md),
[Concurrency](concurrency.md)
