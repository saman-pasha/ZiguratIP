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

`TRANSACTION BEGIN ... END` runs its body on a thread of its own, in a transaction of its
own, and waits for it (1.1.0: it did not compile before). The body commits with
`TRANSACTION COMMIT;`, and what it committed stands whatever becomes of the caller's
transaction: a log line that outlives a rollback, a number handed out once. What it did not
commit is rolled back as the body is left, by its end or by an exception, and an exception
is thrown again where the `TRANSACTION BEGIN` stands.

The two are different transactions. The body does not see the caller's uncommitted rows;
and where it wants a row that the caller has written it waits for its own caller, and gives
up after `lock_wait_timeout_ms`.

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
