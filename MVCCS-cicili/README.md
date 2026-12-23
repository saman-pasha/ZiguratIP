# MVCCS, written again in Cicili

An experiment, asked for in one sentence: *take a list of everything
MVCCS is responsible for, then try to write MVCCS again in Cicili with
`:cpp #t` — the scoped syntax may be useful.* The list is
[RESPONSIBILITIES.md](RESPONSIBILITIES.md). This directory is the try.

## What is here

* **`mvccs-lib.cicili`** — the engine and the three `def…` macros as an
  **importable library**: one `mvccs-engine` macro a target invokes after
  its includes, which is how a Cicili library ships (an imported file is
  evaluated Lisp). `mvccs.cicili` imports it and carries the suite;
  `schema-test.cicili` imports it beside **the `.cicili` files the Parsi
  compiler now generates** — see below.
* **`mvccs.cicili`** — the storage engine core **and the
  B-tree index tier**, written in Cicili's C++ layer, compiled against
  the **real** `StreamIO` and `Core` libraries (`Zigurat::binarystream`,
  `Zigurat::filestream`, `ZiguratException`, `Utility`). One source
  target emits `mvccs.cpp`, compiles it with clang++ (Cicili names `g++`,
  and `tools/cc` puts a shim onto clang++ first on PATH) and links
  `mvccs_test`.
* **`build.sh`** — `CICILI=$HOME/cicili sh build.sh`; the binary prints
  a check line per behaviour and exits with the failure count.

Ninety-three checks, all green, five runs in a row: insert/commit/read-back,
update versioning (the old version retired and the new adopted at one
commit instant), rollback undoing a staged delete, TRUNCATE reclaiming
exactly the settled dead row and sparing the superseded one, allocation
overflow refused with a real thrown-and-caught `MemoryException`, two
pthread sessions racing 20 inserts through the shared streams,
REPEATABLE READ taking and releasing shared row locks, the SERIALIZABLE
gate admitting and releasing, **SNAPSHOT holding its point in time while
another session commits an update under it**, and a fresh `Memory` over
the same two files recovering the store through the startup walk — and
the index tier: lookups tracking updates, deletes and rollbacks (a
rolled back delete **reappears in the index on its own**, by the value
chain's visibility), thirty shuffled keys split their way through a
branching-3 tree and walk back out in order, a unique index refuses a
duplicate with a real `IndexException`, ranges over the split tree
answer exactly, and every tree comes back through the catalogue after a
restart — including a **two-column composite index** over a five-by-six
grid: tuple lookups, one cell holding a bucketed pair, deletion of one
of the pair, whole-tuple uniqueness (a shared first column is no
duplicate), and the grid intact after reopening, which is the proof of
the dependent-root fix below. The fourth pass adds **sequences** (NEXT
answers FROM first and advances; refusals for out-of-range, below-FROM
and exhaustion are loud `SequenceException`s; a drawn value survives
rollback because a sequence is outside transactions by design; the
counter survives a restart) and **true key deletion** (`unmap_key`:
the ten lowest keys leave a thirty-key tree through leftmost-leaf
unlinks, underflow merges and root shrinks; twenty remain in order;
the deletions are durable across another reopen, where two mid-tree
separators then go through successor replacement against reloaded
pages). The fifth pass closes the inventory: **Globals** (the mode
switches; the connection defaults flowing into the next transaction —
isolation level and autocommit both; a bound client stream coming
back and an unbound one refusing loudly; the whole permission-path
model — a schema grant covers its tables, case never decides, an
object grant covers itself and what is under it but never its schema,
`*` covers everything, a cleared peer is a plain connection again, and
a denial names its subject; the runtime-instance canary) and the
**DBA plumbing** (`dba_pagefiles` and `dba_pointers` describing the
raw store, and the watcher hearing one line per engine operation
through an attached stream).

## What was rewritten, and what was not

Rewritten, behaviour for behaviour (the file cites the original section
beside each piece): the layout arithmetic and hexmap encoding; the
strictly-increasing version clock; `Pointer`/`Control`; the allocator
(first fit, split, coalescing free, whole pages handed back); the
`Streams` pair with per-thread re-entrancy and hand-back windows;
`Statement`; the transaction (context list, SERIALIZABLE semaphore,
bounded waits); commit's three-sync intention ordering; rollback,
partial rollback, and the recovery walk; `_check_lock`; visibility at
all five isolation levels; the
full page-scan cursor with the repeatable-read retry; ISUD online and
offline; `_dead_pointers` and TRUNCATE.

Also rewritten, second pass: **the B-tree index tier** — nodes, keys
and values as rows under the index's hash key, the value chains with
per-link visibility (newest first, the next address read before the
callback), `map` with node splits up the ancestor path and root
growth, `unmap` marking one row's value and never the key's chain,
dead-value unlinking ahead of TRUNCATE, the catalogue records under
the original's `__INDICES__` hash key, and all seven cursors (`full`,
`equal`, `not_equal`, the two `less`, the two `greater`) with the
original's descent rules and the streams handed back around every
callback.

Third pass: **the multi-level composite index** — the original's
variadic `BTreeIndex<Table, First, Rest...>` type recursion becomes
runtime *levels*: every key here is an int64, so a dependent level is
a stack-built `BTreeIndex` value (`bt_dependent`) sharing one interned
dependent hash key, exactly the role of the original's stack
`dependent_index`. Outer levels hold no value chains; each key's
`dependents_address` roots the next level's tree; `bt_map_multi` and
`bt_unmap_multi` walk the levels; uniqueness is judged where the value
chains live, so it is the whole tuple's; `bt_truncate` sweeps both
hash keys; and the cursors are generalised through one emit point
(`BTEmit`): a qualifying key yields rows at the innermost level and
the **dependent index** everywhere else — `bt_cursor_dep`,
`bt_cursor_equal_dep` for composition, `bt_cursor_rows_deep` and
`bt_cursor_equal_multi` for the common whole-tree and whole-tuple
questions.

Fourth pass: **sequences and true key deletion**. `defsequence`
replaces `BaseSequence`'s CRTP statics with expansion-time arguments —

    (defsequence SEQ_ORDER "smoke::OrderSeq" 100 999 1)

expands the instance, its hash key, an attach, and argument-free
`_current` / `_next` / `_back` / `_set_current` / `_reset` wrappers.
Every write is offline (a sequence never rolls back), each operation
runs under a per-sequence RAII `MutexGuard`, and every refusal names
its cause, as the upstream header insists. `bt_unmap_key` is the
operation upstream ships but never calls: a key leaves the tree
wholesale and its records — the key, its value chain, an emptied
node — go back to the allocator, the second reclaimer beside
TRUNCATE. Leaf unlink, in-order successor replacement for internal
keys, underflow merging through the parent's separator
(`bt_combine_nodes`), re-split of an over-full merge, root shrink.
The composite form is refused loudly — upstream's own is unfinished
(the outer key goes wholesale, taking other tuples with it).

Fifth pass: **Globals and the DBA plumbing** — the last units.
Globals' class of statics becomes file-scope state behind `globals_`
accessors: the process switches, the connection defaults (read by
`transaction_reset`, so a new default reaches the next transaction),
the stream and store singletons, and the thread-local peer identity
with the original's permission-path matching ported word for word —
upper-cased trimmed levels split on `::`, empties dropped so a stray
separator cannot widen a grant, a grant covering what it names and
everything under it, `*` covering all, and `require_permission`
throwing 7800 with the subject named. `globals_client_stream` refuses
with 7802 rather than letting a null vtable call surface three frames
later, and the `extern "C"` runtime-instance canary is emitted through
Cicili's own `extern-c` clause. The DBA tier adds the watcher to
`Memory` — attach owns the stream, the first failed write detaches it,
and one guarded line per engine operation is sprinkled at the
original's sites — plus `dba_pagefiles` (page list under its lock) and
`dba_pointers` (the chunk-by-chunk page dump, run under the Streams
pair — the original reads the shared streams there with nothing held,
one more seek-and-read race).

**Not rewritten:** composite `unmap_key` semantics (upstream would
need to define them first) and Globals' `Parser`/`Compiler` slots —
there are no such components beside this engine.

## The experiment's answer

**The scoped syntax is useful exactly where it was hoped.** `Streams`
and `Statement` — the two RAII guards the whole engine's correctness
hangs on — are `struct` + `ctor`/`dtor` in Cicili and read better than
the originals, because the guard discipline (publish on lock, withdraw
before release, idempotent both ways) sits in one place. `letin*` scopes
them per operation; real `try`/`throw*`/`catch` against the real
`ZiguratException` subclass replaces error codes.

**Cicili macros replace C++ templates outright for the table tier**
(the second half of the ask). The original stamps
`Memory::online_insert<T>` per generated table with per-class statics.
Here `deftable`:

    (deftable Book "smoke::Book" id value)
    (deftable APP::MACHINES ID NAME KB STATUS CHUNKS NOTE)

The second spelling is the one the generated files use: Cicili's `::`
is a name, so a schema-qualified object needs no string beside it —
the SQL name is the spelling itself, and the identifiers fold the
`::` to `_` (`APP_MACHINES_insert`, and so on). A string after
the name still overrides, which is what the unqualified test tables
use.

expands at read time into the `BaseTable` subclass with `pack`/`unpack`/
`pack_size` written out, the 20-byte hash key computed **in Lisp at
expansion time**, typed `Book_insert` / `Book_update` / `Book_delete` /
`Book_cursor` / `Book_truncate` wrappers, and a hooks record — the seam
an index attaches through. `defindex` is its counterpart:

    (defindex IDX_BOOK_VALUE Book value 0 3)
    (defindex IDX_LOAN_MB Loan (member_id book_id) 0 3)

expands the index instance, its expansion-time hash key and catalogue
id (a composite also gets the shared dependent-level key), an `_attach`
function the program calls once after `memory_open` (it finds or
creates the catalogue record and hooks the table's
`map`/`unmap`/`truncate`), and the typed cursor wrappers riding the
table's own row shim — all seven for a single column; for a composite,
`_equal` takes one key per column and `_cursor` descends every level,
with the engine's `*_dep` cursors there for hand-rolled composition.
Several indexes share one table by **chaining**: each attach keeps the
hooks it found and calls them ahead of its own work, registered once
per process so a re-attach cannot loop the chain — the generated
`machines` table, with three indexes, is the test. What a template instantiates invisibly, the
macro emits greppably. The
branching factor is a parameter (the original derives it from the key
type's size), which is what lets a test force splits with a tree of
branching 3.

**Every column kind is an index key.** The tree's key is one int64 —
`BTKey` packs it in a 56-byte record and every `bt_*` takes it as such —
so each kind folds to one, by a rule the engine states beside
`text_key64` and exports through `engine_text_key` / `engine_real_key`
/ `engine_words_key`, which is how the Parsi compiler's generated C++
derives the same key from the same value that a `defindex` expansion
does. An **INT** key is the value. A **REAL** column (`(REAL c)`, a
double, eight bytes as they are) folds order-preserving — the bit
pattern as a signed int64 already orders the positives, the negatives
get their low 63 bits flipped, and `-0.0` is `+0.0` first — so a range
over a REAL index is a real range. A **TEXT** key is FNV-1a 64 of the
bytes, masked positive, and a **VECTOR** key is FNV-1a over the REAL
fold of each element: hashes, in hash order, so those two kinds get
`_equal` and nothing else, and two values can collide — every consumer
of a hashed index re-checks the column on each row it is handed, which
makes a collision a wasted visit and never a wrong answer. A UNIQUE
hashed key can falsely refuse a distinct value at 2^63 odds, loudly.
`deftable` leaves the column kinds on the table symbol's plist and
`defindex` reads them back, which is the one place two macro expansions
in one image can meet; an index over a column the table does not have,
or over a table not yet declared, is an error at expansion time. The
wrappers are typed by kind: `_equal` over a TEXT column takes a
`const std::string &`, over a REAL a `double`, over a VECTOR a
`const dvec_t &`, and a composite takes one such parameter per level —
and a composite also answers its leading column alone through
`_equal_first` (equality on the first level, every dependent level
walked whole, which is what the server's WHERE compiler emits for a
predicate on the first column only; an embedding client walks a
`(kb name)` index for one kb that way).

**A composite may be any depth, and the WHERE compiler descends it.** A
predicate that binds only the leading column of a `(kb, name, arity)` key
reaches the index through `cursor_equal` on that level and must then walk
every dependent level whole down to the rows; the compiler wrote those
lower walks as SIBLINGS — each middle level's lambda returning at once,
the row walk then called on the OUTER handle — which compiled for two
levels, where there is no middle, and failed for three with `no matching
function for call to object of type lambda`. A downstream `predicates_of`
over a `(kb, name, arity)` index was the first to meet it. Each middle
level now opens a lambda that stays open until the innermost row walk is
written, and they close in reverse; `Test/run-keys-e2e.sh` proves it on
`demo::triple` — four rows under `a == 'x'`, two under `(a, b)`, one under
all three, and the generated C++ grepped for both dependent handles.

`_attach` answers **1 the first time a store meets the index** — its
catalogue row was just created, and whatever rows the table already
holds are not in the tree — and `_rebuild` then fills the tree from
them (storage dropped, one exclusive table walk, this index alone),
answering how many rows the tree refused: 0 is a complete index, and
anything else is a UNIQUE key the table already held twice, counted
rather than thrown because the walk runs inside a cursor's callback
window. `schema_test` proves the whole sequence on the generated
`machines`: the TEXT name index finds and misses, its UNIQUE refuses a
twin, the KB index is attached only at the reopen, answers 1, rebuilds
to three rows, and is known and full on a third open.

**The plumbing went C, deliberately.** Cicili lambdas are lifted and
cannot capture, so `std::function` callbacks became context structs +
function pointers; `std::multimap` became intrusive lists (every use was
equal-range walks and insert/erase); `std::condition_variable` +
predicate lambdas became pthread + bounded polling; `std::atomic` CAS
became a mutex-guarded clock. One `(code …)` escape survives in the
whole engine: `clock_gettime` on a `struct timespec`.

## The last inserted version, from the first of history

An update writes its new version at a new address and points it *back* at
the version it supersedes, so a row's version chain runs newest to
oldest — and a reader holding an old address had no road forward. The
page scan meets a row's **first** version first; to find the one that is
current it chased the whole growing history to its end, and that chase
is what "a slow suite is the store ageing" was made of.

The road forward is paid for with a field that was already spent.
`commit_pointer` zeroes `query_id` when a version settles, so on every
settled superseded version the field was dead weight. Now commit runs a
second pass (`stamp_successor`): each new version of an update writes its
own address into its predecessor's `query_id` — a forward link, written
only after both sides are committed. `row_latest` is the reader's half:
from any version — in practice the first — it follows the stamps forward
and lands on the last inserted version in one control-read per hop,
never touching the rows between.

**The stamp is a hint and never an answer.** Every hop is verified by
the successor's own `reference_address` pointing back at the version
being left, so a stamp that is missing (an old store, a crash between
flip and stamp, startup recovery), erased (a staged write over a settled
version rolls back and zeroes the field), or torn can only end the walk
early — it cannot land on the wrong row. Where the walk ends still goes
through `visible` under the caller's own isolation level, and because
stamps are written only at commit, the walk cannot overshoot onto
another transaction's staged version: the newest stamped version is the
newest committed one.

Both engines carry the change — this one and the C++ twin the server
links — with the same guards, and the smoke tests walk eight stamps from
a row's first version to its ninth, through a rollback that stamps
nothing, a deletion that ends the road without erasing it, and a restart
the stamps survive.

## One engine instance, behind a header

The engine was born a macro: every target expanded its own copy, which
is the right shape for an embedded store and the wrong one for the
server, whose Parsi-compiled procedure objects are separate `.so` files
that must all speak to one engine in one process. `engine.cicili`
expands the engine exactly once and builds **`libMVCCS.so`**;
`engine.hpp` is the consumer's view of it — the enums, `Pointer` and
`BaseTable` copied verbatim from the emitted C++ (build.sh diffs the
copies on every build, so a drift is a build failure rather than a
vtable crash), an *opaque* `Memory`, and free-function declarations.
Nothing RAII crosses the boundary: the guarded cursor and the
isolation setter live inside the library as `engine_*` wrappers.

`consumer-test.cpp` is the keystone proof, and the first consumer: a
table subclass compiled by plain g++ against the header only — exactly
the shape the Parsi compiler's emission will take — driving insert,
commit, the guarded cursor, updates, `row_latest` across the version
chain, rollback, and a restart, all green against the shared library.
The road from here to retiring the C++ twin runs through the compiler's
emission and the server's `load*` bindings, with a both-engines-one-
store parallel run as the acceptance gate.

## Deliberate divergences

* Hash keys are interned once per process and every `Pointer` aims at
  the canonical copy — the multimaps' `new hashkey_t`/`delete[]`
  ownership soup is gone. `deftable` derives its 20 bytes with a Lisp
  FNV spread, not SHA-1 (equality and stability are all the engine asks
  of a key; a store written by this engine is therefore not key-compatible
  with one written by the C++ engine).
* Columns are plain `int64_t`, `(TEXT c)` — a `std::string` packed as a
  16-bit length and the bytes — or `(VECTOR c)`: the real engine's
  `Vector<Double>`, packed as an int64 count and the doubles, eight
  bytes each, exactly as they are. The nullable `Type` layer is out of
  scope (and `doc/truncate.md` records why a store is better off
  without NULLs anyway).
* Transactions are explicit (`begin_transaction` per session thread)
  rather than riding a `thread_local` constructor — `__thread` cannot
  run one.
* The catalogue is found by scanning the `__INDICES__` rows — the
  original's self-hosting catalogue index (`BTreeRecord` +
  `IDX_ZIGURAT_BTREERECORD_HASH_NAME`, with its careful bootstrap and
  offline-written index entries) is not reproduced; its record shape
  replaces the `String hash_name` with the int64 catalogue id.
* An index attaches explicitly (`IDX_..._attach` after `memory_open`)
  instead of in a static initialiser — the original's own comments
  record what static-initialiser lookups cost it under `dlopen`.
* The cursor snapshots the page list into a bounded array (512 pages
  per key per scan) instead of a heap copy.
* No overloading in Cicili, so `_pointer`'s four overloads are
  `pointer_at` / `pointer_at_state`, and streams flow through
  `pack`/`unpack` virtuals instead of `operator<</>>`.

## The Parsi compiler generates these objects now

`Compiler/compilerddl.cpp` emits, beside every generated `.hpp`/`.cpp`
pair, **one `.cicili` per TABLE and SEQUENCE** — a macro file
(`define-<NAME>`) whose expansion is the `deftable`/`defindex`/
`defsequence` forms for the same object, columns and index shapes and
bounds carried over (a `LONG::MAX` bound becomes the literal). The
files under `generated/` are byte-for-byte what it wrote for one
downstream application's whole schema — `clauses`, `props`, `machines`, `machine_state` and
their four sequences; `schema-test.cicili` imports the machines pair
untouched and runs twelve checks green — three machines through the
generated table, ids drawn from the generated sequence, the PRIMARY
ID index refusing a duplicate, and rows, index and sequence coming
back through the catalogue after a restart. The generated forms carry
the object's schema-qualified name bare —
`(deftable APP::MACHINES ID …)` — because Cicili's `::` is a name;
no string rides beside it.

Two mappings make a real schema fit. A Parsi STRING/TEXT column emits
as `(TEXT col)`: a `std::string` member, packed as a 2-byte length and
the bytes, the row's pack size folded from what each string actually
holds. And an index over such a column emits **commented out** — the
Cicili B-tree keys int64 and nothing else — so a consumer scans for
by-name lookups, which is what an embedding backend downstream does:
it imports these very files, runs its eighteen procedures over them
in-process, and passes the same twelve-worker group test the server
passes. A Parsi schema now compiles to either engine from one source,
and the same application runs on both.

## The server runs on this engine now

The replacement landed in three passes. **Pass 1** made the engine ONE
shared library, `libMVCCS.so` — the macro expanded once, consumers
plain g++ against `engine.hpp`, nothing RAII crossing the boundary.
**Pass 2** retargeted the Parsi compiler's generated C++ onto it
through `engine-compat.hpp`, which keeps every spelling the DML
emitters use — `Globals::memory()->cursor<T>`, `T::IDX.cursor_equal`,
the ALL-CAPS type family, the keyword macros — and changes the engine
under them; a whole downstream application (schema, procedures, pages)
compiles and dlopens against it. String index keys ride as a 64-bit
FNV-1a fold; every indexed lookup re-applies its full WHERE predicate,
so a collision costs a row visit and never a wrong answer, and the
WHERE compiler routes any non-equality over a hashed level to a scan.
**Pass 3** rewired `ziguratip` itself: `load_memory` opens the store
with `engine_memory_new`/`memory_open` and `globals_set_memory`, the
binary protocol's transaction verbs ride `engine_transaction_id`,
`engine_isolate`, `commit_transaction` and
`rollback_transaction`, Zeytun's per-request transaction does the
same, and the runtime canary became `mvccs_runtime_instance`. The old
`libMVCCS` stays linked only for the server's own `class Globals`
(parser, compiler, peers) until it is retired.

ONE LESSON COST A CRASH: while both engines live in one process, the
old `class Globals` statics and the compat header's
`namespace Globals` inlines carry IDENTICAL mangled names, and a
dlopen'd object bound to the old one through the global scope — a null
`Zigurat::Memory*` taken for an engine handle, dead on the first
insert. The compat `Globals` functions are
`visibility("hidden")` now, so every object resolves them inside
itself; the comment beside them says why they must stay so.

**Pass 5 retired the C++ engine.** `MVCCS/` is gone; this directory
holds the one MVCCS and `build.sh` links it as **`libMVCCS.so`** -- the
old name, because there is only one engine to name. What outlived the
old tree moved out first: the server's `class Globals` (parser,
compiler, peers -- the bookkeeping the engine never owned) lives in the
Compiler library now, `isolationlevel.hpp` beside the Connector's other
wire types. The old engine's own test files retired with it --
`test_contention.cpp` lives on here as `contention-test.cpp`, and the
carry-over acceptance keeps running against `golden/`: the last store
the old engine ever wrote, checked in, opened by the new engine on
every build.

The engine also carries a DML tier for Cicili consumers — `defquery`,
`defcount`, `deffind`, `defupdate`, `defdelete` in `mvccs-lib.cicili` —
each folding the context struct, lifted callback and runner that
hand-written queries spell out; `mvccs.cicili` proves them against the
hand-rolled twins they replace.

## Found upstream while porting — and now fixed in the C++ too

Every cluster below is **fixed in the original sources** in the same
commit that added the compiler emission: `_free` rekeys the returned
page in the list; a dependent's root split no longer writes the
catalogue through a default Pointer, and `_map_callback` writes the
root back whenever it changed; `_unmap_key` deletes internal keys by
leftmost-leaf successor replacement, combines on the live separator
with the boundary children adopted, and shrinks only the actual root;
`dba_pointers` runs under the Streams pair. Verified: ZiguratIP's own
suite 303 cases / 0 failed, and a downstream application's ten suites
`red: 0` against
the rebuilt server with every Parsi object recompiled.

The findings, as the port originally recorded them:

`Memory::dba_pointers` (memory.cpp): walks a page through the shared
`_hexmap_io`/`_data_io` holding neither stream mutex — the same
seek-and-read race the `Streams` pair exists to prevent, reachable
from any admin connection while sessions write. The rewrite runs the
walk under the pair.

`BTreeIndex::_unmap_key` / `_combine_nodes` (btreeindex.hpp): shipped
but called by nothing, and unfinished in ways a port would inherit:
the internal-key path recurses into the right child looking for a key
that is not there (a no-op), then lifts that child's *first* key as
the successor — correct only when the child is a leaf; the replaced
key's right neighbour is relinked to the old key's left neighbour
instead of the replacement; `second_child_key.left_address = nullptr`
assigns a NULL `Long` into a store that cannot read NULLs back; the
underflow combine is invoked on the just-freed key, resurrecting a
record the allocator now owns into the tree; the demoted separator's
child links are zeroed, which loses the two boundary subtrees on an
internal merge; and the root is reassigned on *any* node reaching
degree zero, root or not. The rewrite keeps the structure and corrects
each: successor from the leftmost leaf, payload moved before the leaf
copy is deleted, combine on the live separator, boundary children
adopted, root shrink only for the root.

`BTreeIndex` dependent root splits (btreeindex.hpp): when a *dependent*
level's root splits, `_split_node` calls `_update_btreeindex()`
unconditionally — but a dependent index has no catalogue record, and
its `_pointer` is a default `Pointer`, so the update writes a control
block and record at **address 0**, over the first page's header area.
And the split's new root is never stored into the parent key:
`_map_callback` writes `dependents_address` back only when it was `-1`
(creation), so after a dependent root split the parent still points at
the old root — the lower half — and every key promoted above it leaves
the index. Both trigger as soon as one first-column key holds more
than `2d` second-column keys. The rewrite guards the catalogue write on
`is_dependent` and writes the root back **whenever it changed**; the
restart-survives-the-grid check is the regression test.

`Memory::_free` (memory.cpp): when a freed run covers a whole page, the
page is rewritten under `__FREE__` on disk, but the in-memory page list
gets a **second entry under the table's key** and keeps the old one —
`_page_list.insert({pointer.hash_key, …})` after
`_allocate_page(FREE_HASHKEY, …)`. `_allocate_new_page` looks for
`FREE_HASHKEY` entries, so a page handed back this way is invisible to
the allocator until restart, and the duplicate entry makes the same
page scanned twice under its old key. The rewrite rekeys the entry in
place; the original is unfixed as of `eed884f`.

## What the transpiler could not say — and what got fixed

Hit while writing this, worked around in place. Three turned out to be
genuine transpiler bugs and are **fixed in cicili** (commit `803766b`,
each with a regression test in cicili's own suite):

* Top-level `var` (and `typedef`) inside a `module` under `:cpp` was
  name-mangled while references were not — every other construct asked
  `module-mangles<`; these asked `*module-path*`.
* A dotted `var` init inside a macro expansion (`(var int ,x . 0)`
  through `$$$`) died in the body dispatcher's `CL:LENGTH` before the
  var specifier — which handles the dotted tail — ever saw it.
* A `(code "…")` escape could not carry a double quote: the reader
  keeps backslashes (right for string literals, emitted back between
  quotes) and the escape's bare emission never took them off.

Still the dialect, worked with rather than around:

1. A qualified base class cannot appear in a ctor's `init`;
   `using namespace` + the bare name works.
2. `letin*` compiles to a GNU statement expression, so a block whose
   last statement returns a non-copyable (`stream->flush()` returning
   `basic_ostream&`) fails to compile; end such blocks with
   `(cast void 0)`.
3. Member access needs bound storage: `(-> (txn) id)` and member access
   through a cast expression are refused; bind first.
4. `(out …)` types are flat (`(out const uint8_t *)`), parameter
   descriptors are flat, but `cast` wants parenthesized pointer types
   without `const`.
5. `**` is one token in a type descriptor: `(BTNode ** ancestors)`,
   never `* *`.

None of these blocked the port; every one had an in-language answer.

## Insertion time, measured -- and where it actually went

The question was "7000 inserts take ~70 seconds; why?" -- asked of this
engine, and answered by measuring it from three heights: the engine
alone (`bench/`), the server over the wire (a client's `consult`), and a
`sample` of the live server mid-statement. Every number below is from
one Mac (APFS, Apple clang), and the benchmark that produced it ships
in `bench/` so the next machine can disagree with a number rather than
a sentence.

**The engine inserts fast.** 7000 rows in one transaction:

| scenario | time | per row |
|---|---|---|
| no index | 0.081 s | 0.012 ms |
| one index, branching 3 | 1.6 s | 0.23 ms |
| one index, branching 65, sequential keys -- the server's `PRIMARY KEY` from a sequence | 5.9 s | 0.84 ms, and growing: first quarter 1.09 s, third 2.97 s |
| no index, one transaction per row | 2.5 s | 0.35 ms -- the commit's six fsyncs, 0.043 ms each here |

**Over the wire, a fresh knowledge base loads at 1.8 ms a clause**,
linearly (1000 / 3500 / 7000 clauses: 1.8 / 6.5 / 12.7 s), in ONE
transaction, the client at 3% CPU. So 70 seconds is not a fresh load.
It is a REWRITE: the client writes a predicate back as `forget_clauses`
plus every clause again, and the second consult of the same 7000 into
the same base took 51.6 s, the third 94.3 s; a `retractall` of 7000
clauses whose chain carried 14000 dead links took 116.6 s -- 16.7 ms a
row, for a delete.

**The delete was the finding.** A `sample` of the server during
`forget_clauses` put 82% of its time in `bt_unmap_rec` ->
`bt_walk_values_from`: the value-chain walk the unmap resume mark
exists to prevent. In the engine alone, through `cursor_equal` -- the
statement's own shape -- the mark works: 0.087 ms a row, and 0.112
with 14000 dead links behind the live ones. Add a second index keyed by
the row id, as the server's table has, and it is 1.37 ms a row; make
those id keys avoid the chain's slot and it is 0.58. The mark table was
filed by `key & 63`, and a sequence's keys sweep all 64 slots: every
~64 rows the primary key's unmap evicted the chain's mark, and the next
unmap on that chain walked from the head -- past every newer row of the
base and every dead link, which is why history made it worse. The fix
files the slot by the INDEX, four sub-slots by key (the `UnmapMark`
comment in `mvccs-lib.cicili` has the whole story), and the numbers
after it are below.

**What is left in the 1.8 ms**, in order: ~0.85 ms the branching-65
descent -- a node's keys are one row each, read through a `filebuf`
that drops its buffer on every seek, so a descent is ~200 records and
several syscalls apiece; ~0.3-0.5 ms the round trip and the
statement's own framing (a `dlopen` per call under `CACHE_MODE: NONE`
was suspected and measured out -- see the table below; the default is
GLOBAL now anyway, and the close that would have unloaded a cached
object is fixed with it, `ziguratip/loadzigurat.cpp`); the rest the
row, two chain links, the sequence, and two flushes per record. The fixes that remain are in
`doc/outstanding.md` under "The engine's insert path", ranked by what
they were measured to be worth.

**After the fixes** -- same machine, same benchmarks, timed by the
shell's own clock. (A first draft of this table was timed by a helper
that called `python3` through a pyenv shim costing 1.8-3.7 s a call, and
every "after" number in it was inflated by that; the engine-level rows,
timed inside the benchmark, were never affected. These are the
re-measured numbers, three configurations run back to back on one
server: the mark fix alone; the mark fix and the record cache; both plus
a pipelined client.)

| measurement | before | mark fix | + record cache | + pipelined client |
|---|---|---|---|---|
| engine, insert, branching 65, sequential keys (the server's primary key) | 0.85 ms/row, growing | 0.85 | **0.11 ms/row**, flat | -- |
| engine, insert, branching 65, shuffled keys | 0.44 | 0.44 | **0.16** | -- |
| engine, delete via `cursor_equal`, chain + unique id (the server's shape) | 1.37 | 0.56 | **0.12** | -- |
| consult 7000 into a fresh base | 12.7 s | 11.4 | 3.1 | **2.5 s** |
| second / third consult of the same 7000 (rewrites) | 51.6 / 94.3 s | 28.5 / 51.6 | 8.2 / 13.3 | **8.0 / 11.9 s** |
| `retractall` of 21000 clauses, 21000 dead links behind | 116.6 s | 22.4 | 7.2 | **7.5 s** |
| `forget` of the whole base | 59.5 s | 12.9 | 5.1 | **5.2 s** |
| consult after vacuum (a rewrite) | 52.3 s | 24.6 | 8.7 | **7.5 s** |
| `vacuum` | 31-33 s | 19-21 | 20-24 | 20-24 s |

Three things the columns say. The mark fix is the delete side only, as
it should be: the fresh load barely moves, the rewrites and the
retractall fall by two to five times. The record cache is everything
that descends a tree, so it takes the fresh load from 11.4 s to 3.1 and
the rewrites down again. The pipelined client (downstream's, not this
repository's: `zg_call_send` / `zg_call_wait`, up to 128 calls in
flight) is worth 0.6 s on a fresh load and nothing
on a rewrite, because what a rewrite pays now is the statements and the
commit, not the waits: a `sample` of the server during a consult puts
the remaining time in `commit_transaction` -- 28000 control blocks
flipped through the same buffer-dropping seeks the tree used to pay --
and in the statement's own work. Those are the next items; the wire is
no longer one. `CACHE_MODE: GLOBAL` made no measurable difference to
any row, so the per-call floor was never the `dlopen`; the default
stays GLOBAL because the `dlclose` it exposed was a bug either way. So
the question's own number -- a rewrite of 7000 clauses over history --
went from the 50-120 s range to 8-12 s, and a fresh load from 1.8 ms a
clause to 0.36.

## The mapped store -- and the seeks are gone

The next item after the record cache was the I/O itself: the two store
streams were `std::filebuf`s, and a filebuf drops its buffer at every
seek, so an engine that seeks before every read and every write paid a
syscall or two per access -- a commit of 7000 rows flipped 28000
control blocks that way, and every control read, hexmap byte and chain
link did the same. `StreamIO/mapbuf` is a `std::streambuf` over `mmap`
and `mapstream` is `filestream`'s shape over it: a seek is an integer,
a read a memcpy, the kernel's page cache the buffer, every mapping of
the file sharing it. The engine is untouched -- it holds a
`binarystream*` and never knew what was behind it -- and the server
chooses with `MEMORY/STORE_IO: MAP` (the default now) or `FILE`. Three
rules the buffer keeps, because the engine depends on them: the file is
EXACTLY as long as what was written (address space is reserved ahead,
the file grows by the bytes of each write, `page_count = length /
page_size` stays true); ONE position shared by reads and writes, as a
filebuf has; and a read-only mapping learns a writer's growth by itself
(fstat when a read reaches past the length it knew), so per-thread
readers over a growing store keep answering. Durability is `msync` of
the written range and then `fsync`, in the same data-before-hexmap
order as before, or since 1.1.0 a journal's ("A machine that stops",
below). `Test/test_streamio.cpp` pins the three rules.

Same machine, same benchmarks, timed by the shell; the last column is
the store mapped, everything before it in place:

| measurement | before all | + mark, cache, pipelined client | **+ mapped store** |
|---|---|---|---|
| engine, insert, branching 65, sequential keys | 0.85 ms/row | 0.096 | **0.031 ms/row** |
| engine, commit of those 7000 rows | 0.25 s | 0.25 | **0.008 s** |
| engine, delete via `cursor_equal`, chain + unique id | 1.37 ms/row | 0.108 | **0.004 ms/row** |
| engine, one transaction per row (six syncs each) | 0.35 ms/row | 0.35 | 0.38 -- the syncs, unchanged |
| consult 7000 into a fresh base | 12.7 s | 2.5 | **0.7 s** |
| second / third consult of the same 7000 (rewrites) | 51.6 / 94.3 s | 8.0 / 11.9 | **1.4 / 2.1 s** |
| `retractall` of 21000 clauses, 21000 dead links behind | 116.6 s | 7.5 | **0.8 s** |
| `forget` of the whole base | 59.5 s | 5.2 | **0.5 s** |
| consult after vacuum (a rewrite) | 52.3 s | 7.5 | **1.5 s** |
| `vacuum` | 31-33 s | 20-24 | **1.0-1.7 s** |

So the question's own number -- 7000 clauses rewritten over history --
is 1.4-2.1 s where it was 50-120, and a fresh load is 0.1 ms a clause
where it was 1.8. What the engine's suites say: consumer is green over
the mapped store (`STORE_MAP=1 ./consumer_test`), contention over it
fails at the same macOS `rewrite vs index` line it fails at over a
filebuf and nowhere before it, and the two Cicili suites, which open
filestreams, pass as before -- which is the point of the engine not
knowing. A downstream client's store cases and the 7000-clause sequence
above ran against the mapped server. The record cache still stands in front of
the mapping, and
still earns its place: a cached descent is lookups, a mapped one is
memcpys with a `pointer_at` walk of the hexmap in front of each.

## The page walk that stopped at 1024 pages

Found by the composite index, and older than everything above. The
page-scan cursor -- `cursor_walk`, what a SELECT without an index, the
vacuum's counts and the index REBUILD at TRUNCATE all walk -- snapshotted
the table's page list into fixed arrays: 512 entries a round, 1024
walked in all, and `walk_done` when the 1024 were spent. A table past
1024 pages (8 MB at the default page) was therefore walked only that
far, silently: every full scan answered a prefix of the table, and the
rebuild mapped a prefix into the fresh trees and dropped the rest. A
knowledge base of 377 predicates lost `hex_direction/2`'s first clause
at one vacuum and the whole predicate at the next; the vacuum's own
live count drifted by thousands between passes; and `dead_pointers`,
the walk TRUNCATE reclaims by, had the same 512, so a rewrite past 512
pages left its dead rows where the vacuum walked no further and the
base grew on every pass. `bench/composite-check.cpp` at `3 4000` --
144 000 rows, past the cap -- reclaimed 0 dead rows on the old walk
and 72 000 on the new. Both walks size their snapshot to the list now,
and the walked set is a byte per page number, grown as pages appear.
Nothing in the format changed.

## The hole in the page, and the walk that went a phase out of step

The oldest bug of the hunt, found last, on the live store, byte by
byte. The in-page walk that `cursor_walk` and `dead_pointers` share
assumed a page is a dense run of records: three hexmap bytes of
control, then data chunks, then the next record. But a page also holds
HOLES -- the free tail a first-fit split leaves behind, the span a
reclaim freed -- and the walk consumed a hole's bytes as a control
block and then read every record after it one phase out of step: live
rows that no cursor, no index rebuild and no reclaim could see. A
knowledge base then lost single clauses at every vacuum -- the rebuild
dropped what the walk could not show it -- and the loss looked random
because it depended on where the allocator had split. `sides/2` gone
from eleven bases, one `hex_direction/2` row at a time, four
`map_tile/3` rows of 960: the family's year of "store transients" has
this shape.

The proof was forensic: a raw scan of a snapshot found 14 live
`unit_hurry/2` records where the index answered 12, and the hexmap
before the first missed record read `[144 144 198 0 0 64]` -- a record
ending, then a three-chunk hole, exactly a control block wide. The
startup walk had learned this lesson long ago and wrote it down ("a
read straight through a SHORT free run into the record behind it...
one byte decides"); the fix gives the other two walks the same one
byte: a record's first chunk always carries the high bit, a free chunk
never does, so a low byte advances the walk by one and nothing else.
`bench/composite-check.cpp` pins the worst case deliberately -- a
7-chunk span reclaimed, a 4-chunk row allocated into it, the 3-chunk
tail as the hole, and the row behind it must still answer.

A vacuum on the fixed engine HEALS a store the bug damaged: the
rebuild finally sees the hidden rows and maps them back -- one pass
brought a live store from 170 000 visible rows to 263 000, and every
base that had "lost" clauses answered whole again. Rows hidden by the
bug were never gone; they were unlit.

## The page list was one chain, and a write was quadratic in its own rows

Reported from downstream, diagnosed here. An embedding client wrote rows
into a fresh store and the time went **16 000 rows 0.53 s, 32 000 1.42,
64 000 5.77, 128 000 26.9** on Linux, while the assert loop that fed them
stayed flat at 3.8 µs a clause -- so it was the store, not the interpreter.
Two facts came with it, and both were load-bearing: **splitting the rows
over 128 predicates did not help** (29.0 s against 24.9 s for one predicate
of 128 000), which ruled out the obvious guess of one index key's value
chain; and **no vacuum moved it**, which ruled out dead rows. It was
recorded as undiagnosed rather than guessed at.

Reproduced on macOS at 1.13 / 2.15 / 5.14 / 15.0 s for the same four
sizes, and a sampling profile named it in one line: **57 % of the process
inside `cursor_walk`, called from `seq_next` through `seq_with_current`.**

Every row a consumer inserts draws a sequence value, and a draw is a
CURSOR -- over the sequence's own key, which owns one page holding one
row. But `cursor_walk` snapshots the page list under the lock, and the
list was ONE chain for the whole store: it walked every entry to count
them, allocated two arrays of that size, walked every entry again to
filter, and did all of it twice, because a second round is what proves no
page appeared during the first. So a draw cost O(pages in the store) --
and the store's pages grow with the rows -- which is a write quadratic in
its own rows, with the two arrays' allocation and zeroing as the constant.
That also explains both of the facts above: pages are one store's however
the rows are named, and the pages a walk steps over are LIVE, so a vacuum
has nothing to take.

The fix is a second chain. Every `PageEntry` now also sits in the chain of
the pages under ITS KEY (`key_next`, bucketed by an FNV fold of the key's
twenty bytes into 251 heads), and `cursor_walk`, `dead_pointers` and
`drop_key_pages` walk that one; `allocate_new_page` takes the `__FREE__`
chain instead of scanning everything for a free page, and `_free` finds
the page it is emptying in its own key's chain. The whole-store list stays
exactly as it was, because startup walks every page whatever its key, and
so does the DBA's page dump. A bucket may hold two keys, so every walk
still checks the key it reads. Nothing in the format changed.

| rows one process writes | before | after |
|---|---|---|
| 16 000 | 1.13 s | 0.97 s |
| 32 000 | 2.15 s | 1.82 s |
| 64 000 | 5.14 s | **3.69 s** |
| 128 000 | 15.0 s | **7.45 s** |

-- each doubling now costs twice where it cost nearly three times before
(macOS, the same machine and the same binary but for this change).
`mvccs_test` guards it with a counter rather than a stopwatch:
`mvccs_cursor_steps` is a thread-local tally of the page entries a cursor
has stepped over, and the case takes a difference across one draw and
refuses a walk longer than the store has pages. The single chain stepped
over four times that.

What was left was linear, and it was `ftruncate`: two thirds of the
remaining time, because the mapped store grows the file by exactly the
bytes written and a fresh page is six extending writes. That is the next
section.

## And then the growing itself, which was six ftruncates a page

A mapped page may not be touched past the file's end, so `mapbuf`
ftruncated to the new length before every extending write and then
memcpy'd into the mapping. On APFS moving a file's end is a metadata
transaction -- **115 µs a call, measured** -- and a fresh store page is six
of them: four for its hexmap slice, two for the page itself. So the store
grew at 688 µs a page, and after the page-list fix above that was two
thirds of what a writing process spent.

`StreamIO/mapbuf.cpp` grows the file **a megabyte at a time** and cuts it
back to what was written at every `sync_to_disk` and at `close`. Every byte
of content still goes through the mapping, exactly as before; the kernel is
asked only to move the end, and asked 1/128th as often. Three ways were
measured on the store's own write pattern -- `bench/grow-bench.cpp`, 2 000
pages of six extending writes each plus the in-place hexmap rewrites a row
allocation makes, which is the mix a bench that only appends would miss:

| | a page, APFS | a page, ext4 |
|---|---|---|
| ftruncate per extending write | ~700 µs | 23 µs |
| pwrite the extending write | ~45 µs | 4.9 µs |
| **chunked grow, cut back at sync** | **~6 µs** | **5.2 µs** |

End to end, 128 000 rows into a fresh `--embed` store, three runs each on
one machine: **9.22 s → 3.6 s** here, and 26.9 s → 2.2 s on the Linux box
with the page-list fix above.

**THE MIDDLE ROW WAS TRIED AND WITHDRAWN, AND THE REASON GIVEN FOR
WITHDRAWING IT WAS WRONG.** `pwrite` appends and extends in one call and
keeps the length exact at every instant; it went out because a store
written that way came out intermittently unreadable to the next process on
Linux/ext4 -- about 30 % of first reads -- and because it was the one thing
that had changed (saman-pasha/ZiguratIP#32, found by an interleaved 20-run
A/B swapping only `libStreamIO.so`). This file said the mixing of write
paths was the variable. **It was not**, and "The stamp in the future" below
is what it actually was: the fault survived the withdrawal at the same
rate, and what the three growth strategies did was move a clock's lead
across zero. The chunked grow stays because it is the fastest of the three
and because one path writing the bytes is a good rule -- not because it
fixed anything.

What the chunked grow costs is a window: between one sync and the next the
file is up to a megabyte longer than its writes, so a KILL can leave whole
pages of zeros past the last real one. A chunk is a whole number of store
pages, and `memory_initialize` now refrees a page whose twenty-byte key is
all zeros -- growth nobody wrote, or a page header torn mid-write, which
shadow paging says never happened either way. Measured: a writer killed
mid-write leaves a 20 MiB store, the next open refrees the zeros, and 500
rows written after it do not grow the file by a byte.

## The stamp in the future, which the faster writes only exposed

Diagnosed downstream, on the store the two sections above made faster, and
it is the better finding of the three because it explains why they looked
guilty. `version_time` answers the wall clock in microseconds -- or
`clock_last + 1` when two calls land inside one, and `clock_last` is PER
PROCESS and only ratchets. So a flush that makes more calls than it has
microseconds pushes the clock past real time, where nothing outside that
process can see where it got to. `commit_transaction` takes ONE such value
for the whole transaction and `commit_pointer` writes it into every
committed row's `create_time` — which are the only reader-visible stamps a
commit sets.

**So the writer exits before the clock it stamped its own rows with.** A
reader is a new process: its `clock_last` is 0, its snapshot is the true
wall clock, and `alive_at`'s "born after this read began" then hides every
row of that commit — the catalogue row included, which is why the symptom
is a missing predicate rather than an empty answer, why a second read
milliseconds later is perfect, and why nothing is ever lost.

Measured on Linux/ext4 over fresh `--embed` stores, the commit stamp against
the wall clock at the writer's exit, with the first read at three delays:

| rows | commit stamp leads by | d=0 | 5 ms | 20 ms |
|---|---|---|---|---|
| 500 | -3.0 ms | 8/8 | 8/8 | 8/8 |
| 2 000 | +1.9 ms | 8/8 | 8/8 | 8/8 |
| 8 000 | +10.4 ms | 7/8 | 8/8 | 8/8 |
| 32 000 | **+25.6 ms** | **0/8** | 3/8 | 8/8 |

-- the delay a store needs is the lead its own stamp carries. And with only
`libStreamIO.so` swapped, at 32 000 rows: **-16.5 ms** on one ftruncate a
write, **+9.6** on the pwrite, **+26.3** on the chunked grow. The lead
crosses zero exactly at the two commits that were blamed, in the order their
failure rates ran. Neither put a defect in; both made the flush fast enough
for the same number of clock calls to outrun the microseconds available.

`clock_settle` is the answer: **a commit writes no stamp that real time has not
reached** (unless the store is more than a second ahead of the machine's clock, 1.2.1,
below). Since 1.0.6 it waits before it takes its stamp, with the streams
guard given back; through 1.0.5 it waited after its rows were written, so a
process killed there left the very commit this section is about ("A writer
killed in the middle of a write"). An ordinary commit leads by microseconds and
spins them out; a flush that outran the clock sleeps the difference in one
call. `mvccs_test` pins the invariant
without needing two processes or a fast machine: it burns the clock
milliseconds ahead on purpose, commits, and requires `clock_ahead()` to be
back at or below zero with the row it stamped readable behind it.

## The store is in the writing machine's byte order

Asked as a question and worth an answer in the file, because the answer is
asymmetric and was written down nowhere: `grep -ri endian` over this
repository hit no document, no engine source and no header — only the
anonymous namespace inside `StreamIO/nbostream.cpp`.

| | base | an `int64_t` |
|---|---|---|
| `networkstream` | `nbostream` | `reorder()` — octets reversed on a little-endian host, so **the protocol is big-endian on the wire** |
| `filestream`, `mapstream`, `bufferstream` | **`hbostream`** | a raw eight-byte read, **no swap** |

That asymmetry is the right one: a connection crosses machines and a store
does not. But nothing said so, and a store carried across the boundary
anyway would **open** — the page list is built from twenty-byte hash keys,
which are byte arrays and read the same everywhere — and only then start
reading control blocks whose every int64 is reversed: transaction ids,
stamps, reference addresses, B-tree keys. What comes out of that is not an
error, it is nonsense, and the first thing it does is write more of it.

So a store now keeps a mark beside it, `byteorder.bin`: a magic written in
host order at the store's first open and read back at every later one.
Equal is the same order; **reversed is refused by name**, saying what
happened and why a store does not travel; anything else means the mark
itself is damaged. `store_order_check` is called by the consumers that
know a store's directory — `ziguratip/loadmemory.cpp`, and an embedding
application's own open — because the engine is handed two streams and never learns a
path. The test binaries make their own stores in `/tmp` with no directory
to mark, and are unaffected.

**What it cannot know** is where bytes written before the mark existed came
from: a store that predates it gets a mark stamped with the opening host's
order, which is a guess. It is honest about everything after that. The same
limit applies to `golden/` — those are little-endian bytes, so the
carry-over acceptance would be wrong on a big-endian box and would now
refuse rather than mislead.

## A lookup is a read, and the guard now prefers writers itself

This one took four measured rounds, a livelock, a withdrawal and a machine
this repository is not developed on. It is written out at length because the
shape of the mistake is more useful than the fix.

**What started it.** The tenth trace point was added so ZiguratIP#37 could be
answered without patching a working copy. Bracketing a reading thread's
acquisitions showed **98 % of its exclusive guard time was the index lookup**
-- two exclusive acquisitions per `cursor_equal` at 223 µs each, against
3.2 µs for its `begin` and 5.7 µs for its `commit`. Neither acquisition is a
write. `bt_cursor_equal` took the exclusive side because it never asked for
anything else, exactly as `read_row` did before `e8ada3f`.

**The window was the blocker.** A cursor releases the guard around its
callback, and found what to hand back through `tl_streams_held` -- a name
only an *exclusive* hold ever set. A lookup holding the shared side would
release nothing, and a callback that wrote would construct an exclusive guard
under a held shared one, which `Streams::lock` refuses by design.
`tl_streams_shared` names a shared hold the same way, and the window hands
back whichever side the thread has.

**Then it livelocked a four-core box, deterministically.** Shipped as
`0dd8b2a` on the strength of a sixteen-thread measurement -- exclusive guard
time 10 248 ms to 7 624 ms, the suite 10.61 s to 8.04 s -- and on four cores
`lookups_survive_a_writer` never finished, four runs of four. Six readers in
a tight `do { cursor_equal } while (writing)` loop overlapped continuously
and the writer they were waiting on was granted the guard **zero times in
120 rounds**. Not a red case: a **hang inside `build.sh`**, so the box could
not build the release at all. Withdrawn in `3e2ce4e` the same evening.

**The cause was not the ratio of readers to cores.** 32 readers on 16 cores
is 2x oversubscribed and finishes in 0.21 s; 6 on 4 is 1.5x and never
finishes. Instrumented on the box that had it: **36 729 941 of 36 731 243
shared grants were made while a writer was already queued.** `streams_rw` is
created `PREFER_WRITER_NONRECURSIVE_NP` and on glibc that defers nothing.
The same barging is in the grants `read_row` has taken since `e8ada3f` (98 of
99, 163 of 163, 7 108 of 7 109): it was always there, and only the volume of
a shared cursor made it load-bearing.

### So the guard prefers writers itself

`Memory` carries `writers_waiting` under a mutex and a condition variable.
The exclusive path announces itself before `pthread_rwlock_wrlock` and
broadcasts once granted; a shared acquirer **sleeps** while the count is
above zero. Three decisions in that sentence were each bought with a
measurement:

* **It sleeps rather than polls.** The first build stood a reader down with
  `usleep 20` in a loop. The writer passed 120/120 rounds at every reader
  count -- and the **lookups collapsed 14x to 57x**, ranges not overlapping
  at any count. 15 688 sleeps to serve 142 lookups, 110 sleeps each, because
  a nominal 20 µs sleep among thirteen runnable threads on four cores
  measures ~137 µs. A reader was standing down 137 µs to let through a
  `begin` that holds the guard for 3.2 µs. The gate's *decision* was never
  the cost; its *granularity* was.
* **The preference is bounded** -- `GATE_STANDDOWNS = 2`, then the reader
  takes the shared side regardless. Strict preference is unbounded by
  construction: a reader defers while *any* writer is queued, so a workload
  whose writers never stop arriving is one where readers never run. That is
  this fault mirrored, and a downstream HTTP worker pool -- every request a
  short exclusive acquisition -- is exactly that shape. The bound removed **98 %** of stand-down time and is the change that
  mattered most; a `pthread_cond_wait` is only 56-88 µs against the poll's
  86-99 µs, so the win was the bound and not the sleep.
* **The broadcast fires on every grant**, not when the queue empties. A
  reader waiting for zero would sleep through a continuous stream of writers,
  and never reaching zero is what a busy store looks like.

The mutex stays because a condition variable needs one: it is what makes the
wait and the wake race-free, not what protects an integer.

### And why the two halves landed as one commit

**Neither is an improvement alone.** The gate by itself is a *regression* on
a tree whose lookups are exclusive -- 0.02 to 0.18x of ungated lookups at
every reader count -- because `writers_enqueue` cannot know its caller, so
**every reader's own lookup enqueues as a writer**. At twelve readers about
90 % of the queued "writers" are readers, all deferring to each other. The
shared lookup by itself livelocks. Only the pair is better than master, so
they are one commit and there is nothing to bisect into.

**Measured on the four-core box, five repeats an arm at every reader count,
100 runs with no `STARVED` anywhere:**

| readers | ungated lookups | gate alone | **both** |
|---|---|---|---|
| 2 | 149 | 4 | **279** |
| 4 | 352 | 62 | **1 727** |
| 6 | 1 449 | 119 | **2 192** |
| 8 | 931 | 63 | **2 414** |
| 12 | 4 167 | 79 | **3 638** |

Five range separations out of five against the gate alone; against ungated
the ranges overlap everywhere except N = 4, so the honest claim is *at least
as good as ungated at every count and clearly better at four readers*. The
writer pays **1.13-1.37x** against a ceiling of 3x -- the gate alone makes it
*faster* than ungated and the shared lookup gives that back, which is the
same trade seen from both ends.

**The number worth keeping** is the exclusive acquisition count, which is
flat in N: **364 at two readers, 384 at twelve**, against ungated's 662 and
8 718. The difference of 20 is exactly the 20 extra `begin`/`commit` calls
ten more readers make. The lookups have left the exclusive side entirely.
Shared grants made while a writer was queued fall to **17-26 %**, from the
99.996 % that opened the issue, and the stand-down fires 0.8-1.9 times a
lookup -- under the bound, and rarely reaching it.

### What is still exclusive, and deliberately

`bt_cursor_dep` and `bt_cursor_equal_dep` invoke their callback with the
guard **held** -- `bt_emit_key` calls `dcb` directly, there is no window
there -- so a write inside a dependent callback rides an exclusive hold as a
nested no-op and would meet the refusal on a shared one. The first attempt
gave them the ask too and `composite under load` threw
`an exclusive streams guard under a shared one` on the first run. A window
for the dependent callback would let the pair go shared as well, and would
also be a new unlocked window in the machinery ZiguratIP#33 was fixed in.

The case `update in a lookup` is what holds all of this honest: a write from
**inside** a lookup's callback at READ COMMITTED, eight threads on their own
rows. Nothing in the suite did that before -- `find_then_update` looks like
it and is not, capturing the row in the callback and writing after the cursor
returns.

### The lesson that is not about locks

A sixteen-thread box cannot find this and a four-core box cannot miss it.
The suite ran green here twenty times over while the machine that mattered
could not complete a single run. **Anything that changes the guard's mode
goes to four cores before it gets a version number**, and the measurements in
this section are not ours -- they are ZiguratIP#37's, on the only box that
has ever seen either fault.

## A rollback that undid nothing was syncing anyway

Found by chasing a millisecond-scale exclusive hold at the end of every
request over the binary protocol -- 10 of 20 requests on `f1ff4d5`, median
1 194 µs -- and ruling out two explanations first, the second of which was
proved right as a *mechanism* and wrong as a *cause* by its own control:
`loadzigurat.cpp` asked `engine_transaction_id` for an id to print in
`Transaction Closed`, and that call stages, so it opened a second
transaction on every connection (the ids stepped by 2; by 1 with the call
removed) -- and the hold did not move.

What was left was the one thing that control could not touch, because a
destructor runs either way: `ConnectionScope` rolls back on every connection
teardown, and **`rollback_transaction`'s `sync_disk` was unconditional**.
`commit_transaction` has had the short-circuit for as long as its comment has
-- *a transaction that wrote nothing has nothing to make durable* -- and
rollback never got it. A teardown the server's own comment calls "a no-op on
the clean path" was a no-op in **work** and two fsyncs in **cost**.

Now a rollback syncs only when it undid staged rows. The safety argument is
commit's, already written there: a crash resurrects an open record that
licenses nothing, which startup treats as the no-op it is; the only
difference is that this record is being freed rather than kept.

**Measured on the four-core box, `ee08330` against `f1ff4d5`:**

| | before | after |
|---|---|---|
| holds over 1 ms, 20 sequential requests | 10 / 20 | **1 / 20** |
| stand-downs per request, 4 / 8 / 12 workers | 0.220 / 0.439 / 0.427 | **0.046 / 0.072 / 0.073** |
| shared grants that barged, 4 / 8 / 12 workers | 4.7 % / 15.7 % / 15.6 % | **0.37 % / 1.07 % / 1.16 %** |
| throughput, 2 / 4 / 8 / 12 workers | | **no consistent direction** (+13, −10, −3, +10 %) |

**It is a correctness fix that also removes five- to sixfold of the guard
contention, and it is not a throughput improvement on that workload.** The
fsyncs ran after the reply had gone, so the client never waited on them;
what waited was every *other* connection, because the guard was held across
them -- which is the same finding as the rest of this file, one level down:
the cost of a hold is never paid by the thread that takes it.

**The survivor was the scheduler.** A ~9-22 ms hold, about one request in
166 (first read as one in twenty, off three samples of twenty), present
across four arms and three engines and predating everything above. A
downstream investigation chased it through the dependent callback (92 µs), cold reads (zero misses in
72 000 key reads) and the walk (one key) -- every counter aimed at code came
back empty -- until the guard trace carried the thread's CPU time beside its
wall time: **22 779 µs held, 103 µs on CPU**, and inside it
`Utility::random_bytes` at 22 729 µs wall and 56 µs CPU. One `read()` of eight
bytes from a kept-open `/dev/urandom`, which cannot block; a syscall is a
scheduling point, and the thread was preempted there with the guard in hand.
Nothing ran. Nothing else could take the guard.

So every cursor now builds its `Statement` **before** it takes the guard, not
inside it (`1abfea6`): the constructor touches only thread-local fields and
never needed one. It does not stop the deschedule -- their run on the fix
shows `draw STALLED 18841 us, on cpu 66 us`, the same as ever -- it stops the
deschedule being inside a global lock: **zero `guard HELD` lines in 400
requests, and the stall that did occur had no hold beside it.** Stand-downs
per request stayed under 0.07 at every width. The cost of a hold is never paid
by the thread that takes it, one more time.

What is left on that path is 1.73 cached keys of descent per lookup, and
**105 such lookups per request** -- a downstream client's number, from a
fresh store per request re-fetching every predicate it touches. Fewer
acquisitions is the lever on a scheduler tail, not shorter ones; the other
lever is the dependent-callback window above, which would make those
acquisitions shared.

And the log line got the accessor it should have had: `engine_transaction_peek`
answers the id a thread's transaction has or last had and never stages,
where `engine_transaction_id` opens one to have an id to give.

## The dependent lookup stays exclusive, the cache stays on, and the reason was never in the engine

Two issues, ZiguratIP#39 and #40, chased two costs that turned out to be one
thing, and the record of how is worth more than the answer.

**The two costs.** On a four-core Firecracker guest with twelve pool workers
and a read-only page, taking the dependent pair's lookups shared cost 12 %
of throughput (`archive/dependent-window`, `archive/lazy-window`), and the
B-tree cache -- 1.84 MB, a 100 % hit rate -- cost 15-24 %: removing it made
the lookup-heavy page faster. On this sixteen-thread box the same two
changes are wins: the shared lookup 24 % on the contention suite, the cache
2.6x at one reader and 1.3x at sixteen on a mapped store, 7x on a filebuf.
Same code, opposite signs.

**What was refuted, each by an arm on one binary with one variable:** the
number of private mappings (a capped pool, flat from twelve to one --
`archive/reader-pool`); the cache mutex (64 stripes, flat to four figures --
`archive/cache-stripes`); the stream object (a private filestream in place
of the mapstream, 12 % of the gap with overlapping ranges --
`archive/reader-file`); the cache table's pages (one 2 MB page, 6.5 % --
`archive/cache-hugepage`); the acquisition count (160 and 54 within a
point); the guard wait (0.06 % of a request, sign inverted); the mutex
reaching the kernel (fewer futex calls with the cache than without); false
sharing on `Memory` (killed by the struct layout). Every one was named from
source with the right shape. Every one was wrong.

**What it was:** `/proc/interrupts`. Every difference in every pair is
**system time** -- user time identical to three decimals -- and each pair's
extra system time divides by its extra reschedule IPIs to the same price:
**17-19 us per cross-vCPU wakeup, a VM exit.** `RES` 44 a request against 5;
TLB and timer flat. Neither the cache nor the shared lookup is a cause; each
makes more threads runnable at once, and on that guest every wakeup that
lands on a halted vCPU is an exit. At one worker the cache is 0.24 ms a
request *cheaper*: nobody to wake. The chain of refutations was innocent for
one reason -- none of it was ever the thing being paid for.

**Confirmed on a second instrument, with no reboot.** The guest has no
cpuidle driver: an idle vCPU halts at once, so there is no polling window
and the tunable that would widen one is inert. The check that needed no
reboot was placement. Pinned to one vCPU with `taskset`, so that the store
cannot wake another vCPU, the cache's cost fell from +0.809 ms of system
time a request to +0.006 ms and its extra reschedule IPIs from 43.5 to
2.6, with nothing else changed -- one binary, one library behind an md5
gate, one affinity mask. And with the wakeups gone the cache is a cache
again: 0.224 ms of user time a request saved and 2.3 % more throughput at
twelve workers, ranges separated -- the one-worker result reproduced at
twelve by removing only the cross-vCPU path. Only the within-arm
differences are measurements: pinning itself costs a fifth of the
throughput, and `RES` is system-wide.

**So nothing here changes.** The dependent pair stays exclusive and the cache
stays on, because those are the defaults that measured fastest on the box
that pays the exits, and the per-machine knobs that already exist --
`ZIGURATIP_PARALLEL_READS=0`, `MVCCS_NO_CACHE` -- are the right shape for a
decision that belongs to the host, not the workload. The archived branches
are what to rebase if a guest's idle path is fixed and the measurement flips:
`archive/lazy-window` carries the lift, the guard counters and the
dependent-callback cases, all correct, over a read path that was never the
problem.

**And in the shipped configuration neither cost exists.** The client
took its own lever, prewarming -- 52 predicate fetches a request to 1,
104 dependent lookups to 2 -- and with it the shared-path penalty fell
from 11.5 % to 0.9 % with overlapping ranges, and the cache from 1.24x to a
wash. Fewer threads handing off is the only lever on a wakeup cost, and it
was downstream's.

**Two things the chain leaves behind that are true everywhere.** A
per-request total divided by an estimated count is not a per-operation cost
-- four numbers in these issues were built that way and all four were wrong.
And an instrument that yields a plausible value instead of an error is the
failure to fear: an empty environment variable that reads as set, `env`
options after an assignment, a `grep` for a filename that does not exist,
a build that measured the previous library with exit 0 -- eight of those
between two sessions, every one caught by checking an artefact rather than
a number.

## A hashed index, a growing table -- and the index mapped in bulk at the commit

The question (2026-10-04): a downstream table keeps a Bitcoin block's
transactions as rows -- an id from a sequence, a composite `(kb, height)`,
a `txid` String index -- and a block of 2,000 transactions took 0.12 s on
an empty table and ~1 s at two million rows. Insertion should not grow
with the table. `bench/table-bench.cpp` puts that table in the engine
alone: 2,001-row blocks, one transaction a block, mapped store, 64 KiB
pages, 1,000 blocks; `p` the id, `h` the composite, `t` the hashed txid.

**Only the hashed index grows** (before any change):

| indexes | block 1 | block 1,000 | inserts, block 1,000 | commit, block 1,000 |
|---|---|---|---|---|
| none | 0.012 s | 0.044 s | 0.033 s | 0.011 s |
| `p` | 0.022 s | 0.075 s | 0.062 s | 0.013 s |
| `ph` | 0.031 s | 0.094 s | 0.078 s | 0.016 s |
| `pt` | 0.064 s | 0.956 s | 0.432 s | 0.523 s |
| `pht` | 0.043 s | 0.994 s | 0.458 s | 0.536 s |

A String key folds to a 64-bit hash (`doc/table.md`), so every row lands
in a random leaf of a tree that grows. **Where its time goes**, from 60
gdb samples of the `pt` run near block 350 and an strace of its syncs:
half in `msync` -- the commit's first `sync_disk` writing back the pages
the block dirtied, 0.27 s for the data file and 0.05 s for the hexmap,
the two later syncs a few milliseconds -- a third walking key records
(`bt_key_read`: a node's keys are a linked list read from its head, a
record cache miss a `pointer_at`, a seek and seven reads through the
stream), and 8 % in `allocate`'s first-fit walk. Each random insert
rewrites three records in place where they happen to live -- the leaf
node (its degree), the key before and the key after (their links) -- so a
block of 2,001 random keys dirties up to ~6,000 pages scattered through
the file, and the commit waits for every one.

**The record cache is now sized by the store, not a constant**: 65 536
node slots and 262 144 key slots by default (~30 MB), `MVCCS_CACHE_NODES`
and `MVCCS_CACHE_KEYS` to change them -- caps since, which it grows to
rather than starts at ("The record cache grows to its size", below). Measured on `pt`, 1,000 blocks, one
sitting: the old 4 096 / 16 384 averaged 0.276 s of inserts a block, the
new default 0.241, a million key slots 0.218; the commit, 0.335 s, did
not move. Bigger helps a little; the walk, not the misses, is the cost.

**Deferred index maintenance: the bulk insertion.** A row's entries in
every NON-UNIQUE index now queue during its insert (`bt_map` /
`bt_map_multi` reached from `online_insert` / `online_update`) and the
transaction's commit maps them all at once, sorted by index and key,
before it records its intention -- so the values are staged under the
transaction and flip with its rows exactly as before. A unique index
still maps at the insert and refuses a duplicate there. The inserting
transaction sees its own rows: every cursor entry, every unmap, a
truncate and a drop map the queue first. Each entry carries its row's
query id (a statement still does not see the rows it inserted itself) and
staging time (a partial rollback treats a row and its values alike); a
rollback drops the queue, a partial one the entries of the rows it undoes.
No other transaction needs the queue: a value is its row's transactional
twin, so the values of rows nobody else can see are invisible to everyone
else anyway. `MVCCS_DEFER_INDEX=0` maps every entry at its insert, as
before. `defer-check.cpp` pins all of it, both ways, in `build.sh`; armed
-- the cursor drains and the rollback discard taken out -- six of its
checks go red. Measured, `pht`, 1,000 blocks, one build, one sitting:

| | queue off | queue on |
|---|---|---|
| inserts, average | 0.248 s | 0.042 s |
| commit, average | 0.334 s | 0.369 s |
| a block, average | 0.582 s | **0.411 s** (-29 %) |
| block 1,000 | 0.950 s | **0.676 s** (-29 %) |

The index work left the inserts (0.248 s to 0.042) and came back to the
commit as 0.035 s: mapped sorted and together it is a fraction of what it
cost one row at a time. **Through the server** -- the downstream case
itself, a client process a block, sixteen rows a procedure call, five
tables that differ only in their keys, 500 blocks each, the server
restarted with and without `MVCCS_DEFER_INDEX=0` in one sitting:

| a block, average | queue off | queue on |
|---|---|---|
| id, (kb, height), txid | 0.802 s | **0.626 s** (-22 %) |
| id, txid | 0.768 s | **0.606 s** (-21 %) |
| (kb, height, idx, seq) primary, txid | 0.796 s | **0.625 s** (-21 %) |
| id, (kb, height) | 0.369 s | 0.361 s |
| id only | 0.344 s | 0.341 s |

The two tables with no hashed index are the control and did not move;
the queue-off run went second, onto pages the first run's TRUNCATE had
freed, which if anything favours it. **What is left is the writeback**: near block
500 with the queue on, `msync` was 58 % of the wall clock, ~0.26 s of
each commit, and it still grows with the tree.

**Why an indexing thread would not finish the job here.** The method
reviewed was a second thread applying the queue while the inserting
thread goes on. In this engine two things defeat it. One `Streams` guard
is exclusive for every write to the store, so the indexer's tree writes
and the rows' writes take turns; and every commit's `sync_disk` is an
`msync` of the whole mapping and an `fsync` of the one data file, so
whichever thread commits pays the writeback of the index pages the other
dirtied. It becomes worth building together with the change that makes
insertion constant: index records in a store of their own (their own
file, guard and sync schedule), the queue made durable as a journal
record in the main store at each commit, the indexer applying it in large
sorted batches and syncing the index store on its own clock, a lookup
consulting the not-yet-applied entries in memory, and recovery replaying
the journal. The other half of the bill -- three records rewritten in
place per random insert -- is the key-list layout; a node stored as one
record would rewrite one. Both change the store's layout, so both are a
decision, not a fix. What was built (next section) keeps the one store and
changes what such an index is instead; a thread was tried again there, on
the merges, measured, and replaced by pacing them across commits.

## The log index -- an insertion that does not grow with the index

The bulk map at the commit took a quarter off and left the growth where
it was: each random entry still rewrote a leaf and its two neighbouring
key records in place, wherever they lived, and the commit's `msync`
waited for every page that dirtied. No in-place tree gets out of that --
a random key lands on a random page -- so for the indexes that can do
without a tree's descent the structure changed: a **single-level,
non-unique** index (a transaction id, any String key, a plain foreign
key) is kept as sorted **runs**, written once and never edited -- a
log-structured merge tree's shape, and that of the LevelDB a Bitcoin node
keeps its transaction index in. A commit's index work is one sequential
append of its sorted entries, whatever the index already holds.
`mvccs-lib.cicili`, "THE LOG INDEX" and "THE MERGE, PACED", have the
design; in short:

* **An entry is `(key, row address)` and says nothing about the row's
  life.** The tree's values are their rows' transactional twins; a log
  entry is written once, at the commit or earlier, and the ROW answers
  the visibility question when a cursor reaches it (`visible()`). That is
  sound because a row version
  never changes its columns -- an update writes a new version at a new
  address -- and a row is never reclaimed except by TRUNCATE, which frees
  it only once a run that does not name it has replaced, durably, every
  run of the log. A delete, and an update's old version, write nothing at
  all.
* **On disk**, records of the index's own key: one META, and for each run
  its blocks (half a page of sorted pairs each) and then its head, written
  last, so a run whose head is on disk is whole. A merge's head names the
  runs it replaces. The load keeps every whole run nothing replaces and
  frees the rest, which is everything a crash can leave behind.
* **Cursors**: equality halves the in-memory block directory of each run
  and then the block; the ranges, not-equal and the full walk merge the
  runs in key order. Each row goes to the caller through the same window
  `bt_output_vcb` opens.
* **The merge**: a run's tier is its size (4 096 entries, then every
  four-fold); four runs of a tier merge into one, streamed a block at a
  time, so an entry is rewritten once per tier it climbs, sequentially.
  The merged-away records are freed only after the next commit's first
  sync has made the merge durable, and only once no cursor holds them.
* **Which, and the switch.** A unique index must refuse at the insert and a
  composite keeps its dependent trees; both stay trees. `MVCCS_LOG_INDEX=0`
  keeps every index a tree. A store moves an index across at its attach:
  a tree's entries into a log, or a log's live rows back into a tree, each
  value committed as it is written and born when its row was.

**The merge, paced.** Merged whole in the commit that completed its set,
a tier's merge is that commit's to pay, and each tier's is four times the
one below: on `table_bench` the blocks at 256, 512 and 768 took 0.2-0.4 s
for 0.05 elsewhere, and the next, at 1 024, would be four times that -- an
insertion constant on average whose worst case grows with the index. So a
merge is carried across commits: every commit that adds a run takes each
merge under way twice its own entries further (4 096 at least), lowest
tier first. A set takes its four runs' worth of commits to gather and its
merge half that at this pace, so a merge is done before its tier has
another set, and a commit's merge work is bounded by its own size times
the tiers, whatever the index holds. A merge under way holds its inputs
(nothing frees a block it has yet to read) and writes its run's blocks as
they fill; the head goes last, in the commit that finishes it, which lists
the run and lets the inputs go. Until then a cursor reads the inputs,
still listed, and never the half-written run, which is not; a crash
leaves that run headless, and the load frees it. A drop, a truncate, an
`unmap_key` or a store let go abandons the merges first.
`MVCCS_LOG_MERGE=0` merges whole in the commit, as before.

**The indexing thread, tried again and measured.** With the log, what was
left to take off a commit was the merge, which rewrites runs already
durable that nobody waits for -- the one place a second thread had work
of its own. It was built first: a commit that completed a set only
signalled, and the thread merged, a block each time it held the guard.
Under the one exclusive guard its writes took turns with the inserts,
and the next commit's `msync` paid for the pages it had dirtied, so the
cost moved one block later, grew nothing smaller, and the average rose
(the worst blocks fell at 257, 513 and 769 instead of 256, 512 and 768):

| `table_bench 1000 pht`, two alternating pairs | merges in a thread | whole in the commit |
|---|---|---|
| a block, average | 0.065 s, 0.061 s | 0.055 s, 0.054 s |
| the last 100 blocks | 0.081 s, 0.080 s | 0.068 s, 0.069 s |
| the slowest block | 0.427 s, 0.243 s | 0.266 s, 0.257 s |

and through the server -- 1 000 blocks, a client process each, so the
server is idle between them -- 0.1470 s a block against 0.1465, the one
slow block 0.76 s and 0.78 at the same merge: the gaps between blocks are
shorter than a merge. Pacing needs no second writer, and it is what
moved:

| `table_bench 1000 pht`, two alternating pairs | paced | whole in the commit |
|---|---|---|
| a block, average | 0.055 s, 0.058 s | 0.056 s, 0.055 s |
| the last 100 blocks | 0.069 s, 0.069 s | 0.066 s, 0.073 s |
| the slowest block | **0.156 s, 0.138 s** | 0.429 s, 0.378 s |

Through the server, the same 1 000 blocks, restarted with and without
`MVCCS_LOG_MERGE=0` in one sitting: paced, the slowest block 0.226 s and
none over 0.4; whole, 0.725 s at block 768. The averages, 0.147 s and
0.140 a block, are one pair and inside this machine's drift between runs;
the engine's two pairs above put them level.

`log-check.cpp` pins it, in `build.sh`: every cursor of the family, own
rows before the commit and nobody else's, deletes and key-changing
updates, a rollback after its entries reached a run, 300 commits merged,
`unmap_key`, the vacuum's shape and the reclaimed space written again, a
SNAPSHOT reader across a key-changing update, 5 000 rows in one
transaction -- the same answers with the log on, with it off, with whole
merges, on the mapped store -- one store carried from a tree to a log,
reopened, and back to a tree, a process each; and a merge left half done
(`engine_log_state` says so) while cursors, the inserting transaction, a
rollback, an `unmap_key`, a table's truncate and the vacuum's shape meet
it, and one left under way as a process ends, which the next takes up
again. Armed -- the abandon taken out of `unmap_key`, of the truncate or
of the release -- each goes red, the process dying mid-phase and the next
one losing rows.

## The free list, one list per key and size

With the index's growth gone, the inserts were what grew: 6 us a row at
the first block, 64 at the thousandth. gdb put a quarter of the samples
in `allocate`, and the allocator's free list -- one list of every key's
free spans -- held 27 434 entries at block 1 000, 21 001 of them the
rows' own: a fresh page leaves a tail too short for the next row of its
key behind it for good, one a page, and every allocation that met no fit
near the head walked them all, a cache miss a link. Now a span is chained
by its key's bucket AND a power-of-two size class: an allocation walks
its own class (bounded: it holds the spans just too short for it) and
then takes the first span of its key in any larger class, which fits by
construction. A short tail sits in a class nothing of its size asks for.
One sitting, `table_bench 1000 pht`, merges in a thread both ways: a
block 0.086 s on average with the one list, 0.066 with the classes; the
last 100 blocks 0.113 s and 0.076; block 1 000 0.136 s and 0.062.

## A sequence's NEXT, read where it was found

Every NEXT found its one row by a cursor walk -- a statement, the key's
page list copied twice, a walked-page map allocated, the page's hexmap
judged a byte at a time, nearly all of it free. In the server on a 6.5 GB
store, 2 001 NEXTs inside one procedure took 16 ms (the median of nine;
2 to 3 us a call on a small store). The row is written in place, so its
address stands until the sequence's storage goes: the walk now runs once,
the address is kept in the sequence's `initialized` (no member added, so
no compiled object changes shape), and each read first checks that the
address still names an allocated record in a page keyed to this
sequence, walking again when it does not. The same 2 001: 3 ms.
`mvccs.cicili` checks that ten draws after the first walk no page, and
that a draw whose row was freed underneath refuses, as it did when every
draw walked, instead of reading where the row stood.

## Where the growing table stands

One sitting, `table_bench 1000 pht` (2 001-row blocks, a transaction
each, the mapped store on 64 KiB pages), the engine before pacing:

| | every index a tree | the log |
|---|---|---|
| block 1 | 0.065 s | 0.029 s |
| block 1 000 | 0.599 s | 0.067 s |
| the last 100 blocks | 0.629 s | 0.070 s |
| a block, average | 0.411 s | 0.059 s |
| the commit, average | 0.378 s | 0.029 s |

Through the server, 1 000 blocks of 2 000 transactions written by a
client process each in one procedure call, the server restarted with and
without `MVCCS_LOG_INDEX=0` in one sitting (the merges then in a thread,
which the server pair above shows made no difference): 0.160 s a block on
average with the log, 0.387 s with every index a tree; block 1 000
0.165 s and 0.450. **What is left** grows slowly and is not the hashed
index: from block 1 to block 1 000 a row's insert goes from ~6 to ~20 us (the id's
unique tree and the composite `(kb, height)` tree are still trees, and
the rows' own allocation) and the commit from 0.017 to ~0.027 s. The
next section takes the id's tree out of that.

## The tail append -- a key above every key, unread

Run per index set, one sitting, the growth had one owner. With no index
a block took 0.024 s at the first and 0.027 s over the last 100 -- flat;
with the unique id alone (`p`) 0.027 s and 0.064 s, a row's insert going
from 5.9 to 22.8 us; the composite and the hashed txid added little on
top. gdb past block 1 000 of a `p` run put a third of the tree's time in
`bt_key_read`, four levels of `bt_map_rec` deep. A node's keys are a
linked list read from its head, so a key larger than every key -- a
sequence's id, a clock, a block height, the common insert -- walked EVERY
key of every node on the rightmost path, 64 to 128 a level, the walk
growing with the tree's depth.

So a descent that takes the last key at every level and appends at its
leaf's end records where (`BTTail`: the leaf, its head and degree then,
the new key's record, the key, the root), and the next key above that one
is appended there directly -- the same writes, none of the reads
(`mvccs-lib.cicili`, "THE TAIL APPEND"). The hint is a hint: before it is
used the leaf must still have the degree and head it had and be a leaf
with room, the tail key must still end the list holding the largest key,
both records must still be this index's, and the root the same; anything
else and the descent runs as before. Splits, `unmap_key` and the truncate
forget it, and a reset of the record cache (`drop_key_pages`) clears it.
It is kept per store beside the record cache, one entry an index, under
the index's own hash key, so every `BTreeIndex` attached to one tree shares
it; a dependent level never keeps one. `MVCCS_TAIL_HINT=0` walks every
time.

`tail-check.cpp` pins it, in `build.sh`, with the hint on and off, every
index a tree, the mapped store, and a reopened store in a process of its
own: ascending ids on a tree of two-to-four-key nodes (deep and splitting
constantly), every id found and the walk in order, the hint TAKEN
(`mvccs_tail_appends`); duplicates of the largest and of a middle key
refused; keys below the largest among appends; appended keys rolled back
and inserted again; `unmap_key` of the largest, a middle and the smallest
key; and 3 000 steps from one seed mixing exactly what makes a hint stale
-- inserts just below the largest key filling and splitting the rightmost
leaf, `unmap_key` of the largest and its neighbours, rollbacks -- among
appends, 610 of which went by the hint. The validation and the forgets
are two guards for one rule: with either taken out the check stays green
(the other covers it), with both taken out it aborts mid-run and the next
process finds the tree broken.

Measured, the same library with the hint on and off, two alternating
pairs of each:

| `table_bench 1000` | hint | `MVCCS_TAIL_HINT=0` |
|---|---|---|
| `pht`, inserts a block, average | **0.013 s, 0.014 s** | 0.024 s, 0.024 s |
| `pht`, the last 100 blocks | **0.048 s, 0.051 s** | 0.058 s, 0.058 s |
| `pht`, a row's insert, block 1 / block 1 000 | 4.9 / 5.3 us, 8.8 / 6.3 us | 6.6 / 13.0 us, 6.7 / 15.1 us |
| `p`, the last 100 blocks | **0.029 s, 0.027 s** | 0.040 s, 0.047 s |
| `p`, a row's insert, block 1 / block 1 000 | 5.1 / 6.0 us, 4.4 / 5.4 us | 6.3 / 13.0 us, 5.9 / 11.8 us |

A row's insert no longer grows with the table. (The `p` table's last 100
blocks, 0.027-0.029 s, are near the 0.027 s the same rows took with no
index -- but that run was an earlier sitting, so it is a pointer, not a
measurement.)

Through the server -- 1 000 blocks of 2 000 transactions, a client process
and one procedure call a block, the server restarted per arm -- two
alternating pairs could not resolve it: 0.154 s a block with the hint,
0.142 without, 0.136 with, 0.141 without; the last 100 blocks 0.153,
0.137, 0.137, 0.142. The first arm of each sitting carries a warm-up (its
first 100 blocks 0.18 s, the later arms' 0.13-0.15). What the hint saves
there, a few milliseconds a block at block 1 000, is a few per cent of
what the client process and the call cost, and this machine drifts more
than that between runs.

## A split that lost keys after `unmap_key` -- fixed

`tail-check.cpp` found it, with the hint off as much as on: after
`unmap_key` of 1 000 and then of 1 on a tree of two-to-four-key nodes,
every id inserted afterwards was missing and the walk out of order. A
scratch reproduction narrowed it to two deletes over ten ids (one other
key lost) and showed it at the production size: 241 `unmap_key`s, 37 ids
apart, over 20 000 ids at degrees 64..128 lost **3 036 other keys**. The
cause: `bt_combine_nodes` merges an underflowing node with its sibling
and, when the merge overflows, re-splits it through `bt_split_node`,
which wrote the upper half's degree as `min_degree`. A split after an
insert has `max_degree + 1` keys and, with `max = 2 * min`, an upper half
of exactly `min_degree`; a merge holds up to `min + max`, so the upper
half's recorded degree fell short of its list. Every walk that stops at
`degree - 1` then took a middle key for the last: the keys past it went
unfound, and inserts were appended after it, mid-list. `bt_split_node`
now counts the upper half (`degree - min_degree - 1`). Section 5b of
`tail-check.cpp` (286 `unmap_key`s, then appends) pins it and goes red
with the old count; every scratch case loses nothing now, hint on or off.
A store that ran `unmap_key` on a tree index before this fix can hold
such nodes; rebuilding the index -- the vacuum's drop and remap -- writes
it afresh. (A plain index kept as a log has its own `unmap_key` and never
reached this.)

## The record cache grows to its size -- it no longer starts there

Sizing the record cache for big trees ("A hashed index, a growing table")
built it whole when a store opened: 65 536 node and 262 144 key slots,
~32 MB, every slot a constructed record and then emptied. A process that
opens an embedded store to run one short program paid that before its
first read, and nothing else it did cost as much: a fresh store's process
took 69-93 ms to start where the build before the caps took 15-19 ms
(seven alternating pairs of whole processes), reached 36 MB resident
against 9, and took 8 131 minor faults against 1 393. With
`MVCCS_CACHE_NODES=1024 MVCCS_CACHE_KEYS=1024`, or `MVCCS_NO_CACHE=1`, it
started in 14-17 ms again. A server pays it once; a short-lived process
pays it every time.

**An array now starts at a sixteenth of its cap** (at least 1 024) --
4 096 node and 16 384 key slots by default, the sizes before the caps --
and grows four-fold, up to its cap, once it has missed as many times as it
has slots since it last grew. A small tree never pays for the big cache; a
big one reaches it after some 20 000 misses, a moment in a table of
millions of rows. A growth keeps every record it holds: under the wider
mask, the record in old slot `i` belongs at `i` or at `i` plus a multiple
of the old size -- a slot in the new part, which no other record moves to
-- and the slot it leaves is emptied. That last step is the one that
matters: a slot left holding its copy is unreachable under the new mask,
but the NEXT growth carries it to the record's slot again, and where the
fresh copy already sits there, the stale one lands on it.

**And the slot is now taken under the cache's mutex.** `get`, `put` and
`forget` computed it from the mask before locking, harmless while the
mask never changed. With growth, a reader filling the cache under the
shared guard can widen it between another reader's slot and its lock, and
that reader then writes its record where no lookup goes -- the stale copy
of the paragraph above, by another road. Every slot is computed inside the
lock now. (Argued, not tested: `tail-check` is one thread.)

`tail-check.cpp` pins it, reading the size through `mvccs_cache_slots`
(new): `main` caps both arrays at 16 384, so they start at 1 024 and must
grow four-fold twice; 25 000 shuffled ids (section 5d)
grow them to the cap with every id found after, and the reopened store's
reads alone grow its fresh cache to the cap with every id found. Armed --
the moved-from slot left as it was -- the first section already loses 621
of its 2 000 ids.

**What it costs a big tree: nothing a pair can see.** `table_bench 1000
pt` with the txid index a tree (`MVCCS_LOG_INDEX=0`) -- the run the caps
were sized on, two million rows under a random key -- mapped, the two
engines in ABBA order in one sitting:

| a block, average | built whole | grown | grown / whole |
|---|---:|---:|---:|
| first pair | 0.376 s (inserts 0.019, commit 0.357) | 0.371 s (0.016, 0.356) | 0.988 |
| second pair | 0.364 s (0.014, 0.350) | 0.371 s (0.016, 0.356) | 1.020 |
| the whole run | 375 s, 367 s | 374 s, 373 s | |

Each pair within 2 %, in opposite directions: the box's drift, not the
cache.

**And the start-up is back.** The same seven alternating pairs of whole
processes, the build before this change against this one: a fresh store
72-87 ms against 16-22, a reopened one 40-51 against 15-21, a process
that opens no store 11-16 in both; the fresh store's process 35-36 MB
resident against 9, and 8 132 minor faults against 1 410 (the build before
the caps: 1 393).

## The open reads a page's hexmap once (1.0.1)

`memory_initialize` walks every record of every page when a store opens --
to settle the records a transaction left locked and to list the holes for
the allocator -- and it read the hexmap a byte a chunk through the stream:
a `seekg` and a `read_std_ubyte`, the stream's sentry and the buffer's
`xsgetn` each time, a few hundred instructions a byte. cocolog's store of
two taught languages (322 MB, 452 515 live rows, 4 848 pages) took 3.80 G
instructions to open -- 88 % of a process that then fetched a predicate of
31 000 clauses -- and 0.42-0.69 s of CPU before its program began, paid by
every process that opens it.

**The walk reads the page's slice of the hexmap in one read** (`page_size
/ 16` bytes, 4 KiB on 64 KiB pages) and decides from it: the head byte
(free or record), the record's extent (`pointer_at_state_slice`), a free
run (`free_run_count_slice`). Whatever the slice cannot answer -- a record
whose end is past it, a slice the hexmap ends inside, no buffer at all --
goes to the stream functions exactly as before, so a torn page is salvaged
the way it was; and a page whose locked records were settled, which writes
the hexmap, has its slice read again. 0.29 G instructions, 0.06 s; what
is left is the walk itself, ~14 instructions a hexmap byte.

**And a row's chain is read 64 bytes at a time** (`pointer_at`, which
every cursor calls for every row): 1 300 instructions a row of a clause
table to 660. The bytes are decided in the same order; a block read past
the hexmap's end clears the stream before it answers or throws, as a byte
read that failed did, and every hexmap read in the engine starts with its
own `seekg`, so none depended on where the old one left the stream.

**Proved by the bytes the allocator writes.** The free list the walk
builds decides where every later record goes, so the same workload (300
inserts, an update of a 10 808-row predicate, a delete, 40 more inserts)
was run by the old engine twice and by the new once on copies of each
store, and the hexmaps compared: identical on two taught stores and on
four stores whose writer was killed mid-transaction after 1.2 to 3.5 s
(42-115 MB of locked rows, rolled back at the open) -- the old engine
against itself too, so the comparison can say something -- and the rows
read back the same by either engine. `consumer_test`, `contention_test`,
the carry-over, ageing, defer, log and tail checks are green, and all 111
Parsi objects in `home/ld` resolve against the new `libMVCCS.so`.

## A row's chain is read inside its page's slice (1.0.2)

`pointer_at`'s 64-byte block (above) read on past the row's run, and at the
end of the hexmap it read past what had been written. That was safe only
while a reader's length was never longer than the file, and it can be. A
read-only `mapbuf` learns the file's length by `fstat` when a read reaches
past the length it knew (`refresh`). A writer's extending write grows the
file a megabyte ahead (`grow`), and its next sync cuts the file back to
what it wrote (`shrink`). A length learnt between the two outlives the cut,
and a block near the end then touches a mapped page past the end of the
file: **SIGBUS**. macOS reports it as `FS pagein error: 22 Invalid argument`.
The server died so on GitHub's Apple silicon runner in two of cocolog's CI
runs, in a client's `COCOLOG::MACHINE_LOAD` under `log_cursor`, `log_emit`
and `pointer_at`; the fault address was the first byte of a page. The same
cut on Linux, a reader that opened during a writer's chunk of growth and a
64-byte read across the writer's sync, is a `Bus error` too.

**No block runs past the end of its page's hexmap slice now**: the block is
`min(64, hbpp - at % hbpp)` bytes. A record fits its page, so its run ends
inside the slice and no row needs a second read; `allocate_page` writes a
slice whole when it makes the page, so a block inside one never leaves the
file. The bytes are decided in the same order, and every answer and throw is
what it was. (The writer's growth and the reader's length are as they were;
`cursor_page_hexmap` already read a whole slice, and the other reads are a
row's own bytes.)

## A store under an address-space limit (1.0.3)

`ulimit -v` (RLIMIT_AS) counts the address space a mapping RESERVES, though
nothing of it is committed, and through 1.0.2 each `mapbuf` reserved a
gigabyte: the canonical pair two, and each thread that reads privately two
more. A mapping the limit refused left its stream at failbit, and the engine
read through it: a thread's private pair that was never mapped answered
every read with nothing, and the store answered as one that holds no rows,
saying nothing (cocolog called every stored predicate unknown under
`ulimit -v 4000000`). A writer's growth refused the same way wrote nothing
under a page already in the page list, the stream's failure cleared unseen by
the next write: the commit said nothing and the rows were lost. The streams'
half -- a mapping that asks for what it needs under a limit, a remap that
keeps the mapping it had, a read past a mapping by `pread`, a rollback's
fill with no allocation -- is in `StreamIO` (the top-level README's 1.0.3).
The engine's:

- **A pair that cannot be mapped is no reader** (`reader_open`): a thread's
  private pair is opened once, both or neither, before a shared hold is
  granted (`reader_eligible` asks it last), and a thread whose pair was
  refused -- `is_open` false, or the allocation itself refused -- reads
  through the canonical pair under the exclusive guard from then on, what
  `ZIGURATIP_PARALLEL_READS=0` makes of every thread, saying so under
  `MVCCS_DEBUG=warn`. `hex_in` and `data_in` refuse a private read on a
  thread with no pair aloud. `reader_ensure` is the check alone, which its
  callers hold inline: as one function with the `try` and its landing pad
  it saved six registers at every row a shared read took, 22 instructions a
  row where 1.0.2's check took next to none.
- **A fresh page's room is made in both files before a byte of it is
  written** (`allocate_new_page`, `binarystream::make_room`): it is the one
  write that grows the files, and a refusal returns -1 before anything names
  the page. `allocate` then gives the free-list and page-list mutexes back
  and throws, naming the limit: `the store's files could not grow: the
  address space for their mapping was refused, under an address-space limit
  of N MB (ulimit -v)`.

**What 1.0.3 left**: the page-list and free-list mutexes were taken with no
guard, so a throw between a lock and its unlock left them held, and
`cursor_walk` took two `calloc`s under the page list's lock unasked (a
refused 16 bytes was a SIGSEGV under `run_assert_clause`). The first cut of
1.0.3 caught `bad_alloc` at a commit and hung at the next rollback. 1.0.4
does both, below.

## A refused allocation, under the engine's locks or not (1.0.4)

cocolog's sweep (its test/refuse.c, placed before glibc's allocator) refuses
each request a write makes in turn: once, then two, three and four times in
a row, then every one from it to the stretch's end. One fixture is a green
task's two writes on a thread that commits each where it is made, the other
a host's assert that commits at its end. On 1.0.3, of the 93 requests of the
first refused once each, 16 hung, 14 aborted and 6 were a SIGSEGV. Of the 80
of the second, 24 hung and 6 were a SIGSEGV. On 1.0.4 all 865 runs of the
sweep end with an answer, an error said or a host out of memory, and a
second process reads every store back. Each rule below was taken out of a
build of its own over the rest, and cocolog's test/store-lock.pl run on it
(`refused_read`'s `rr_any`, `rr_cursor` and `rr_hint`):

- **Every lock a throw can cross is a `MutexGuard`**, taken by its
  constructor and given back by its destructor however the scope leaves.
  It is the sequences' guard, moved to the top of the file, and now used by
  `intern_key`, `allocate`, `free_pointer`, `drop_key_pages`, the walks'
  snapshots, `key_records`, the tail cache's put, and the log index's
  registry and runs. Through 1.0.3 the rest were a bare lock with an unlock
  before each return. A `new` refused under the page list's and the free
  list's locks left both held, and the rollback the catcher ran next took
  the page list's again and waited for ever on itself. The server's
  connection teardown is such a rollback. With `allocate`'s two holds alone
  made bare for a throw, 84 runs of the sweep at one, two and three in a
  row hung.
- **The walks ask their callocs**: `cursor_walk`'s and `dead_pointers`'
  page snapshots, and the walked set's growth, throw std::bad_alloc where
  they wrote through the null that a refused 16 bytes gave them.
  `cursor_walk`'s unasked again, 40 of the sweep's runs ended by a SIGSEGV.
- **A walk's count comes down however the walk leaves** (`CursorCount`).
  Through 1.0.3 a throw out of a walk kept the thread's count, and sixteen
  such throws left every walk after them refused, `maximum cursor count`,
  with memory to spare: kept again, a REPL whose walks were refused their
  memory refused its next query's commit so, and the row it wrote was lost.
  The repeatable-read retry hands its count back before it walks again, as
  it always has.
- **A freed span there is no memory to list is left out of the free list**
  (`free_list_insert` answers without throwing): the list is a cache over
  the hexmap, in which the span is already free, and the next open lists it
  again; until then it is a leak of a few chunks. A fresh page's tail is
  such a span, and a write whose tail entry is refused is made: thrown
  again, 24 runs of the sweep at one and two in a row refused the write
  instead. `FREE_HASHKEY` is interned at the open, so a page's return to
  `__FREE__` interns nothing, and a rollback's frees finish whatever memory
  says.
- **Nothing throws after a commit's intention**. `log_after_sync` lists this
  store's log indexes under a try, and a list there is no memory for frees
  nothing now: the doomed runs wait for the next sync. The frees it does
  make, of a merged log's records, are the frees above, which allocate
  nothing. With the list unguarded, a commit was refused and rolled back
  after its intention was on disk: a green task's second write to a
  predicate, whose commit makes the list's only request of 8 bytes and its
  only one of 16. cocolog's writes free no merged log's records (72 commits
  of a predicate asked for no free-list entry). What a commit may still
  refuse is the index entries it maps first (`idx_pending_apply`), before
  its intention, and a rollback undoes them as any staged row. cocolog's
  embedded store catches that refusal, rolls back and says so.
- **A tail hint there is no memory for is no hint**: the next append reads
  the tree, as it does for a key the cache never saw. Thrown again, a
  refusal of either of the hint's two growths refused the write it was the
  hint of, or that write's commit.

**What is not done**: a fresh page's entry is still made after the page is
in the files, and a refusal there throws (both locks given back) over a page
no list names until the next open lists it -- a leak of a page. Making it
and the tail's entry before anything changed was tried and taken out: the
tail's entry refused then refused the write, which the engine without it
makes (the 24 runs above). A B-tree map that a refusal stops part way
through is rolled back as any staged row is; the sweep holds that for the
indexes cocolog's writes reach, and nothing holds it for a split of a root.
The sweep's fixtures reach no log merge.

## Hard debugging, without changing a line

Cicili ships four logging macros — `info!`, `warn!`, `debug!`, `syslog!` —
that a **transpiler flag** decides the fate of: at the default level each one
expands to nothing at all, so the code below costs a shipped build exactly
zero and a `grep` of `engine.cpp` finds none of it. Turn them on when a
question needs them:

```bash
sh MVCCS-cicili/build.sh                       # nothing; 0 trace sites emitted
MVCCS_DEBUG=info  sh MVCCS-cicili/build.sh     # 6 lines over one schema_test run
MVCCS_DEBUG=warn  sh MVCCS-cicili/build.sh     # 11 over the same run
MVCCS_DEBUG=debug sh MVCCS-cicili/build.sh     # 505, of which 369 are the guard
```

| level | what it answers | what it prints |
|---|---|---|
| `info` | *what did this store do?* | every open with its page count and hexmap coverage, every commit with its transaction and stamp |
| `warn` | *what was unusual?* | a torn record salvaged, a keyless page refreed, a commit that had to WAIT for the wall clock, the pages a short hexmap cost, and any streams guard **waited for or held over a millisecond** |
| `debug` | *which thread, in what order?* | every read with the stream and the guard it used, every cursor callback window and its eligibility decision, every synthesised clock value, and **every guard acquisition with its mode, its wait and its hold** |

Everything goes to **stderr**, never stdout — a consumer's answers live there
(an interpreter embedding the engine prints its own on stdout, and scripts
parse it) — and every line
carries the low sixteen bits of its thread, which is what makes eight threads
tellable apart in a file of ten thousand lines.

**The points were chosen by two bugs that took days without them.** #32 was a
commit stamp in the future; at `debug` it is one line per call:

```
mvccs[t5c40] clock synth 1789680767950128, ahead by 1 us
```

and #33 was a read holding nothing inside a cursor's callback window, which
is the pair of lines that sit next to each other:

```
mvccs[t0a10] cursor window: release=1 flip=0
mvccs[t0a10] read 8240  held=0 shared=0 window=0 eligible=0
```

— the guard released, no redirect to a private stream, and then a read on the
stream every other thread is seeking. Eleven comments and four days of
patched builds the first time; two lines the next.

**And the tenth point was asked for by a third** — ZiguratIP#37, which
measured that 99.9 % of a `begin_transaction` is spent *acquiring* the one
streams guard and 0.1 % doing the writes under it, and had to patch a working
copy to learn it. The guard now times itself:

```
mvccs[t1a04] guard taken exclusive waited 84 us
mvccs[t1a04] guard held 14 us
mvccs[t5c40] guard exclusive WAITED 13549 us
mvccs[t5c40] guard HELD 259262 us
```

The lower-case pair is `debug`, one per acquisition, and the SHOUTED pair is
`warn`, which carries only what crossed a millisecond. From one
`contention_test` run at `debug` — 36 444 exclusive acquisitions, 82 952
shared, 20 222 nested no-ops:

| | median | p90 | p99 | max |
|---|---|---|---|---|
| wait, exclusive | 84 µs | 1 438 µs | 4 866 µs | 13 549 µs |
| wait, shared | 0 µs | 170 µs | 1 576 µs | 8 821 µs |
| held | 14 µs | 124 µs | 1 698 µs | 259 262 µs |

**Read that table knowing what produced it.** At `debug` the point writes two
lines per acquisition — 119 396 of them in that run — so those figures belong
to a build busy writing to stderr, not to the build that ships. The shape is
the finding; the absolute numbers are inflated. `warn` showed 7 386 waits and
2 893 holds over a millisecond in the same suite, at two orders of magnitude
fewer lines, and is what to ask when the numbers themselves matter.

## TRUNCATE beside other sessions (1.0.5)

A `TRUNCATE` frees a table's dead rows and rebuilds its indexes, because the
table is then at its smallest. Through 1.0.4 it did so in steps, with the
streams guard given back between them, and the rebuilt entries were the
truncating transaction's own writes. Alone on the store that was right. Beside
anybody else it was wrong six ways, each reproduced on 1.0.4 first:

| | what happened |
|---|---|
| a reader beside it | every read through an index found nothing until the truncating transaction committed (346 of 356 beside one `cocolog vacuum`) |
| rolled back, or its client gone | every index of the table was empty, for good |
| a row another transaction had inserted and not committed | in none of the indexes, once it was |
| a row another transaction was deleting | still answered by the tree indexes, after the delete's commit |
| a cursor part way through an index | threw `hexmap ends inside the chunk`, or ended early and said nothing |
| a row that died after another session's snapshot or statement began | taken from under it |

`mvccs-lib.cicili`, "TRUNCATE BESIDE OTHER SESSIONS", has the design; in short:

* **One hold of the exclusive guard**, so everybody else meets the table as it
  was or as it is, and waits in between.
* **The rows are read by their records**, not by what the truncating
  transaction may see. A settled row's entry is settled too, born when its row
  was. A row in some transaction's hands has an entry THE ROW JUDGES (the
  offline-lock bits of the entry's control, which nothing else sets), right
  whichever way that transaction ends.
* **Each index is built beside itself** on fresh pages, whole and bottom up from
  its sorted keys, and moved over with one write. The pages it left wait until
  no cursor that began before the move is open (`doomed_release`), and the dead
  rows are freed last.
* **Who is reading is listed** (`OpenRead`): statements, `SNAPSHOT`
  transactions, and writers asleep over a lock. A version that died after the
  earliest of them began is kept.
* **Nothing of it is staged**, so a rollback undoes none of it, and a refusal of
  memory on the way gives back what was built.

It is also faster, because everybody waits for it: 100 000 rows with four
indexes take 0.25-0.39 s, where they took 1.08-1.49, and 100 000 dead rows side
by side 0.05 s, where they took 3.7. Neighbours go back as one span: freed a row
at a time, each is written into the free run beside it, which has to be walked
to be found, and a page of dead rows costs the square of its rows. The time
grows with the table: 400 000 rows, half of them dead, take 1.6 s.

`vacuum-check.cpp` holds it, 135 checks on each of three stores (mapped, file,
every index a tree) and a hundred kills. Twenty-three of its rules were taken
out one at a time, and the test goes red without twenty-one of them. The other
two are kept on other grounds. The guard goes back only to sleep (`lock_settled` now) because
four writers' updates cost 26 % more when it does not; an unmap's remembered
place is asked whether its index moved (`tl_unmap_marks`) by reasoning alone,
the coincidence that would show it being the allocator's to make.

### What the work on it turned up in 1.0.4, and what became of it

Fixed, each with a section of `vacuum-check.cpp`:

* **An `UPDATE` whose row was deleted while it waited for it** left the chunk of
  its new version behind, its data chunks marked and its control chunks not.
  Every walk of the page took that for a control block and swallowed the next
  record: the next row put there was in no scan (10 rounds of 10), and the next
  `TRUNCATE`, whose rebuild is such a walk, took it out of every index. A writer
  now has the row before it makes anything for it (`row_take` now), and a walk
  steps over a chunk that begins no record, so a store such an update damaged
  reads whole again.
* **A scan at `SNAPSHOT`** went back from a row's newest version along
  `reference_address`. It threw once a row had been updated, vacuumed and then
  deleted; and it met a row twice beside an update that was rolled back, or one
  committed while the scan was part way. Each version is now judged by its own
  lifetime (`snapshot_sees`).
* **At `REPEATABLE READ` and `SERIALIZABLE` a read takes locks**, and the look
  for a duplicate `UNIQUE` key reads. It slept over somebody else's lock from
  inside the tree's descent, and then wrote the node it had in hand over what
  others had made of it. The look was made first, from the root, until it was made
  without a sleep; since 1.0.9 it begins again at the root after one, at every
  level (`bt_unique_map`).
* **A log index refused memory.** A run whose head was on the disk and which
  there was no memory to list was kept by the next open beside whatever had
  replaced it, and answered rows by keys they never had. A merge refused in the
  middle went on without the entry it had in hand, and left the index short of
  rows (or the process crashed). Both are given up instead.
* A commit whose transaction had updated many rows freed the records of its
  small runs in an order that made every free search a long list: 1 054 us a row
  at 8 000 rows, 107 now.

Two sessions that update one row forked it, which was here: 1.0.9, below.

A range read through a tree beside a writer that splits the node it stands in was
listed here as not fixed, and so was what a kill in the middle of a write leaves.
Both are since: 1.0.11 and 1.0.6, below.

## A writer killed in the middle of a write (1.0.6)

`kill -9`, the kernel's own kill when memory is gone: a process may end between
any two of its writes. In a mapped store every write made before it is in the
files and none after. What the next process then opened was wrong now and then
-- 25 stores of 1 500 killed at random moments on 1.0.4 and 26 of 1 500 on 1.0.5,
an index off its table by a row or by a hundred -- and no vacuum was to blame.

Random moments hit such a write once in a hundred kills and do not say which it
was. `kill-check.cpp` puts a buffer of its own in front of the engine's two
files, which counts the writes and ends the process at the N-th, and runs one
transaction so for every N it has. The next process must find the table as it
was before the transaction or as it is after, and every index holding exactly
its rows, still after another writer and a vacuum:

| one transaction | writes, 1.0.5 | of them wrong | writes, 1.0.6 | wrong |
|---|---|---|---|---|
| 4 rows deleted | 304 | 112 | 105 | 0 |
| 6 inserted | 2 115 | 502 | 1 016 | 0 |
| 4 updated | 1 240 | 172 | 587 | 0 |
| some of each | 1 623 | 218 | 762 | 0 |
| some of each, rolled back | 1 259 | 100 | 591 | 0 |
| 2 inserted, a page made for them | 561 | 37 | 280 | 0 |
| a store's first `TRUNCATE` | 6 421 | 1 | 3 366 | 0 |

It is 0 as well with half of the last write made, with every index a tree
(`MVCCS_LOG_INDEX=0`), and with the process that opens the store killed at any
write of its own, and then opened by a third.

Seven things changed, and `mvccs-lib.cicili` has each at its place:

* **A control settles in the order the open can mend** (`dump_control`). The open
  asks one thing of a record: whether its first hexmap byte still carries a lock,
  which makes it some transaction's unfinished work. The three bytes went first,
  the lock before the state, and the six fields after them, nine writes in all. A
  cut after the first left a row as it was before a transaction whose other rows
  were there. Now its birth and its death are written, then the state it settles
  to, and the lock goes last.
* **A new record's control is written after everything behind it**
  (`record_begin`): payload, fields, the marks of its data chunks, and then the
  three bytes in one write. Cut before that one its chunks are nobody's, and the
  open frees them. It stood first, over chunks still marked free, and the open's
  walk took the rest of the page for the record and left it as it was, staged
  rows and all.
* **A page is written before its slice of the hexmap** (`allocate_page`). At the
  first page made after a sync a cut between the two left a hexmap longer than its
  data file, which is what a store cut short looks like; cocolog refused to open
  it.
* **What is free side by side is one span at the open** (`open_span_free`). 1.0.5
  frees the data chunks no record owns, and listed them as a span beside the
  free one next to them. A record freed there later was joined to both and
  listed as one, while the second stayed in the list, to be handed out again
  under whatever had it by then.
* **A death with no time is a death** (`alive_at`). It was read as alive.
* **A commit waits for the clock before it takes its stamp**, and not after its
  rows are written (`commit_transaction`), so nothing in the files carries a time
  that has not come (but where the machine's clock was set back: 1.2.1). A commit killed in that wait was one the next process did not
  see for some milliseconds: a reader was told nothing false, but a writer that
  began in that moment superseded rows that were already dead and left both new
  versions alive. 30 killed writers of 150 left such a commit, and none of 600
  since. The stamps of index nodes and keys, which nobody judges by their time,
  no longer come from the version clock at all, so there is less to wait for.
* **An index cut in the middle is built again** ("A WRITER CUT IN THE MIDDLE OF A
  TREE"). A key put in a tree is several records written in place, and no order of
  the writes makes them one. So nothing is paid for it while the store is written.
  A tree is only written while the rows it is for stand staged, before their
  transaction records its intention, so a staged row with no intention behind it
  tells the open that a writer was cut and in which table. The tables' owner
  builds the indexes of those from their rows, as a `TRUNCATE` does. It is said on
  the disk too, in the cut transaction's record, until that is done: an open
  killed first leaves the next one the same news.

**What a consumer owes the last one.** `memory_open` knows no table. One that knows
its tables asks `memory_cut(m)` once it has attached the last of their indexes (an
index joins its table's list as it is attached, and is passed by before), calls
`<TABLE>_mend(m)` (`deftable`) or `rebuild_indexes` where `table_cut(m, key)` says
so, and then `memory_mended(m)`; cocolog's embedded store does. The compiled
objects say they are there as they are loaded (`engine_register_table`), and the
server calls `tables_mend(m)`, which does all of it. A consumer that does none of
it reads what a cut tree says, as before, and every later open goes on saying it.

**What it did not cover** was a machine that stops, and not only a process: its files
keep whatever pages the kernel had written, in any order, between two syncs. Since
1.1.0 a journal leaves of a stopped machine what a killed process leaves, and this
section mends it ("A machine that stops", below).

### A delete of many rows that now and then took a hundred times as long

Found while the new order's cost was measured, in 1.0.5 and long before it:
one or two processes in a hundred spent 15 seconds of CPU on a delete of 20 003
rows that takes 0.2 s in every other. The rows of one key are deleted in
the order its entries are chained, and each delete goes on from where the last
one ended, a place the engine kept in a table of its own under six bits of the
index's address (`tl_unmap_marks`). The lower trees of a composite index are
structs on the stack, which stands somewhere else in every process, so now and
then such a tree shared its place with a sequence's index, lost it at every
fourth row, and the next delete walked the whole chain again.

Each tree has a place of its own now, given out in the order a thread comes to
them. A tree is told by its root as well as its address, because the lower trees
of one composite index stand at the same address by turns: rows of two keys
deleted alternately each sent the next one down the other's chain, 29 070 reads
a row where 15 do. `ageing-test.cpp` counts the reads, with the sequence's index
at each of the 64 places and with two keys by turns.

### What holds it

`kill-check.cpp` holds the kills, in about a minute; `kill_check cut KIND` says of
each wrong cut where the writer stood. Twelve of the rules were taken out one at
a time, and the test is red without nine of them. Two more cover a moment another
rule covers too (the birth and death written before the state, and a death with
no time; a control written last, and a control with nothing behind it freed at
the open), and it is red without both of either pair. One it does not hold: a
staged row's payload before its control, which a rollback never reads. It is the
same function as an index node's, where it matters, and costs nothing.

## An index's struct comes and goes (1.0.8)

A compiled table's indexes are statics of its object, and a server set to
`LIBRARY/CACHE_MODE: NONE` closes objects. Through 1.0.7 it closed one as soon as
a call of it had returned. The engine kept three things past that moment under
the struct's ADDRESS, and the first commit after an insert ended the server:

* **The transaction's queued entries** (`IdxPending`), mapped at its commit.
  The server keeps what a transaction called open until the commit or the
  rollback now (`LibraryPool::release`), and asks `engine_transaction_holds()`
  after each call: a call that left nothing staged and nothing queued is done
  with its object there and then.
* **A log index's directory of runs** (`log_registry`), for as long as the process
  lives. This one did not crash: the object opened next often stands where the
  last one did, and its index was handed the other table's runs. In
  `log_check objects`, which gives two tables' structs one address by turns, a
  plain index answered 776 of 1 416 rows on 1.0.7, and the other 0 of 1 776. A
  directory is found by its store and the index's key.
* **An index being rebuilt by a `TRUNCATE`** (`IdxSwap`), the same.

A model in the server's `ModelPool` is the fourth such thing, outside the engine:
its destructor and its virtual calls are code of the object that made it. The
pool holds that object open.

### What it was hiding: a table's first callers

With `NONE` alive, every first use of a table came again and again, and three
faults of a table's FIRST use showed that `GLOBAL` has once in a server's life:

* **An insert and a read by an index, both first, stood the server still for
  good.** A table's indexes are attached by its first caller, once, under the
  lock C++ gives a function's static. A read attached them and then took the
  streams guard; a write took the guard and attached them inside it, from the
  row's `map`. Each held what the other wanted, and with the guard held nobody
  else moved again. Eight first callers at one moment did it to 19 servers of 19.
  `engine-compat.hpp` attaches before the engine is entered -- it is compiled into
  the objects, so they are compiled again with this release.
* **An index the store had never met got its catalogue row with no guard at
  all** (`bt_select_record`): the canonical streams, written beside whoever was
  using them. One new store in three hundred came out wrong, in any mode -- `the
  chunk is not an allocated record -- a torn link`, `hexmap ends inside the page`,
  a `unique key` that nobody had used twice. The row is looked for and written in
  one hold, as a sequence's now is. `log_check attach` has four threads attach
  new indexes beside two writers: 1.0.7 fails it every time.
* **`GLOBAL`'s table of open objects had no lock** (`Library/librarypool.cpp`), and
  every worker writes it at an object's first call. `Test LibraryPool` ended
  four runs of five in a segmentation fault, and the fifth went round for ever.

`Test/run-cache-e2e.sh` asks the same work of a server in each mode, the crowd of
first callers included, and compiles a procedure again beneath it.

## Two sessions and one row (1.0.9)

The second to write a row waits for the first. Through 1.0.8 the wait ended with
the version it had begun with, whose time was over by then (`check_lock` said only
that nobody had it), and the second new version was made from that one: two live
versions of one row, for every reader from then on. Or, as the two levels fell, the
second write was dropped and nothing said.

**A row has one live version, and a version is made from that one alone.** That is
`row_take`, and the rest follows:

* **At `READ UNCOMMITTED` and `READ COMMITTED` the write is made again on the newest
  version.** `row_take` throws `RowMoved`, before anything is staged; the cursor
  that handed the row out (`cursor_call`) hands out the newest and calls again. An
  `UPDATE` compiles to such a callback, and it asks its whole `WHERE` of what it is
  handed, so nothing in the compiler had to change. A caller who writes outside a
  callback gets the exception.
* **At the other three it is refused** (`RowChanged`, code 9391), and so is a write
  to a version another's update made since the transaction's first statement
  (`first_time`), or its snapshot.
* **The road to the newest version is the successor's stamp**, which a row updated
  twice in one transaction did not have (`stamp_successor`).
* **An entry is unmapped whether the statement sees it or not.** The newest
  version's are younger than the statement; missed, they stayed alive over a dead
  row, for a `UNIQUE` key to be refused by (`bt_unmap_vcb`).
* **The two levels that lock take the ROW, when it is handed out** (`row_current`).
  They used to stamp what the walk stood on while it judged it: the index's entry
  and not the row, or a version that was over by the time the wait was. A row
  changed underneath made the walk begin again, its callback called a second time
  with every row before it.
* **Whether a `UNIQUE` key is taken is asked of the store as it stands**, at every
  level, and another's insert is waited for (`KeyBusy`, `bt_unique_map`).
* **A write that throws leaves nothing** (`WriteScope`): the row was staged before
  its indexes could refuse it, and stayed.
* **Two that wait for each other**: the one that closes the circle is told
  (`transaction_waits`). With a key waited for at every level the circles were
  there to be met.
* **A queue passes by what is taken** (`engine_skip_held`, SQL's `SKIP LOCKED`): said
  1, this thread's statements see no row another transaction has a write staged on,
  until 0 or the transaction's end. Asked of the row's own control, in the one place
  all three walks hand a row out (`cursor_hand`). A worker that waited for the first
  idle job, which every other worker was waiting for too, made a queue of eight
  workers the queue of one. doc/concurrency.md has the claim.

Two faults beside it, both from one place. A connection's transactions begin with
the first row a statement stages, and that beginning was a `begin`, which sets the
thread's transaction back to the defaults -- in the middle of the statement. **The
level a procedure had asked for was gone** after its first row, so a claim at
`SERIALIZABLE` was made at `READ COMMITTED`. And **the statement lost the mark it
knows its own rows by**: an `UPDATE` of a whole table met its new versions and
updated them again. `n = n + 1` over two rows came to 13 088, and the statement
after it never ended. A stage opens the transaction and changes nothing else now
(`stage_needs_transaction`).

`update-check.cpp` holds it: 1 500 cases of two writers -- every pair of levels, an
update, a delete and a move against an update and a delete, by a scan and four kinds
of index, committed and rolled back -- of which 1.0.8 had 446 wrong; what was read
and written later; chains; counters under a crowd and a vacuum; twin keys; refusals;
circles; a queue. It went red with each of twenty-six rules taken out.
`Test/run-update-e2e.sh` asks the same of a server. What it costs: nothing that could
be told from noise, of inserts, lookups, scans, updates and deletes.

What it does not do: join the twins an older release left in a store. That is 1.2.0's,
below.

## A walk, and the split under it (1.0.11)

A cursor gives the store back around each row's callback, or its writer could never
write. In that moment a node of the tree may split, by another session or by the
callback itself. A split keeps every key and links it anew: the upper half goes to a
node of its own. A walk that stood in the lower half then found nothing to its right,
took the node for finished and went on above it, past the whole upper half. Nothing
was refused and nothing said. It needed no second session: of
`UPDATE t SET id = id + 1000 WHERE id >= 200`, over 41 rows, 34 were written, at every
isolation level.

It was the range cursors (`<`, `<=`, `>`, `>=`, `!=`, a walk of the whole index) on an
index kept as a tree: a `UNIQUE` one, a composite, any under `MVCCS_LOG_INDEX=0`.

* **The store counts what takes a key from its node, or an index from its place**
  (`tree_shapes`): a split, a key taken out, a `TRUNCATE`'s move, a drop. A walk asks
  after each key whether that moved, and if it did goes down from the root again, for
  the keys above the last one it handed out. Keys are in order and each is there once,
  so no row comes twice and none is passed by; and it ends, because it hands a key out
  every time. All six ranges are one walk over a span now (`bt_span_walk`).
* **A composite's lower tree begins where its parent key says, asked at every descent**
  (`bt_root`). The handle a cursor hands out was made before its callback ran, or before
  the walk's own queued entries were mapped, and either could have given that tree a new
  root. Half the rows of a key could be missing with one session and no split under any
  walk.
* **A walk of one key's entries goes on after the last it handed out** when entries went
  back to the allocator meanwhile (`chain_frees`, `bt_chain_after`): the link it held
  could be another key's record by then.
* **A dropped index loses its root in the same hold as its pages**, so a walk that took
  the store between the two does not go down into what is no node.

A walk that is no longer cut short needs something else to end it. **A statement is not
shown the rows it inserts itself, at any level** (`own_insert`): `READ COMMITTED` and the
two that lock knew that already, `READ UNCOMMITTED` and `SNAPSHOT` did not, and a loop
that inserts above where it stands would have run for ever. A `COMMIT` inside such a loop
begins another transaction and changes nothing in this, but for `READ UNCOMMITTED`, which
is shown what is committed and what is not, and so its own rows once it has committed
them.

And one fault found beside it, in 1.0.9's own work. A row names its old version for good,
and `TRUNCATE` gives that version's place to another row. **A `REPEATABLE READ` of the
first row alone, committed, then marked it as what the other row had become**; an `UPDATE`
that met the other row's old version followed the mark to the wrong row and wrote nothing.
A successor is born in the commit its predecessor died in, and that is asked before the
mark is made (`succeeds`).

And another, in the way of its own check. **Where `SERIALIZABLE` is the configured level
a transaction that was over took the turn again at once** (`transaction_reset`), for
whatever came next. A client that had committed and stayed connected, or had connected
and said nothing, had it, and every other one waited ten seconds and was refused; the
thread it had been served by kept it when it had gone. A turn is taken by a transaction's
first statement or first row now, without the store in its hands (`turn_needed`), and
given back with the transaction (`turn_give`). `update-check.cpp` section 12 and
`Test/run-update-e2e.sh`, which asks a server so configured.

`range-check.cpp` holds it: 68 checks -- the walk's own inserts and another session's
under each of three indexes, an `UPDATE` that moves its key, loops that insert, a
`TRUNCATE` or a drop in a walk's window, and writers at random -- of which 1.0.10 had 28
wrong. It went red with each of thirteen rules taken out. What it costs: nothing that
could be told from noise, of a whole walk, a range, a composite's and a lookup.

Three things to know. A statement made from inside another's callback has the outer
one's mark, so it is not shown what that loop inserted. A handle to a composite's lower tree
that a `TRUNCATE` moved under stays in the old tree, which is kept whole until the
statement is over. And `READ UNCOMMITTED` is as above.

## A bound is the column's (1.0.12)

What the compiler writes hands a cursor the value as the statement wrote it, and
`engine-compat.hpp` folded it as its own type: `5` as an integer among keys that are
folds of doubles, `0.1` as a double among a `Float`'s. `BTreeIndex::key` makes it the
column's first, by the road the comparison itself takes. Two kinds of key say less than
their column does, and a range over them is wider than what was asked, which is allowed,
because the row is asked the whole `WHERE` again: two `Real`s can be one double, so the
bound's own key is in every range; and a `ULong`'s key is its signed twin, whose order
breaks at 2^63, so `bt_cursor_unsigned` walks two ranges, as one statement, or an
`UPDATE` that moves its key would meet in the second what it made in the first.
`Test/run-where-e2e.sh` asks 374 questions by keys and without.

## A machine that stops (1.1.0)

Its power gone, its kernel dead. The store's two files were mapped shared, so between
two syncs the kernel wrote any page of them, in any order, and a stop left each block of
4 KB as it was at some moment since the last sync: half a commit, a row there by one file
and not by the other, an index in pieces with no staged row to tell of it. No order of
syncs in a commit cures that, since the kernel does not wait for one to write.

**So the kernel is given nothing to write.** `StreamIO/storejournal.hpp` maps the two
files privately, one image of each for the process, and keeps which lines of 64 bytes the
engine changed. A commit's sync gathers them into one GROUP with a sum over all of it,
appends it to a journal beside the store and syncs that one file. When 64 MB have
gathered, and at a clean close, the files are written from the image and synced, and the
journal begins again under a new salt: a checkpoint. The open writes every whole group
into the files again. What a stop leaves is then the image as it was at the last group,
between two of the engine's writes: exactly what a kill leaves, which 1.0.6 mends.

| | mapped shared | with the journal |
|---|---|---|
| syncs in a commit | 6 | 1 |
| commits of one row a second, one session | 382 | 869 |
| rows a second, 5 000 to a commit | 67 938 | 73 671 |

(one disk, whose sync is quick: 0.05 to 1 ms.) The engine asks its streams whether they
keep the order of what is written (`keeps_order`); where they do, only the commit itself
is a sync (`sync_disk`), and what was one for the order's sake is none (`sync_order`).
A process's first commit has three more: the two files, which may be a copy that was made
a moment ago, and the mark.

* **A commit the disk refuses is refused, and stays so.** `sync_disk` answers, and the
  commit asks: a full disk or a sync that failed takes the intention back and throws `the
  commit could not be put on the disk (...): roll back`. Through 1.0.12 nobody asked, and
  the client was told it was kept. What the disk took of it is cut off the journal at
  once, so that neither a kill nor a close brings it back. A machine that stops before the
  next commit may still have it: the disk said that it did not, and it did.
* **A number that was drawn is not drawn again** by the server after it, once the
  transaction that drew it has ended, though it wrote no row or was rolled back: the commit
  or the rollback puts it in the journal (`seq_write`, `drawn_sync`). A server killed before
  that takes the number with it. (Through 1.0.12 the kernel had it at once.)
* **The byte-order mark says `JOURNAL`** from before the first group until the journal is
  empty, each on the disk before what follows. A release before this one refuses the store
  while it says so ("neither this machine's nor its reverse"), where it would have opened
  it as it was at the last checkpoint and written. A clean close puts the mark back. The
  server is ended by a signal and closes nothing, so after 1.1.0 has run, go back to an
  older one through `/MEMORY/JOURNAL: FALSE` once.
* **And it tells whose a journal is.** Files whose mark is the machine's beside a journal
  that holds commits are not that journal's -- a backup's, put back over them -- and files
  whose mark says `JOURNAL` without one have lost the last commits. Each is refused, and so
  is a store one of whose files is gone; the message says what to do. (A backup of a store
  that was killed has the mark too: 1.2.1 tells it by a sum.) The three files, the mark and
  `pagesize` are one store: copy `data/` whole, with the server stopped.
* **A journal the disk cannot read is not one that ends there**: the open is refused with
  the disk's error, nothing of it written into the files.
* **A second server on one home is refused**, by name: the journal is locked.
* The memory an image holds is what was written since the last checkpoint; what is only
  read is the page cache's, as before. Where there is none for it -- a kernel that counts
  every page that may be written (`vm.overcommit_memory` 2), `ulimit -d` -- the store is
  opened without a journal, as 1.0.12 had it, and a line on stderr says so.
* A process that closes a store and opens it, or another, reads what it opened: a thread's
  own readers are of one open (`tl_rd_of`). They were of the first store they met.
* `ZIGURATIP_JOURNAL=0` or `/MEMORY/JOURNAL: FALSE` maps the files shared as before, once
  what a journal still holds is in them. `ZIGURATIP_JOURNAL_LIMIT` is the 64 MB, in bytes.

Objects compiled for 1.0.12 run with it as they are: `binarystream`'s two new virtual
functions come after all the others.

**What it does not cover.** A disk that says it has synced when it has not. A block the
disk itself loses. `/MEMORY/STORE_IO: FILE`. On macOS the sync is a barrier, which keeps
the order and may lose the last commits: the store is whole, as it was moments before.

`journal-check.cpp` holds it. It stands in front of `pwrite`, `ftruncate` and the syncs,
runs some hundred transactions over four indexes once, and then makes up what the disk
could hold for a stop at EVERY call there was, by the dice: sectors and pages of what was
not synced, the end before the beginning, a sector of the journal spoilt, a length that
came and a length that did not. One in four is stopped again while it opens; one in eight
is a process killed there, whose machine stops as the next one opens; and where the mark
is the machine's, an older release opens one in three and writes. One run is over a store
that was just copied there, and one over a disk that refuses a call in nine. Of some 6 500
such disks none may be anything but the last commit that returned, or the one under way.
Then a disk that refuses each call of a commit, and one that cannot read. Taking any one
rule out turns it red (of a third of those stops):

| taken out | wrong |
|---|---|
| the journal's sync | 1 672 of 5 364 |
| the files' sync before the next epoch | 779 of 1 940 |
| the next epoch's header synced before its first group | 4 of 2 770 |
| the same after a checkpoint that could not begin its epoch | 1 of 1 342, all of a refusing disk's |
| the epoch's salt | 29 of 2 077 |
| the group's sum | 36 of 2 077 |
| a group on a block of its own | 3 of 2 276 |
| a checkpoint's group before the blocks it writes | 51 of 1 449 |
| the replayed files' sync before the journal is emptied | 13 of 2 170 |
| the files before the journal at a close | 30 of 2 164 |
| the journal's sync before it is poured into the files | 7 of 2 137 |
| the files' sync before a process's first group | 35 of 64 over a copied store |
| the emptied journal's sync before the mark is the machine's | 4 of 2 242 |
| the mark's sync | 601 of 2 011 |
| the mark before the first group | 7 of 2 141 |
| a refused group taken out | 279 of 422 of a refusing disk's |
| the same where it cannot be cut off | 4 of 24 refusals |

## Rows an older release doubled (1.2.0)

Through 1.0.8 two sessions that updated one row at once could each make a new version of
the one they had read, both live from then on; and two could insert one `UNIQUE` key.
1.0.9 makes neither, and left those that there were. A `TRUNCATE` reads every record of
its table, so it is the one to say so (`engine_truncate_found`), and, asked, to settle
them (`engine_settle_forks`).

* **A fork is sure where the old version still stands.** Every version names the one it
  was made from. Live rows whose roads back meet at one superseded version are versions of
  one row, whatever their columns say. The address alone proves nothing: a freed version's
  place is given to the next row, and in a sound store hundreds of live rows name an
  address that some stranger has now. But who names a version that was freed was born
  before its place was given away, and so before the stranger (`fork_child`).
* **The proof is kept.** The version where the roads meet is freed by no `TRUNCATE` while
  two of its rows live, and each is made to name it directly, so that the versions between
  can go -- but not where somebody may still read one of them.
* **Nothing is ended but on a word**, said by the transaction for its own `TRUNCATE`s and
  gone with it. Then the version committed last is kept, which is what the row would be had
  the second session waited, and the others are deleted as that transaction's `DELETE`
  would: a rollback brings them back. (Nobody but the engine sees them go: a consumer that
  ships what it writes to another store ships none of it.) A fork of which another transaction has a version in hand is left for
  the next time.
* **Rows that share a `UNIQUE` key are only counted**, and by which index. Most are two
  rows and not one: both sessions meant theirs.

`truncate_table` settles nothing, as before, for objects compiled earlier; `truncate_forks`
is handed what deletes a row as well. `fork-check.cpp` works on copies of a store that
1.0.8 wrote (`golden/README`): five rows in eleven versions, one more beside keys had
twice, chains of updates, a truncate or many before the word, a rollback after it, a
version in another session's hands, a snapshot that reads one of the versions between; and
over sound tables, updated and truncated by four sessions, it finds none. On a server:
eight clients of 1.0.8 that added 1 to six rows 320 times left 916 428 live versions of
them, since an update of a doubled row doubles both. This server's `TRUNCATE` says so, and
asked, leaves the six.

## What a review of the two found (1.2.1)

1.1.0 and 1.2.0 were read again by somebody who had not written them, with the question what
a disk, a clock, a second session or a caller could do that their checks do not make up. Each
of these was made to happen by the check that holds it now, before it was cured.

**A sync that is refused is not asked again as it stands.** Linux marks the pages of a
refused `fsync` clean: they are in the kernel's memory and not on the disk, and the next
sync of the file says yes. The journal believed that yes three times.

* *The files.* A checkpoint whose sync of `data` was refused tried again at the next one,
  was told yes and began the journal over: the only copy of those commits. A file whose sync
  was refused is written over itself, whole, before it is asked again (`settle`).
* *The header.* The first group of an epoch went out with the epoch's header, and a refusal
  cut the group off and took the header for there. Every commit until the next checkpoint
  stood in a journal whose header no disk had (`_headed`).
* *The open.* A process killed after its sync was refused leaves a group that the kernel has
  and the disk has not. The next open found it whole, poured it into the files and went on;
  and if the machine stopped then, the files had half of a commit that nobody was told of.
  An open that finds a journal syncs it, drops what the kernel has of it
  (`POSIX_FADV_DONTNEED`) and reads the disk (`of_the_disk`).

**Whose files they are is asked of the files.** The mark `JOURNAL` is in a backup too, where
it was made of a server that had been killed or was running. Such files put back beside the
later journal took its groups, which are lines of 64 bytes and not rows: a store in pieces,
opened without a word. The journal's header has the sum of the page map, the two lengths and
the time of the last commit as its epoch found them, and the open compares. The time is there
because the map comes round: it says where rows are and whether they live, and not what is in
them, and a server that does the same work between restarts has the same map again. The
engine keeps that time at one place in `data` and leaves no other standing (`clock_moved`),
and tells its stream where (`binarystream::stamp`).

A checkpoint changes both files while the epoch is still the old one, so it says so first, in
an empty group behind the last (the header itself is not rewritten: a stop in the middle of
its sector would have lost every group). An open does the same before it pours, and **writes
no line where it could not say so**: on a full disk the pour began, was refused at the first
line that lengthened a file, and the next open met files of no moment it knew, for good. The
block for that group is taken with the group before it (`take_ahead`), so a disk that has
filled up since does not stand in its way.

And what goes together is refused where a part is gone: one of `hexmap` and `data` missing
while the other has bytes, with a journal or without; and the journal missing where the mark
says that it has commits, though none could be made there (a read-only directory).

**The clock is the store's.** Rows are judged by their stamps against others', and a process
began from the machine's clock whatever the store said. Set back five minutes, it hid all
that had been committed in those minutes from every reader, an `UPDATE` met no row, and a
`TRUNCATE` gave the places of versions somebody still named to rows older than they
(`fork_child` rests on stamps that do not go back). Set back under a running process, each
commit slept until the clock came by again. The time of the last commit stays in the store
now -- in the record of its intention, which was cleared with the rest and is of nobody's
transaction once it is carried out (`transaction_spent`) -- and an open goes on from there
(`clock_raise`). A commit waits a second at most (`clock_settle`). An earlier release finds
a record that licenses no row, as it found those of killed writers. *Nobody's* is 0, and a
settled row says 0 too: such a record licenses nothing here either (`memory_initialize`), or
a row that was taken back, whose lock a stop had left on the disk, was committed by it. And a
TRUNCATE that finds a row later than the store says it is says so itself before a place is
free (`clock_keep`): nothing may be committed after it.

*What the engine keeps for itself* had the machine's time as well: an index's row in the
catalogue, a sequence's. With the clock set back since, the row was not born yet, and the
store made a second one beside it with a tree of its own; the open after the hour had passed
took the first again, whose tree was empty. They are looked up by nobody's clock now
(`kept_walk`) and are born at 0; and a store that has an index twice takes one of them out
(and every index is built from the rows: 1.2.3, below).

**Rows doubled by 1.0.8, settled.** *Which was committed last* was read off the roads of the
versions between, where one `UPDATE` had met both since; and a `TRUNCATE` that settles
nothing took those away. It writes the answer down first, in the version where the roads
meet, which stays (`forks_keep`): all of a fork's roads go or none. *A long chain* under a
composite key was counted once for every version of it, 30 000 versions in 21 minutes under
the guard: 0.06 s now, and 0.31 to settle them. *The turn* a `SERIALIZABLE` transaction waits
for is taken before the guard and not in the middle of the walk. A row that the settling
transaction itself had only read was `in another's hands`.

**A transaction inside a transaction** is `engine_apart` and not a thread: `TRANSACTION
BEGIN ... END` of a compiled object sets the thread's own aside, with everything of it that
is the thread's, and the body has another. It was a thread the object made, which had no
connection, no page and no caller: doc/transaction.md. A row that waits in its own caller's
hands is refused at once, since the caller waits for it (`transaction_calls`); its turn at
`SERIALIZABLE` is the caller's (`turn_is_callers`). `engine_thread_end` is what a thread that
used the store calls as it ends, and a program may nest as the compiler does
(`EngineApart`, engine-compat.hpp). A number that the body or its caller drew, and that the
disk would not take as the body ended, is the caller's to put there or to be refused for.

**A transaction there is no place for is not begun.** The ids of those that are open stand in
a table of 512, where whoever meets a lock asks whether its owner lives. With a transaction
inside another, and a session of cocolog's for each `run_isolated/2`, a thread may have
several; and the 513th was in no table: its locks were debris to the first session that met
one, its rows were taken back under it, and its commit said yes. There is room for 16 384, a
begin past that throws, and a lock met costs as many places as there are transactions
(`live_txn_top`).

**And two small ones.** A number whose sync was refused as its transaction ended was still
owed by the thread: a pooled one's next client, who had drawn none, was told that his commit
was refused. And `/MEMORY/STORE_IO: FILE` synced a file its stream had not been able to write
to, on a full disk, and called that a commit (`stream_flushed`).

**Without a journal, a refused write is one for good.** `std::filebuf` keeps what a full disk
refused, passes over the writes that come in between, and writes it again when there is room
-- from where the refused write had got to, beside its place; a seek clears the stream's
state, and the engine seeks before everything. So a commit made when there was room again
said yes to rows that were nowhere. The stream has a buffer of its own now (`placebuf`,
StreamIO/filestream.cpp): each piece goes to its own offset, and after one that is refused
nothing is written any more, *to either file* (`binarystream::beside`), and no sync says yes.
What is left is what a kill at that write leaves, which the open mends; with the page map
written on, a rolled back row's lock was taken off it, and nothing said that a tree had been
cut in the middle: 101 of 1 779 refused writes left an index a row short. The room for a page
is taken before a byte of it is written (`make_room`, `take_blocks`), for a mapped file too,
so that a full disk is met as a refused row and hardly ever as that; and a TRUNCATE whose new
trees the disk refused names none of them.

`journal-check.cpp` interposes `posix_fadvise` as well and keeps what a refused sync leaves:
gone from the disk, there for whoever reads. Three more runs -- a disk that refuses each
file's first sync, one that refuses and then takes, a process killed there -- are asked at
every call. Taken out one at a time, of a third of the stops:

| taken out | wrong |
|---|---|
| a file written again after a refused sync | 144 of 278 |
| a header taken for there after a refused group | 39 of 348 |
| the group kept for the next epoch after it | 3 of 1 581, all stops |
| the open reading the disk | 54 of 375 |
| a checkpoint saying that it begins | 4 to 72 of each hundred |
| an open saying it, before it writes the files | 8 to 38 of each hundred |

and the sum, the lengths, the last commit's time, the room taken ahead, the pour that waits
for its word, the missing file and the missing journal turn a check of their own red. So does
each rule about the clock, the catalogue, the table of transactions and the body's numbers
(`fork-check.cpp`, `kept`; `journal-check.cpp`, `again`), and each of the file streams'
(`update-check.cpp`, `full`, which refuses the data file's every write of an INSERT in turn).
`fork-check.cpp` has the roads taken away first (`by-one`), a clock set back between two
processes and under one (`clocks`), 30 000 versions under a composite key (`many`) and each
level (`levels`); `update-check.cpp` a transaction inside a transaction (`inside`) and a full
disk (`full`). 1.2.0's engine under them: 20 of 42 forks settled to the wrong version, all 40
rows of the last five minutes hidden.

## What a review of the cures found (1.2.3)

1.2.1 was read again, and what it did for a store whose clock had been set back was half of
it. Each of these was made to happen, by a server of 1.0.8 whose clock was put forward and
back and this release over its store, before it was cured.

**An index that is there twice was made one, and nobody built it.** `bt_select_record` let
one of the two catalogue rows go and answered that the index was new. The Parsi compiler's
`attach_indexes()` drops that answer, and cocolog dropped it for six of its indexes. The rows
were some in the one tree and some in the other, and an older release had gone on with the
second, whole tree for as long as the first row was in its future: 1.2.1 took the first. By a
key: no row of 200; a primary key that was taken, accepted.

So the open looks (`indices_twice`), and says every table is meant (`memory_cut` 2), which is
what it says of a writer that was cut and is known by its mark alone. Who opened the store
rebuilds, as after a kill: a server's `mend_store`, which loads every compiled object for it,
and an embedder's list. An attach is too late to say it, since a server's objects attach at
their first caller. The mark is written before the first of a pair is let go, because an open
killed before it had rebuilt leaves the next one no pair to find.

**A sequence that is there twice** was read as its first row in the file's order, and that was
the one left behind: numbers that had been drawn and committed were drawn again. The number
that went furthest, in the direction of `STEP`, is written into the row that stays
(`seq_rows_cb`).

**A row's version, or a stranger in its place.** Who names a version that was freed was born
before its place was given away, and so before the stranger: that rests on stamps that never
go back, and it is of older releases' stamps that a `TRUNCATE` asks it. A clock an hour ahead,
a `TRUNCATE`, the clock set right, and 40 rows more: each of these stood in a place that a row
of the hour ahead still named, and was born, by its stamp, before that one. 40 forks; and
settled, 40 rows gone. Two things are asked now (`forks_weigh`).

* *Was the version still standing.* The commit that gives a version birth ends the one it was
  made from, and where two sessions made theirs from one, the later commit's stamp is the one
  that stays in it. So no true version was born after its parent had ended (`fork_child`
  answers 2) -- unless its road was shortened, and then the version where the roads meet names
  one of the rows, which this engine has it do since 1.2.1 and no other.
* *Have they a `UNIQUE` key in common.* Two rows have none. This is what settles it where the
  table has such an index. The stamps cannot: a stranger that was still standing when the
  hour had passed is to be told from a true version by nothing else.

| | one key in common | a UNIQUE index, no key in common | no UNIQUE index |
|---|---|---|---|
| the stamps say so | one row | in doubt | one row |
| only the address does | one row | two rows, nothing said | in doubt |

What is in doubt is counted by itself, never deleted, and keeps its proof. A row that two
sessions gave two names is among it, which 1.2.0 would have settled: a row kept that is one too
many can be deleted, and one deleted that was somebody's cannot be had back.

**The streams, and then the sequence.** `seq_current` took the sequence's own lock and waited
for the streams' guard with it; `seq_next`, called with the guard in hand, waited for the lock.
All five take the guard first.

**A hole in a file.** A mapping writes where the file is long enough, and a writer killed after
`grow` had moved the end leaves up to a megabyte that has no blocks. The next open refrees
those pages, and on a full disk with no journal that write was SIGBUS, at every start; so was
the first write into a sparse copy. A writer has the blocks of the whole file before it begins
(`mapbuf::open`), and room for the last page and its slice (`page_room_or_refuse`), or the
store is not opened. Refusing each write as it came was tried first: with some of a tree's
writes in the file and others not, an index led round in a circle at the next open.

`fork-check.cpp` has the pair and the sequence (`kept`) and the strangers (`strangers`),
`journal-check.cpp` the full disk (`roomless`) and the two locks (`drawn`),
`Test/run-twice-e2e.sh` a server over such a store. Sixteen rules, each red with it taken out.

## Build and run

    sh MVCCS-cicili/build.sh     # needs sbcl + the cicili checkout
    ./mvccs_test                 # from the cicili directory, or note the
                                 # binary lands beside the transpiler CWD

The store files are `/tmp/mvccs-cicili-{hexmap,data}.bin`, recreated
fresh each run and reopened once mid-run to prove recovery.
