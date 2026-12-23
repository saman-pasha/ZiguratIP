// engine.hpp -- the consumer's view of the Cicili MVCCS shared library
// (libMVCCS.so, built from engine.cicili).
//
// WHAT A CONSUMER IS: a Parsi-compiled procedure object, a server
// binding, or a test -- C++ compiled by plain g++ against this header,
// linked against the library, speaking to the ONE engine instance in
// the process. A consumer holds a Memory* it never lays out, subclasses
// BaseTable for its rows, keeps Pointer values, and calls the free
// functions below. It never sees Streams, Statement, a transaction
// record, or a thread-local: everything RAII stays inside the library,
// behind the engine_* wrappers.
//
// THE STRUCT DEFINITIONS HERE ARE COPIED VERBATIM from the emitted
// engine.cpp -- Pointer because consumers keep them by value, BaseTable
// because generated tables subclass it and the vtable must match to the
// byte. build.sh diffs these blocks against the emitted file on every
// build; a drift is a build failure, not a latent crash.

#ifndef MVCCS_CICILI_ENGINE_HPP
#define MVCCS_CICILI_ENGINE_HPP

#include <cstdint>
#include <ctime>
#include "binarystream.hpp"

typedef enum RowState {
  ROW_NONE = 0,
  ROW_INSERTED = 4,
  ROW_UPDATED = 8,
  ROW_DELETED = 12
} RowState;
typedef enum RowLock {
  LOCK_NONE = 0,
  LOCK_SHARED = 1,
  LOCK_EXCLUSIVE = 2
} RowLock;
typedef enum IsolationLevel {
  READ_UNCOMMITTED = 0,
  READ_COMMITTED = 1,
  REPEATABLE_READ = 2,
  SNAPSHOT = 3,
  SERIALIZABLE = 4
} IsolationLevel;

// -- verbatim from engine.cpp (checked by build.sh) --------------------
struct Pointer {
  const uint8_t * hash_key ;
  int64_t address ;
  int64_t size ;
};
struct BaseTable {
  Pointer pointer ;
  virtual void prepare () {
  }
  virtual void map (void * m ) {
  }
  virtual void unmap (void * m ) {
  }
  virtual int64_t pack_size () {
    return 0;
  }
  virtual void pack (Zigurat::binarystream & io ) {
  }
  virtual void unpack (Zigurat::binarystream & io ) {
  }
  virtual ~BaseTable () {
  }
};
// ----------------------------------------------------------------------

// -- verbatim from engine.cpp (checked by build.sh) --------------------
struct Memory;   // opaque here; full definition stays in the library
struct BTreeIndex {
  Memory * m ;
  const char * name ;
  const uint8_t * hash_key ;
  const uint8_t * table_key ;
  int64_t catalogue_id ;
  int64_t is_unique ;
  int64_t branching_factor ;
  int64_t min_degree ;
  int64_t max_degree ;
  int64_t root_address ;
  Pointer record_pointer ;
  int64_t levels ;
  int64_t is_dependent ;
  const uint8_t * dep_hash_key ;
};
// ----------------------------------------------------------------------

// lifetime
Memory * engine_memory_new ();
void engine_memory_delete (Memory * m);
void memory_open (Memory * m, Zigurat::binarystream * hexmap_io,
                  Zigurat::binarystream * data_io, int64_t page_size);

// transactions -- thread-scoped, exactly as the engine keeps them
void begin_transaction (Memory * m);
void commit_transaction (Memory * m);
void rollback_transaction (Memory * m);
void engine_set_isolation (IsolationLevel level);
// A TRANSACTION INSIDE A TRANSACTION (1.2.1): this thread's set aside, and another
// begun; what that one has not committed is rolled back at the end, which is handed
// what the first answered, and the thread's own goes on. engine-compat.hpp has it as
// an object, whose scope is the transaction
void * engine_apart (Memory * m);
void engine_apart_end (Memory * m, void * was);
// the thread is about to end: its transaction rolled back, and what the engine keeps
// for it let go
void engine_thread_end (Memory * m);

// rows. hash_key is the table's 20-byte key, computed by the caller --
// the Parsi compiler emits the same SHA-1-derived key the C++ engine
// used, so a store carries over.
void online_insert (Memory * m, const uint8_t * hash_key, BaseTable * obj);
void online_update (Memory * m, const uint8_t * hash_key,
                    BaseTable * old_obj, BaseTable * new_obj);
void online_delete (Memory * m, BaseTable * obj);
// how many rows this thread has written so far; a caller takes the difference
int64_t engine_rows_written ();
// 1: this thread's statements pass by the rows another transaction has in hand,
// until the transaction ends or 0 is said; answers what it was
int engine_skip_held (int on);
void read_row (Memory * m, BaseTable * obj);
size_t truncate_key (Memory * m, const uint8_t * hash_key);

// TRUNCATE, whole: the dead rows of the table under TABLE_KEY freed and its
// indexes rebuilt over the rest, in one hold of the streams guard and beside
// whoever else is at work (mvccs-lib.cicili, "TRUNCATE BESIDE OTHER
// SESSIONS"). INDEXES names each of the table's indexes with trunc_index;
// REMAP reads the row at P and calls its map(), whose bt_map and
// bt_map_multi file the keys instead of mapping them. Both are handed the
// Memory. Nothing of it is staged: it stands when it returns. truncate_key
// alone frees the rows and leaves the indexes to the caller, with nobody
// else on the store.
size_t truncate_table (Memory * m, const uint8_t * table_key,
                       void (*indexes) (void *),
                       void (*remap) (void *, Pointer *));
// the same, and REMOVE reads the row at P and deletes it (online_delete), which
// engine_settle_forks asks for (1.2.0)
size_t truncate_forks (Memory * m, const uint8_t * table_key,
                       void (*indexes) (void *),
                       void (*remap) (void *, Pointer *),
                       void (*remove) (void *, Pointer *));
// WHAT THIS THREAD'S LAST TRUNCATE FOUND of rows a release before 1.0.9 doubled
// ("A ROW AN OLDER RELEASE DOUBLED"): in words into TEXT; 0, and TEXT empty, for
// nothing. And 1: its TRUNCATEs delete all but the version committed last of a row
// that stands in more than one, in this transaction, until it ends or 0 is said;
// answers what it was
int engine_truncate_found (char * text, size_t cap);
int engine_settle_forks (int on);
void trunc_index (BTreeIndex * idx);
// the same with no row freed: indexes a store meets for the first time.
// Answers how many live rows share a UNIQUE key with another.
int64_t rebuild_indexes (Memory * m, const uint8_t * table_key,
                         void (*indexes) (void *),
                         void (*remap) (void *, Pointer *));

// A WRITER KILLED in the middle of its work leaves its rows whole and may
// leave a tree cut ("A WRITER CUT IN THE MIDDLE OF A TREE"). memory_open says
// so and rebuilds nothing: it knows no table. memory_cut: whether it found
// one, 0 no. table_cut: whether this table is meant. A consumer that knows
// its tables rebuilds those (rebuild_indexes) before anybody reads, and then
// says memory_mended. One that does not has them registered by the compiled
// objects as they are loaded, and calls tables_mend, which does all of it and
// answers how many it rebuilt.
// memory_twice: how many indexes it found the store to have twice, which a clock
// set back made under a release before 1.2.1 (1.2.3). Every table is meant then
int memory_cut (Memory * m);
int64_t memory_twice (Memory * m);
int table_cut (Memory * m, const uint8_t * table_key);
void memory_mended (Memory * m);
void table_register (const uint8_t * table_key, void (*indexes) (void *),
                     void (*remap) (void *, Pointer *));
void table_unregister (const uint8_t * table_key);
int64_t tables_mend (Memory * m);

// the guarded cursor: visibility judged inside, streams handled inside,
// the callback handed each visible row's pointer
void engine_cursor (Memory * m, const uint8_t * hash_key, void * ctx,
                    bool (*cb) (void *, Pointer *));

// the last inserted version, from the first of a row's history
int64_t row_latest (Memory * m, Pointer * p);

// the allocator's free list: its length, and KEY's entries in *of_key
int64_t engine_free_entries (Memory * m, const uint8_t * key, int64_t * of_key);

// 1 when IDX is kept as a log index, with its runs in *runs and the merges
// under way in *pending; 0 (and both 0) for a tree
int engine_log_state (BTreeIndex * idx, int64_t * runs, int64_t * pending);

// -- the B-tree index tier ---------------------------------------------
// A consumer holds a BTreeIndex instance by value at file scope, fills
// its fields the way the defindex expansion's attach does -- intern_key
// on the 20-byte index key, the table's key, catalogue id, branching --
// and calls bt_select_record once per session to find or create its
// catalogue record -- it answers 1 when it CREATED one, meaning the
// store met this index for the first time and the table's existing
// rows are not in the tree. Its table's map/unmap virtuals then call
// bt_map and bt_unmap; the cursors judge visibility themselves and need
// no guard from the caller.
Pointer pointer_null ();
const uint8_t * intern_key (const uint8_t * key);
int  bt_select_record (BTreeIndex * idx);
void bt_map (BTreeIndex * idx, int64_t k, int64_t value);
void bt_unmap (BTreeIndex * idx, int64_t k, int64_t value);
void bt_map_multi (BTreeIndex * idx, int64_t * ks, int64_t value);
void bt_unmap_multi (BTreeIndex * idx, int64_t * ks, int64_t value);
void bt_unmap_key (BTreeIndex * idx, int64_t k);
void bt_drop_storage (BTreeIndex * idx, Memory * m);
bool bt_cursor_rows_deep (BTreeIndex * idx, void * user,
                          bool (*rcb) (void * c, Pointer * p));
bool bt_cursor_equal_multi (BTreeIndex * idx, int64_t * ks, void * user,
                            bool (*rcb) (void * c, Pointer * p));
// the dependent-handle walks over a composite index's non-innermost
// levels: the callback is handed each next-level index, stack-built
bool bt_cursor_dep (BTreeIndex * idx, void * user,
                    bool (*dcb) (void * c, BTreeIndex * dep));
bool bt_cursor_equal_dep (BTreeIndex * idx, int64_t k, void * user,
                          bool (*dcb) (void * c, BTreeIndex * dep));
void bt_cursor_not_equal (BTreeIndex * idx, int64_t k, void * user,
                          bool (*rcb) (void * c, Pointer * p));
void bt_cursor_less_than (BTreeIndex * idx, int64_t k, void * user,
                          bool (*rcb) (void * c, Pointer * p));
void bt_cursor_less_than_equal (BTreeIndex * idx, int64_t k, void * user,
                                bool (*rcb) (void * c, Pointer * p));
void bt_cursor_greater_than (BTreeIndex * idx, int64_t k, void * user,
                             bool (*rcb) (void * c, Pointer * p));
void bt_cursor_greater_than_equal (BTreeIndex * idx, int64_t k, void * user,
                                   bool (*rcb) (void * c, Pointer * p));
// a range over an unsigned column, whose key is the number's signed twin
void bt_cursor_unsigned (BTreeIndex * idx, int64_t k, int above, int with, void * user,
                                   bool (*rcb) (void * c, Pointer * p));

// -- the server surface ------------------------------------------------
// What ziguratip's own bindings call: the engine-side globals a
// generated object reads (through engine-compat.hpp's Globals::
// forwards), the connection-scoped transaction knobs, the reader-path
// switch for parallel reads, and the DBA plumbing behind the binary
// protocol's dba_* functions.
namespace Zigurat { class textstream; }

Memory * globals_memory ();
void globals_set_memory (Memory * m);
Zigurat::binarystream * globals_client_stream ();
void globals_set_client_stream (Zigurat::binarystream * stream);
Zigurat::textstream * globals_echo_stream ();
void globals_set_echo_stream (Zigurat::textstream * stream);
int  globals_default_autocommit_mode ();
void globals_set_default_autocommit_mode (int v);
IsolationLevel globals_default_isolation_level ();
void globals_set_default_isolation_level (IsolationLevel lvl);
int  globals_trace_mode ();
void globals_set_trace_mode (int v);
int  globals_reset_mode ();
void globals_set_reset_mode (int v);
const char * globals_peer_subject ();
void globals_set_peer (const char * subject);
void globals_add_peer_permission (const char * granted);
void globals_clear_peer ();
int  globals_identified ();

// each stages a transaction first: a begin on an open transaction
// continues it, so a pooled thread's first touch opens its own
size_t engine_transaction_id (Memory * m);
// the id this thread's transaction has or last had, 0 if never -- and it
// NEVER stages, where engine_transaction_id opens one to have an id to give
size_t engine_transaction_peek (Memory * m);
// 1 while this thread's transaction holds a row, a lock or a queued index
// entry: what a server asks before it closes a compiled object the
// transaction called. It never stages
int engine_transaction_holds ();
void engine_isolate (Memory * m, IsolationLevel level);
IsolationLevel engine_isolation ();
int  engine_set_lock_wait_ms (int v);   // answers the previous value
void engine_retire_transaction (size_t transaction_id);

// turns the shared-reader side on; called by whoever opened the store
void memory_reader_paths (Memory * m, const char * hex, const char * data);

// THE STORE IS IN THE WRITING MACHINE'S BYTE ORDER -- filestream, mapstream
// and bufferstream are hbostream, where the protocol is nbostream and
// normalised. A store carried across an endian boundary OPENS (its page
// keys are byte arrays and read the same everywhere) and then answers every
// int64 reversed. Call this with the store's DIRECTORY before memory_open:
// 1 means this machine's order, and marks a store that carried no mark; 0
// means refuse, ERR saying which way. What it cannot know is where bytes
// written before the mark existed came from -- see store_order_check in
// mvccs-lib.cicili.
int store_order_check (const char * dir, char * err, size_t errcap);

// A MARK BESIDE A STORE THAT IS THERE AFTER A MACHINE'S STOP (1.1.0): N bytes in
// the file at PATH and its name in its directory, synced. 1, or 0 with errno
int store_mark_write (const char * path, const void * bytes, size_t n);

// the DBA plumbing behind the binary protocol
void dba_pagefiles (Memory * m, Zigurat::binarystream * out);
void dba_pointers (Memory * m, Zigurat::binarystream * out);
void dba_attach_watcher (Memory * m, Zigurat::binarystream * out);
void dba_detach_watcher (Memory * m);

// the one-byte canary: a different address in every mapped copy of the
// engine, so a server can refuse an object bound to a second copy
extern "C" const void * mvccs_runtime_instance ();

#endif
