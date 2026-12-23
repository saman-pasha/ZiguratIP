// TRUNCATE beside other sessions (mvccs-lib.cicili, the section of that
// name): what everybody else sees of a table while its dead rows are freed
// and its indexes are rebuilt, and what a vacuum that does not finish
// leaves behind. Through 1.0.4 the rebuilt entries were the truncating
// transaction's own writes, and sections 1 to 5 below were red.
//
// Four indexes stand on one table: a plain one (a log index, or a tree
// under MVCCS_LOG_INDEX=0), a unique one, a composite of two levels, and a
// unique one at the server's own degrees. Every check asks the table by a
// scan and by each of them, from a thread and a transaction of its own.
//
//   vacuum_check             every section but the kills, side by side, and
//                            the crowd alone at the end
//   vacuum_check NAME        one section (SECTIONS, below, has the names)
//   vacuum_check kill        a vacuum killed (SIGKILL) at any moment: the
//                            store opens, and every index holds its rows
//
// STORE_MAP=1 for the mapped store, which is what the server and cocolog
// open. A section that opens a store runs in a process of its own: a thread
// keeps its private readers for life, on the first store it read.
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <sched.h>
#include <set>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "engine.hpp"
#include "bufferstream.hpp"
#include "filestream.hpp"
#include "mapstream.hpp"

// ---- an allocation refused, the Nth after refuse_from is set ----------------
static thread_local long refuse_at = 0;      // 0: none refused
static thread_local long refuse_seen = 0;
void* operator new (size_t n) {
  if (refuse_at > 0 && ++refuse_seen == refuse_at) throw std::bad_alloc();
  void* p = malloc(n ? n : 1);
  if (p == nullptr) throw std::bad_alloc();
  return p;
}
void operator delete (void* p) noexcept { free(p); }
void operator delete (void* p, size_t) noexcept { free(p); }

static std::string HEX, DAT;
static Zigurat::binarystream* open_store (const std::string& path, bool fresh) {
  const std::ios_base::openmode mode = std::ios::in | std::ios::out | (fresh ? std::ios::trunc : (std::ios_base::openmode)0);
  const char* env = getenv("STORE_MAP");
  if (env && env[0] == '1') return new Zigurat::mapstream(path, mode);
  return new Zigurat::filestream(path, mode);
}

static uint8_t ROW_KEY[20] = { 2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 };
static uint8_t G_KEY[20]   = { 3,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 };
static uint8_t U_KEY[20]   = { 42,44,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static uint8_t C_KEY[20]   = { 43,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static uint8_t D_KEY[20]   = { 44,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static uint8_t W_KEY[20]   = { 45,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static BTreeIndex G, U, C, W;
static Memory* g_m;
static Zigurat::binarystream* g_hex;

struct Row : public BaseTable {
  int64_t grp = 0, uid = 0, val = 0;
  int64_t pack_size () override { return 24; }
  void pack (Zigurat::binarystream& io) override { io.write_std_long(grp); io.write_std_long(uid); io.write_std_long(val); }
  void unpack (Zigurat::binarystream& io) override { io.read_std_long(grp); io.read_std_long(uid); io.read_std_long(val); }
  void map (void*) override {
    int64_t ks[2] = { grp, val };
    bt_map(&G, grp, pointer.address); bt_map(&U, uid, pointer.address);
    bt_map_multi(&C, ks, pointer.address); bt_map(&W, uid, pointer.address);
  }
  void unmap (void*) override {
    int64_t ks[2] = { grp, val };
    bt_unmap(&G, grp, pointer.address); bt_unmap(&U, uid, pointer.address);
    bt_unmap_multi(&C, ks, pointer.address); bt_unmap(&W, uid, pointer.address);
  }
};

static void attach (BTreeIndex* x, const char* name, uint8_t* key, int64_t cat, int64_t uniq,
                    int64_t branching, int64_t levels, uint8_t* dep) {
  x->m = g_m; x->name = name; x->hash_key = intern_key(key); x->table_key = ROW_KEY;
  x->catalogue_id = cat; x->is_unique = uniq; x->branching_factor = branching;
  x->min_degree = branching - 1; x->max_degree = (branching - 1) * 2;
  x->root_address = -1; x->record_pointer = pointer_null(); x->levels = levels;
  x->is_dependent = 0; x->dep_hash_key = dep ? intern_key(dep) : nullptr;
  bt_select_record(x);
}

static void open_all (bool fresh) {
  g_m = engine_memory_new();
  g_hex = open_store(HEX, fresh);
  memory_open(g_m, g_hex, open_store(DAT, fresh), 8192);
  memory_reader_paths(g_m, HEX.c_str(), DAT.c_str());
  begin_transaction(g_m);
  attach(&G, "G", G_KEY, 630001, 0, 3, 1, nullptr);
  attach(&U, "U", U_KEY, 630002, 1, 3, 1, nullptr);
  attach(&C, "C", C_KEY, 630003, 0, 3, 2, D_KEY);
  attach(&W, "W", W_KEY, 630004, 1, 65, 1, nullptr);
  commit_transaction(g_m);
}

// ---- the vacuum, as a compiled table's truncate<T>() calls it ----------------
static void name_indexes (void*) { trunc_index(&G); trunc_index(&U); trunc_index(&C); trunc_index(&W); }
static void remap (void* mm, Pointer* p) { Row r; r.pointer = *p; read_row((Memory*)mm, &r); r.map(nullptr); }
static long truncate () { return (long)truncate_table(g_m, ROW_KEY, name_indexes, remap); }
static long vacuum () { begin_transaction(g_m); long n = truncate(); commit_transaction(g_m); return n; }

static bool count_cb (void* u, Pointer* p) { (void)p; (*(long*)u)++; return true; }
static bool list_cb (void* u, Pointer* p) { ((std::vector<Pointer>*)u)->push_back(*p); return true; }
static bool sum_cb (void* u, Pointer* p) { Row r; r.pointer = *p; read_row(g_m, &r); ((std::multiset<int64_t>*)u)->insert(r.uid); return true; }
static long scan () { long n = 0; engine_cursor(g_m, ROW_KEY, &n, count_cb); return n; }
static long all (BTreeIndex* x) { long n = 0; bt_cursor_rows_deep(x, &n, count_cb); return n; }
static long equal (BTreeIndex* x, int64_t k, int64_t k2 = 0) { long n = 0; int64_t ks[2] = { k, k2 }; bt_cursor_equal_multi(x, ks, &n, count_cb); return n; }

static Row insert (int64_t grp, int64_t uid, int64_t val) {
  Row r; r.grp = grp; r.uid = uid; r.val = val; online_insert(g_m, ROW_KEY, &r); return r;
}

template <typename F> static long other (F f) {
  long n = -1;
  std::thread t([&] {
      begin_transaction(g_m);
      try { n = f(); } catch (const std::exception& e) { printf("     threw: %s\n", e.what()); n = -9; }
      commit_transaction(g_m);
    });
  t.join();
  return n;
}

static int failures = 0;
static void check (const std::string& what, long got, long want) {
  if (got == want) printf("ok   %-68s %ld\n", what.c_str(), got);
  else { printf("FAIL %-68s got %ld want %ld\n", what.c_str(), got, want); failures++; }
}
static BTreeIndex* const X[4] = { &G, &U, &C, &W };
static const char* const XN[4] = { "the plain index", "the unique index", "the composite index", "the wide index" };

// the table by a scan and by every index, from another session
static void by_each (const std::string& when, long want) {
  long s = other([] { return scan(); });
  long n[4]; for (int i = 0; i < 4; i++) n[i] = other([i] { return all(X[i]); });
  bool good = s == want; for (int i = 0; i < 4; i++) good = good && n[i] == want;
  if (good) { printf("ok   %-68s %ld\n", when.c_str(), want); return; }
  check(when + ": a scan", s, want);
  for (int i = 0; i < 4; i++) check(when + ": " + XN[i], n[i], want);
}

struct Baton {
  std::mutex mx; std::condition_variable cv; int at = 0;
  void to (int n) { std::unique_lock<std::mutex> l(mx); at = n; cv.notify_all(); }
  void wait (int n) { std::unique_lock<std::mutex> l(mx); cv.wait(l, [&] { return at >= n; }); }
};

static void fresh (long rows = 100) {
  remove(HEX.c_str()); remove(DAT.c_str());
  open_all(true);
  begin_transaction(g_m);
  for (int64_t i = 0; i < rows; i++) insert(i % 10, i, i);
  commit_transaction(g_m);
}

// ---- 1. everybody else, while a vacuum's transaction is open -----------------
static void beside () {
  fresh();
  begin_transaction(g_m);
  truncate();
  by_each("1. beside a vacuum not committed yet", 100);
  commit_transaction(g_m);
  by_each("1. and after its commit", 100);
}

// ---- 2. a vacuum that is rolled back -----------------------------------------
static void rolled_back () {
  fresh();
  begin_transaction(g_m);
  truncate();
  rollback_transaction(g_m);
  by_each("2. a vacuum rolled back leaves every index whole", 100);
  begin_transaction(g_m); insert(77, 7700, 7); commit_transaction(g_m);
  by_each("2. and one that takes a row", 101);
}

// ---- 3. rows another transaction has in hand ---------------------------------
static void in_flight () {
  for (int read = 0; read < 2; read++)
    for (int ends = 0; ends < 2; ends++) {
      fresh(); Baton b;
      std::thread t([&] {
          begin_transaction(g_m);
          insert(77, 7700, 7);
          // a transaction that reads maps what it had queued first
          if (read) { equal(&G, 77); equal(&U, 7700); equal(&C, 77, 7); equal(&W, 7700); }
          b.to(1); b.wait(2);
          if (ends) rollback_transaction(g_m); else commit_transaction(g_m);
        });
      b.wait(1); vacuum();
      const std::string what = std::string("3. an insert open over the vacuum") + (read ? ", its own row read" : "");
      by_each(what + ", before it ends", 100);
      b.to(2); t.join();
      by_each(what + (ends ? ", rolled back" : ", committed"), ends ? 100 : 101);
      if (!ends) {
        check("3. and found by its key, plain", other([] { return equal(&G, 77); }), 1);
        check("3. unique", other([] { return equal(&U, 7700); }), 1);
        check("3. composite", other([] { return equal(&C, 77, 7); }), 1);
        check("3. wide", other([] { return equal(&W, 7700); }), 1);
      }
      vacuum();
      by_each(what + ", after the next vacuum", ends ? 100 : 101);
    }
  for (int ends = 0; ends < 2; ends++) {
    fresh(); Baton b;
    std::thread t([&] {
        begin_transaction(g_m); Row r = insert(77, 7700, 7); commit_transaction(g_m);
        begin_transaction(g_m); online_delete(g_m, &r);
        b.to(1); b.wait(2);
        if (ends) rollback_transaction(g_m); else commit_transaction(g_m);
      });
    b.wait(1); vacuum();
    by_each("3. a delete open over the vacuum, before it ends", 101);
    b.to(2); t.join();
    by_each(ends ? "3. a delete open over the vacuum, rolled back" : "3. a delete open over the vacuum, committed", ends ? 101 : 100);
    if (ends) {
      // the entry its row judges is a whole entry: the row can go by it
      other([] {
          std::vector<Pointer> ps; int64_t ks[1] = { 7700 };
          bt_cursor_equal_multi(&U, ks, &ps, list_cb);
          for (Pointer& p : ps) { Row r; r.pointer = p; read_row(g_m, &r); online_delete(g_m, &r); }
          return (long)ps.size();
        });
      by_each("3. and deleted through the unique index after it", 100);
    }
  }
  for (int ends = 0; ends < 2; ends++) {
    fresh(); Baton b;
    std::thread t([&] {
        begin_transaction(g_m); Row r = insert(77, 7700, 7); commit_transaction(g_m);
        begin_transaction(g_m); Row n = r; n.grp = 78; n.val = 8; n.pointer = pointer_null(); online_update(g_m, ROW_KEY, &r, &n);
        b.to(1); b.wait(2);
        if (ends) rollback_transaction(g_m); else commit_transaction(g_m);
      });
    b.wait(1); vacuum(); b.to(2); t.join();
    by_each(ends ? "3. an update open over the vacuum, rolled back" : "3. an update open over the vacuum, committed", 101);
    check("3. the old key", other([] { return equal(&G, 77) + 10 * equal(&C, 77, 7); }), ends ? 11 : 0);
    check("3. the new key", other([] { return equal(&G, 78) + 10 * equal(&C, 78, 8); }), ends ? 0 : 11);
  }
}

// one transaction that takes a key's rows one by one, and then writes others
// anew, over vacuums that move the index: where its last unmap ended is no
// place in the tree any more
static void across_moves () {
  fresh(0); std::vector<Row> rs;
  begin_transaction(g_m); for (int64_t i = 0; i < 400; i++) rs.push_back(insert(5, i, 7)); commit_transaction(g_m);
  begin_transaction(g_m);
  for (size_t i = 0; i < rs.size(); i++) {
    if (i % 40 == 39) { std::thread v([] { vacuum(); }); v.join(); }
    if (i < 200) { online_delete(g_m, &rs[i]); continue; }
    Row n = rs[i]; n.grp = 6; n.pointer = pointer_null(); online_update(g_m, ROW_KEY, &rs[i], &n);
  }
  by_each("3. a key's rows deleted and updated over ten vacuums, before the commit", 400);
  commit_transaction(g_m);
  by_each("3. and after it", 200);
  check("3. none left under the old key", other([] { return equal(&G, 5) + equal(&C, 5, 7); }), 0);
}

// ---- 4. a cursor part way through, a vacuum in its callback's window ----------
struct Part { long n; long stop; Baton* b; };
static bool part_cb (void* c, Pointer*) {
  Part* q = (Part*)c;
  if (++q->n == q->stop) { q->b->to(1); q->b->wait(2); }
  return true;
}
static void open_cursor () {
  // the last one is a scan whose dead pages are still before it: a vacuum
  // empties them, and the next one's indexes are built on them, of entries
  // as old as their rows
  for (int x = 0; x < 6; x++) {
    fresh(x == 5 ? 0 : 1200); Baton b; Part u{0, 500, &b};
    // half the table dead before the cursor began, so pages go back
    { std::vector<Row> gone; begin_transaction(g_m); for (int64_t i = 0; i < 1200; i++) gone.push_back(insert(5, 100000 + i, i)); commit_transaction(g_m);
      if (x == 5) { begin_transaction(g_m); for (int64_t i = 0; i < 1200; i++) insert(i % 10, i, i); commit_transaction(g_m); }
      begin_transaction(g_m); for (Row& r : gone) online_delete(g_m, &r); commit_transaction(g_m); }
    std::thread t([&] {
        begin_transaction(g_m);
        try { if (x < 4) bt_cursor_rows_deep(X[x], &u, part_cb); else engine_cursor(g_m, ROW_KEY, &u, part_cb); }
        catch (const std::exception& e) { printf("     threw: %s\n", e.what()); }
        commit_transaction(g_m);
      });
    b.wait(1);
    vacuum();
    // whatever pages the allocator has are given out again, and written: to
    // new rows, or for the last to indexes alone
    for (int round = 0; round < 3; round++) {
      begin_transaction(g_m);
      if (x < 5) for (int64_t i = 0; i < 300; i++) insert(6, 200000 + round * 1000 + i, i);
      commit_transaction(g_m);
      vacuum();
    }
    b.to(2); t.join();
    check(std::string("4. a cursor open over four vacuums: ") + (x < 4 ? XN[x] : x == 4 ? "a scan" : "a scan with dead pages to come"), u.n, 1200);
    vacuum();
    by_each("4. and the table after them", x < 5 ? 2100 : 1200);
  }
}

// ---- 5. what a statement or a snapshot still reads is not taken --------------
// a SNAPSHOT transaction's view, by a scan and by every index, across
// deletes, updates and a vacuum
static void snapshot_reads () {
  fresh(); Baton b; long before = 0, after = 0, by[4] = { 0, 0, 0, 0 };
  std::thread t([&] {
      begin_transaction(g_m); engine_isolate(g_m, SNAPSHOT);
      before = scan(); b.to(1); b.wait(2);
      after = scan(); for (int i = 0; i < 4; i++) by[i] = all(X[i]);
      commit_transaction(g_m);
    });
  b.wait(1);
  begin_transaction(g_m);
  std::vector<Pointer> ps;
  engine_cursor(g_m, ROW_KEY, &ps, list_cb);
  for (size_t i = 0; i < 40; i++) {
    Row r; r.pointer = ps[i]; read_row(g_m, &r);
    if (i < 20) online_delete(g_m, &r);
    else { Row n = r; n.grp += 500; n.pointer = pointer_null(); online_update(g_m, ROW_KEY, &r, &n); }
  }
  commit_transaction(g_m);
  check("5. a vacuum takes no row an open snapshot reads", vacuum(), 0);
  b.to(2); t.join();
  check("5. the snapshot read 100 rows", before, 100);
  check("5. and reads the same 100 after the vacuum, by a scan", after, 100);
  for (int i = 0; i < 4; i++) check(std::string("5. and by ") + XN[i], by[i], 100);
  by_each("5. while everybody else reads the 80 that are left", 80);
  check("5. and the next vacuum takes the 40 versions", vacuum(), 40);
  by_each("5. which nobody was reading", 80);
}

// a statement that began before the deletes reads on over them
static void statement_reads () {
  fresh(); Baton c; Part u{0, 10, &c}; std::vector<Pointer> ps;
  std::thread s([&] { begin_transaction(g_m); bt_cursor_rows_deep(&U, &u, part_cb); commit_transaction(g_m); });
  c.wait(1);
  begin_transaction(g_m);
  engine_cursor(g_m, ROW_KEY, &ps, list_cb);
  for (Pointer& p : ps) { Row r; r.pointer = p; read_row(g_m, &r); online_delete(g_m, &r); }
  commit_transaction(g_m);
  check("5. nor one an open statement does", vacuum(), 0);
  c.to(2); s.join();
  check("5. which reads every row it began over", u.n, 100);
  check("5. and then they go", vacuum(), 100);
  by_each("5. and the table is empty", 0);
}

// a level asked for long after the transaction began reads from there on
static void late_snapshot () {
  fresh(); Baton d; long late = 0;
  std::thread q([&] {
      begin_transaction(g_m); d.to(1); d.wait(2);
      engine_isolate(g_m, SNAPSHOT); late = scan(); commit_transaction(g_m);
    });
  d.wait(1);
  other([] {
      std::vector<Pointer> v;
      engine_cursor(g_m, ROW_KEY, &v, list_cb);
      for (size_t i = 0; i < 30; i++) { Row r; r.pointer = v[i]; read_row(g_m, &r); Row n = r; n.val += 1000; n.pointer = pointer_null(); online_update(g_m, ROW_KEY, &r, &n); }
      return 0L;
    });
  check("5. an old transaction that reads nothing old holds no row back", vacuum(), 30);
  d.to(2); q.join();
  check("5. and a snapshot it asks for afterwards misses none", late, 100);
}

// a scan at SNAPSHOT judges each version by its own lifetime: it follows no
// chain to a version a vacuum took, and meets no row twice
static long snapshot_scan () {
  std::multiset<int64_t> got; long n = -1;
  std::thread t([&] {
      begin_transaction(g_m); engine_isolate(g_m, SNAPSHOT);
      try { engine_cursor(g_m, ROW_KEY, &got, sum_cb); n = (long)got.size(); } catch (const std::exception& e) { printf("     threw: %s\n", e.what()); }
      commit_transaction(g_m);
    });
  t.join();
  return n;
}
struct Midway { long n; Row* row; };
static void snapshot_scans () {
  fresh(0);
  begin_transaction(g_m); std::vector<Row> rs; for (int i = 0; i < 10; i++) rs.push_back(insert(1, i, i)); commit_transaction(g_m);
  auto update = [] (Row& r) { Row n = r; n.val += 100; n.pointer = pointer_null(); online_update(g_m, ROW_KEY, &r, &n); return n; };
  begin_transaction(g_m); Row n = update(rs[3]); commit_transaction(g_m);
  check("5. a row updated, and its first version taken", vacuum(), 1);
  begin_transaction(g_m); online_delete(g_m, &n); commit_transaction(g_m);
  check("5. and then deleted: a snapshot reads the other nine", snapshot_scan(), 9);
  begin_transaction(g_m); update(rs[4]); rollback_transaction(g_m);
  check("5. and still nine beside an update rolled back", snapshot_scan(), 9);
  Midway mid{0, &rs[1]};
  std::thread t([&] {
      begin_transaction(g_m); engine_isolate(g_m, SNAPSHOT);
      engine_cursor(g_m, ROW_KEY, &mid, [] (void* c, Pointer*) -> bool {
          Midway* q = (Midway*)c;
          if (++q->n == 5) other([q] { Row m = *q->row; m.val = 5; m.pointer = pointer_null(); online_update(g_m, ROW_KEY, q->row, &m); return 0L; });
          return true;
        });
      commit_transaction(g_m);
    });
  t.join();
  check("5. and nine when one is updated while it is part way", mid.n, 9);
}

// ---- 6. a wait for a row that dies while it waits -----------------------------
static void waited_for () {
  long wrong = 0, taken = 0;
  fresh(200);
  for (int round = 0; round < 12; round++) {
    begin_transaction(g_m); Row r = insert(300, 50000 + round, 1); commit_transaction(g_m);
    begin_transaction(g_m); online_delete(g_m, &r);
    std::atomic<int> going(0);
    std::thread t([&] {
        begin_transaction(g_m); Row n = r; n.val = 2; n.pointer = pointer_null();
        going = 1;
        try { online_update(g_m, ROW_KEY, &r, &n); } catch (const std::exception&) { }
        rollback_transaction(g_m);
      });
    while (!going) usleep(100);
    usleep(25000);                             // asleep on the lock by now
    commit_transaction(g_m);                   // the row is dead ...
    vacuum();                                  // ... and nobody's to take
    begin_transaction(g_m); Row z = insert(400, 60000 + round, 9); commit_transaction(g_m);
    if (z.pointer.address == r.pointer.address) taken++;
    t.join();
    if (other([round] { return equal(&U, 60000 + round); }) != 1) wrong++;
    if (other([round] { return equal(&U, 50000 + round); }) != 0) wrong++;
  }
  check("6. a row waited for is not taken from under the wait", taken, 0);
  check("6. and no other row is written in its place", wrong, 0);
  vacuum();
  by_each("6. and the table holds what was put in it", 212);
}

// two writers of one row, at the same moment: one of them has it, and the
// other waits until it has ended. Told so from a control read before the
// streams were given back and taken again, both had it: readers are about,
// and the streams go to them in between
static void one_waits () {
  fresh(0); std::atomic<int> arrived(0), has(0), left(0); std::atomic<long> both(0);
  const char* mapped = getenv("STORE_MAP"); const int ROUNDS = mapped && mapped[0] == '1' ? 200 : 100;
  std::vector<Row> rows;
  for (int k = 0; k < ROUNDS; k += 100) { begin_transaction(g_m); for (int i = 0; i < 100; i++) rows.push_back(insert(1, k + i, 1)); commit_transaction(g_m); }
  auto writer = [&] (int me) {
      unsigned seed = 77 + me;
      for (int round = 0; round < ROUNDS; round++) {
        begin_transaction(g_m); Row mine = rows[round];
        arrived++; while (arrived < 2 * round + 2) { }
        for (volatile int spin = rand_r(&seed) % 400; spin > 0; spin--) { }
        online_delete(g_m, &mine);
        if (++has == 2) both++;                        // neither has ended
        usleep(100);
        has--; commit_transaction(g_m);
        left++; while (left < 2 * round + 2) sched_yield();
      }
    };
  std::atomic<bool> stop(false); std::vector<std::thread> readers;
  for (int r = 0; r < 3; r++) readers.emplace_back([&, r] { begin_transaction(g_m); unsigned seed = r; while (!stop) equal(&W, rand_r(&seed) % ROUNDS); commit_transaction(g_m); });
  std::thread a(writer, 0), b(writer, 1); a.join(); b.join();
  stop = true; for (auto& t : readers) t.join();
  check("6. two writers of one row had it at once", both, 0);
}

// ---- 7. a writer asleep over an index entry ------------------------------------
// A writer that has written its row looks into every index: for its old
// version's entry, among others that another transaction has in hand, and for
// a duplicate, over which it sleeps when the vacuum runs. (Through 1.0.8 the
// first look slept too, at REPEATABLE READ, over entries that were not its
// row's; the cases are kept, and find it awake.)
static void asleep () {
  for (int ends = 0; ends < 2; ends++) {
    fresh(); Baton b; long threw = 0;
    begin_transaction(g_m); Row r = insert(77, 7700, 7); commit_transaction(g_m);
    std::thread one([&] {
        begin_transaction(g_m); insert(77, 7701, 7);
        equal(&G, 77); equal(&C, 77, 7);                // its entries are in the trees
        b.to(1); b.wait(2);
        if (ends) rollback_transaction(g_m); else commit_transaction(g_m);
      });
    b.wait(1);
    std::thread two([&] {
        begin_transaction(g_m); engine_isolate(g_m, REPEATABLE_READ);
        Row n = r; n.grp = 78; n.val = 8; n.pointer = pointer_null();
        try { online_update(g_m, ROW_KEY, &r, &n); } catch (const std::exception& e) { printf("     threw: %s\n", e.what()); threw++; }
        commit_transaction(g_m);
      });
    usleep(30000); vacuum(); b.to(2); one.join(); two.join();
    const std::string what = std::string("7. an update asleep over an entry its transaction ") + (ends ? "rolled back" : "committed");
    check(what + ": threw", threw, 0);
    by_each(what, ends ? 101 : 102);
    check("7. the old key", other([] { return equal(&C, 77, 7); }), ends ? 0 : 1);
    check("7. the new key", other([] { return equal(&G, 78) + 10 * equal(&C, 78, 8) + 100 * equal(&U, 7700) + 1000 * equal(&W, 7700); }), 1111);
    vacuum();
    by_each("7. and after the next vacuum", ends ? 101 : 102);
  }
  // the look for a duplicate: with a vacuum in the sleep, and with none
  for (int vac = 0; vac < 2; vac++) for (int ends = 0; ends < 2; ends++) {
    fresh(); Baton b; long threw = 0;
    std::thread one([&] {
        begin_transaction(g_m); insert(1, 5555, 1); b.to(1); b.wait(2);
        if (ends) rollback_transaction(g_m); else commit_transaction(g_m);
      });
    b.wait(1);
    std::thread two([&] {
        begin_transaction(g_m); engine_isolate(g_m, REPEATABLE_READ);
        try { insert(2, 5555, 2); commit_transaction(g_m); }
        catch (const std::exception&) { threw++; rollback_transaction(g_m); }
      });
    usleep(30000); if (vac) vacuum();
    // keys on both sides of the one it stands on: the node is split under it
    for (int i = 0; i < 40; i++) { begin_transaction(g_m); insert(3, i % 2 ? 5556 + i : 5554 - i, i); commit_transaction(g_m); }
    b.to(2); one.join(); two.join();
    const std::string what = std::string("7. ") + (vac ? "a vacuum in the sleep: " : "") + "a unique key waited for and ";
    check(what + (ends ? "rolled back is taken" : "committed is refused"), threw, ends ? 0 : 1);
    check("7. by one row, in both", other([] { return equal(&U, 5555) + 10 * equal(&W, 5555); }), 11);
    by_each("7. and every index holds the rows", 141);
    long near = other([] { long n = 0; for (int i = 0; i < 40; i++) n += equal(&U, i % 2 ? 5556 + i : 5554 - i) + equal(&W, i % 2 ? 5556 + i : 5554 - i); return n; });
    check("7. each of them found", near, 80);
    vacuum();
    by_each("7. and after the next vacuum", 141);
  }
}

// asleep twice in one unmap: the vacuum in the first sleep, and in the
// second the pages it was reading would be given out again -- where its next
// read, which takes a lock, would write one over somebody's row. Where that
// read falls in the row is chance, so it is made at every place it can
static void asleep_twice () {
  long threw = 0, lost = 0, index = 0;
  for (int64_t deep = 20; deep < 30; deep++) {
    fresh(); Baton a, b;
    begin_transaction(g_m); Row r = insert(77, 7700, 7); for (int64_t i = 0; i < deep; i++) insert(77, 7710 + i, 7); commit_transaction(g_m);
    auto holder = [] (Baton* t, int64_t uid) { begin_transaction(g_m); insert(77, uid, 7); equal(&G, 77); equal(&C, 77, 7); t->to(1); t->wait(2); commit_transaction(g_m); };
    std::thread one(holder, &a, 7701); a.wait(1);
    std::thread two(holder, &b, 7702); b.wait(1);      // the first its walk meets
    std::thread u([&] {
        begin_transaction(g_m); engine_isolate(g_m, REPEATABLE_READ);
        Row n = r; n.grp = 78; n.val = 8; n.pointer = pointer_null();
        try { online_update(g_m, ROW_KEY, &r, &n); } catch (const std::exception& e) { printf("     threw: %s\n", e.what()); threw++; }
        commit_transaction(g_m);
      });
    usleep(20000); vacuum();
    b.to(2); two.join(); usleep(20000);                // over the first, asleep over the second
    for (int round = 0; round < 3; round++) { begin_transaction(g_m); for (int64_t i = 0; i < 300; i++) insert(3, 10000 + 300 * round + i, i); commit_transaction(g_m); }
    a.to(2); one.join(); u.join();
    // every row there, as it was written, and in every index
    struct Whole { long n; };
    lost += 900 - other([] {
        Whole w{0};
        engine_cursor(g_m, ROW_KEY, &w, [] (void* c, Pointer* p) -> bool { Row r; r.pointer = *p; read_row(g_m, &r); int64_t i = r.uid - 10000; if (i >= 0 && i < 900 && r.grp == 3 && r.val == i % 300) ((Whole*)c)->n++; return true; });
        return w.n; });
    for (int i = 0; i < 4; i++) if (other([i] { return all(X[i]); }) != 1003 + deep) index++;
    vacuum();
    if (other([] { return scan(); }) != 1003 + deep) lost++;
  }
  check("7. an update asleep twice over one key's entries: threw", threw, 0);
  check("7. and writes over nobody's row", lost, 0);
  check("7. nor over an index", index, 0);
}

// the look for a duplicate made again after a sleep: the key was taken a
// second time meanwhile, ahead of where the look stood, and its holder is
// still at work. Gone on with, the writer slept in the middle of its tree.
// The one holder takes it twice, before the sleeper's next look; two could
// not have it side by side (1.0.9). Where the sleeper was quicker, again.
static void look_again () {
 for (int tries = 0; tries < 20; tries++) {
  fresh(); Baton a; long threw = 0, late = 0;
  std::thread one([&] {
      begin_transaction(g_m); insert(1, 5555, 1); a.to(1); a.wait(2); rollback_transaction(g_m);
      begin_transaction(g_m);
      try { insert(4, 5555, 1); } catch (const std::exception&) { late = 1; }
      a.to(3); a.wait(4); rollback_transaction(g_m);
    });
  a.wait(1);
  std::thread w([&] {
      begin_transaction(g_m); engine_isolate(g_m, REPEATABLE_READ);
      try { insert(2, 5555, 2); commit_transaction(g_m); } catch (const std::exception& e) { printf("     threw: %s\n", e.what()); threw++; rollback_transaction(g_m); }
    });
  usleep(30000);                                       // asleep over the first
  a.to(2); a.wait(3); usleep(30000);                   // and now over the second
  for (int i = 0; i < 40; i++) { begin_transaction(g_m); insert(3, i % 2 ? 5556 + i : 5554 - i, i); commit_transaction(g_m); }
  a.to(4); one.join(); w.join();
  if (late) continue;
  check("7. a key another held twice, and gave up twice: threw", threw, 0);
  by_each("7. and every index holds the rows", 141);
  long near = other([] { long n = 0; for (int i = 0; i < 40; i++) n += equal(&U, i % 2 ? 5556 + i : 5554 - i) + equal(&W, i % 2 ? 5556 + i : 5554 - i); return n + equal(&U, 5555) + equal(&W, 5555); });
  check("7. each of them found", near, 82);
  return;
 }
 check("7. a key held twice: the sleeper was never the slower", 1, 0);
}

// ---- 8. the trees a rebuild builds -------------------------------------------
// every cursor against a model, at every size a small tree changes shape at,
// and then the rebuilt trees written to as any other
static void shapes () {
  long bad = 0, sizes = 0;
  remove(HEX.c_str()); remove(DAT.c_str()); open_all(true);
  std::multimap<int64_t, int64_t> model;       // uid -> grp
  std::map<int64_t, Row> rows;
  int64_t next = 0; unsigned seed = 7;
  auto agree = [&] (const char* when) {
    std::multiset<int64_t> want, got; for (auto& e : rows) want.insert(e.first);
    begin_transaction(g_m);
    for (int i = 0; i < 4; i++) { got.clear(); bt_cursor_rows_deep(X[i], &got, sum_cb); if (got != want) { bad++; printf("     %s: %s holds %zu of %zu\n", when, XN[i], got.size(), want.size()); } }
    for (int q = 0; q < 12; q++) {
      int64_t k = next ? (int64_t)(rand_r(&seed) % (next + 2)) - 1 : 0;
      long n = 0, lt = 0, le = 0, gt = 0, ge = 0, ne = 0;
      for (auto& e : rows) { n += e.first == k; lt += e.first < k; le += e.first <= k; gt += e.first > k; ge += e.first >= k; ne += e.first != k; }
      for (BTreeIndex* x : { &U, &W }) {
        long a = 0; if (equal(x, k) != n) bad++;
        a = 0; bt_cursor_less_than(x, k, &a, count_cb); if (a != lt) bad++;
        a = 0; bt_cursor_less_than_equal(x, k, &a, count_cb); if (a != le) bad++;
        a = 0; bt_cursor_greater_than(x, k, &a, count_cb); if (a != gt) bad++;
        a = 0; bt_cursor_greater_than_equal(x, k, &a, count_cb); if (a != ge) bad++;
        a = 0; bt_cursor_not_equal(x, k, &a, count_cb); if (a != ne) bad++;
      }
      long g = 0, c = 0; for (auto& e : rows) { g += e.second.grp == k % 13; c += e.second.grp == k % 13 && e.second.val == k % 5; }
      if (k >= 0 && equal(&G, k % 13) != g) bad++;
      if (k >= 0 && equal(&C, k % 13, k % 5) != c) bad++;
    }
    commit_transaction(g_m);
  };
  auto put = [&] (long n) { begin_transaction(g_m); for (long i = 0; i < n; i++) { Row r = insert(next % 13, next, next % 5); rows[next] = r; next++; } commit_transaction(g_m); };
  auto drop = [&] (long n) {
    begin_transaction(g_m);
    for (long i = 0; i < n && !rows.empty(); i++) { auto it = rows.lower_bound(rand_r(&seed) % next); if (it == rows.end()) it = rows.begin(); online_delete(g_m, &it->second); rows.erase(it); }
    commit_transaction(g_m);
  };
  vacuum(); agree("an empty table");
  for (long n = 1; n <= 70; n++) { put(1); vacuum(); agree("one more"); sizes++; if (n % 7 == 0) { put(3); drop(2); agree("written after"); } }
  for (long n : { 60, 200, 700, 2500 }) { put(n); vacuum(); agree("grown"); put(n / 3); drop(n / 4); agree("written after"); drop(n / 5); vacuum(); agree("shrunk"); sizes++; }
  // a key taken out of a rebuilt tree, which merges its nodes
  begin_transaction(g_m);
  for (long i = 0; i < 1200 && rows.size() > 40; i++) {
    auto it = rows.lower_bound(rand_r(&seed) % next); if (it == rows.end()) it = rows.begin();
    int64_t k = it->first; bt_unmap_key(&U, k); if (equal(&U, k) != 0) bad++;
    Row r = it->second; online_delete(g_m, &r); rows.erase(it);
  }
  commit_transaction(g_m);
  agree("keys unmapped"); vacuum(); agree("and rebuilt");
  check("8. rebuilt trees answer every cursor as the rows do, at " + std::to_string(sizes) + " sizes", bad, 0);
  while (!rows.empty()) drop(500);
  vacuum(); agree("emptied");
  check("8. down to none", bad, 0);
}

// the pages of the store, and how many of them are nobody's
static long pages () {
  Zigurat::bufferstream io; dba_pagefiles(g_m, &io); size_t n = 0; io.seekg(0); io.read_std_size(n); return (long)n;
}

// dead rows side by side go back as one span. Freed a row at a time, each is
// written into the free run beside it, which free_pointer walks a chunk at a
// time to find: a page of dead rows cost the square of its rows, and
// everybody waits for it. The engine's watcher says each span it frees
static void freed_together () {
  remove(HEX.c_str()); remove(DAT.c_str()); open_all(true);
  std::vector<Row> rows;
  auto fill = [&] { rows.clear(); begin_transaction(g_m); for (long i = 0; i < 1200; i++) rows.push_back(insert(i % 50, i, i)); commit_transaction(g_m); };
  auto spans = [&] {
    Zigurat::bufferstream* w = new Zigurat::bufferstream; dba_attach_watcher(g_m, w); vacuum();
    const std::string said = w->string(); dba_detach_watcher(g_m);
    long n = 0; for (size_t i = said.find("Free: ("); i != std::string::npos; i = said.find("Free: (", i + 1)) n++;
    return n;
  };
  long most = 0, short_of = 0, grown = 0, before = 0;
  for (int round = 0; round < 4; round++) {
    fill();
    begin_transaction(g_m); for (long i = 0; i < 1200; i++) if (round % 2 == 0 || i % 300 != 7) online_delete(g_m, &rows[i]); commit_transaction(g_m);
    most = std::max(most, spans());
    for (int i = 0; i < 4; i++) short_of += other([&] { return all(X[i]); }) != (round % 2 == 0 ? 0 : 4);
    if (round % 2) { begin_transaction(g_m); for (long i = 7; i < 1200; i += 300) online_delete(g_m, &rows[i]); commit_transaction(g_m); vacuum(); }
    if (round == 1) before = pages(); else if (round > 1) grown += pages() != before;
  }
  // 1200 rows fill some 13 pages of the table, and four of them kept cut four more spans
  check("8. 1200 dead rows side by side go back in " + std::to_string(most) + " spans", most > 40, 0);
  check("8. and leave every index right", short_of, 0);
  check("8. and the store no larger, round after round", grown, 0);
}

// ---- 9. a vacuum refused memory, at each of its requests ----------------------
static void refused () {
  fresh(300);
  begin_transaction(g_m);
  { std::vector<Row> gone; for (int64_t i = 0; i < 60; i++) gone.push_back(insert(3, 9000 + i, i)); commit_transaction(g_m);
    begin_transaction(g_m); for (Row& r : gone) online_delete(g_m, &r); commit_transaction(g_m); }
  begin_transaction(g_m);
  refuse_seen = 0; refuse_at = 1L << 40; truncate(); long asks = refuse_seen; refuse_at = 0;
  commit_transaction(g_m);
  long refusals = 0, broken = 0, put = 0, had = pages();
  // over a file, whose commits wait for the disk, every fifth of them
  const char* mapped = getenv("STORE_MAP"); const long by = mapped && mapped[0] == '1' ? 1 : 5;
  for (long n = 1; n <= asks + 5; n += by) {
    if (n % 4 == 1) { begin_transaction(g_m); insert(3, 20000 + put++, 1); commit_transaction(g_m); }
    begin_transaction(g_m);
    refuse_seen = 0; refuse_at = n;
    try { truncate(); } catch (const std::bad_alloc&) { refusals++; } catch (const std::exception& e) { refuse_at = 0; printf("     %ld: %s\n", n, e.what()); broken++; }
    refuse_at = 0;
    if (n % 2) commit_transaction(g_m); else rollback_transaction(g_m);
    long want = 300 + put; begin_transaction(g_m);
    if (scan() != want) broken++;
    for (int i = 0; i < 4; i++) if (all(X[i]) != want) { broken++; if (broken < 5) printf("     request %ld refused: %s holds %ld of %ld\n", n, XN[i], all(X[i]), want); }
    if (equal(&U, 20000 + put - 1) != 1) broken++;
    commit_transaction(g_m);
  }
  printf("     %ld requests, %ld refusals\n", asks, refusals);
  check("9. a vacuum refused any request of its own leaves every index whole", broken, 0);
  // what a refused vacuum had built is given back by it, not kept for the
  // one that is not refused
  long has = pages(); if (has > 2 * had) printf("     %ld pages, and %ld after\n", had, has);
  check("9. and the store no bigger than its rows make it", has <= 2 * had ? 1 : 0, 1);
  check("9. and most of its requests were refusals", refusals > asks / by / 2 ? 1 : 0, 1);
  long before = -1, after = -1;
  { int64_t mine = 0; vacuum(); before = (long)engine_free_entries(g_m, nullptr, &mine); for (int i = 0; i < 6; i++) vacuum(); after = (long)engine_free_entries(g_m, nullptr, &mine); }
  check("9. and the next vacuums find nothing left over", after <= before + 2 ? 1 : 0, 1);
}

// AND NONE OF IT IS MET LATER. A small store of its own for each request of
// its first vacuum: that one refused, rows put where its dead ones were if
// it had let them go, then every old row but one gone and its place given to
// another, and the store opened again. An index left naming a row that was
// freed, a run or a tree left whole on the disk, would answer the new rows
// by the old ones' keys.
static void refused_then_opened () {
  const char* mapped = getenv("STORE_MAP"); const long by = mapped && mapped[0] == '1' ? 1 : 7;
  auto child = [] (auto f) { fflush(stdout); pid_t p = fork(); if (p == 0) { failures = 0; long r = f(); fflush(stdout); _exit((int)r); } int st; waitpid(p, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 200; };
  long wrong = 0, n = 1, last = 0;
  for (; n < 2000 && last == 0; n += by) {
    // 1: the vacuum was not refused, the sweep is over
    int past = child([n] {
        fresh(12); std::vector<Pointer> ps;
        begin_transaction(g_m); { std::vector<Row> gone; for (int64_t i = 0; i < 12; i++) gone.push_back(insert(500 + i, 500 + i, i)); commit_transaction(g_m);
          begin_transaction(g_m); for (Row& r : gone) online_delete(g_m, &r); commit_transaction(g_m); }
        begin_transaction(g_m); refuse_seen = 0; refuse_at = n; long refused = 0;
        try { truncate(); } catch (const std::bad_alloc&) { refused = 1; }
        refuse_at = 0; rollback_transaction(g_m);
        begin_transaction(g_m); for (int64_t i = 0; i < 12; i++) insert(700, 60000 + i, i); commit_transaction(g_m);
        if (other([] { long b = 0; for (int64_t g = 500; g < 512; g++) b += equal(&G, g); return b; }) != 0) { printf("     request %ld refused: a key of a dead row's answers another\n", n); return 2L; }
        begin_transaction(g_m); engine_cursor(g_m, ROW_KEY, &ps, list_cb);
        // the one that stays keeps the page, and the places, the table's
        for (Pointer& p : ps) { Row r; r.pointer = p; read_row(g_m, &r); if (r.uid != 0) online_delete(g_m, &r); }
        commit_transaction(g_m); vacuum();
        begin_transaction(g_m); for (int64_t i = 0; i < 20; i++) insert(700, 70000 + i, i); commit_transaction(g_m);
        return refused ? 0L : 1L;
      });
    int bad = child([] {
        open_all(false); begin_transaction(g_m); long b = 0;
        if (scan() != 21) b |= 1;
        for (int i = 0; i < 4; i++) if (all(X[i]) != 21) b |= 2;
        for (int64_t g = 1; g < 10; g++) if (equal(&G, g) != 0) b |= 4;
        if (equal(&G, 700) != 20) b |= 8;
        return b;
      });
    if (past > 1 || bad) { wrong++; if (wrong < 6) printf("     request %ld refused: the store was left with %d, and opened with %d\n", n, past, bad); }
    if (past == 1) last = n;
  }
  printf("     %ld requests of a first vacuum, each refused in a store of its own\n", last);
  check("9. a store whose first vacuum was refused holds its rows alone", wrong, 0);
  check("9. and the sweep met the end of the vacuum", last > 40 ? 1 : 0, 1);
}

// a commit refused memory while it carries a merge of the plain index's runs:
// the merge is given up, and the index is short of nothing
static void refused_merge () {
  const char* mapped = getenv("STORE_MAP"); const long by = mapped && mapped[0] == '1' ? 1 : 3;
  long wrong = 0, last = 0;
  for (long n = 1; n < 2000 && last == 0; n += by) {
    fflush(stdout); pid_t p = fork();
    if (p == 0) {
      fresh(0); int64_t next = 0;
      auto put = [&next] { for (int i = 0; i < 6; i++) { insert(next % 5, next, next); next++; } };
      for (int c = 0; c < 3; c++) { begin_transaction(g_m); put(); commit_transaction(g_m); }
      begin_transaction(g_m); put(); refuse_seen = 0; refuse_at = n; bool refused = false;
      try { commit_transaction(g_m); } catch (const std::bad_alloc&) { refused = true; }
      refuse_at = 0; if (refused) rollback_transaction(g_m);
      for (int c = 0; c < 6; c++) { begin_transaction(g_m); put(); commit_transaction(g_m); }
      begin_transaction(g_m); long s = scan(), g = all(&G);
      if (s != g) printf("     request %ld of a commit refused: the table holds %ld rows, its plain index %ld\n", n, s, g);
      fflush(stdout); _exit(s != g ? 2 : refused ? 0 : 1);
    }
    int st; waitpid(p, &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st) == 2) wrong++; else if (WEXITSTATUS(st) == 1) last = n;
  }
  check("9. a commit refused in the middle of a merge leaves the index whole", wrong, 0);
  check("9. and that sweep met its end", last > 10 ? 1 : 0, 1);
}

// ---- 10. two live rows under one UNIQUE key --------------------------------------
static void twins () {
  // as an engine through 1.0.8 let two sessions leave them, and a store it
  // wrote may hold them: here the second is put in with nobody asked
  fresh();
  begin_transaction(g_m); insert(1, 5555, 1); commit_transaction(g_m);
  U.is_unique = W.is_unique = 0;
  begin_transaction(g_m); insert(2, 5555, 2); commit_transaction(g_m);
  U.is_unique = W.is_unique = 1;
  check("10. two rows under one unique key", other([] { return equal(&U, 5555); }), 2);
  begin_transaction(g_m);
  check("10. a rebuild says how many share one, an index each", (long)rebuild_indexes(g_m, ROW_KEY, name_indexes, remap), 2);
  commit_transaction(g_m);
  check("10. and hides neither", other([] { return equal(&U, 5555); }), 2);
  by_each("10. nor does a vacuum", (vacuum(), 102));
}

// ---- 11. a store 1.0.4 left ------------------------------------------------------
// An update whose row died while it waited left the chunk of its new
// version behind, its data chunks marked and its control chunks not. The
// next record in the page was then in no scan, and the next vacuum took it
// out of every index.
static void damaged () {
  fresh(0);
  begin_transaction(g_m); std::vector<Row> rs; for (int i = 0; i < 40; i++) rs.push_back(insert(i % 10, i, i)); commit_transaction(g_m);
  begin_transaction(g_m); for (int i : { 5, 17, 18 }) online_delete(g_m, &rs[i]); commit_transaction(g_m);
  for (int i : { 5, 17, 18 }) { const char none[3] = { 0, 0, 0 }; g_hex->clear(); g_hex->seekp(rs[i].pointer.address / 16); g_hex->write(none, 3); }
  g_hex->flush();
  by_each("11. a scan steps over a chunk that is no record", 37);
  vacuum();
  by_each("11. and so does a vacuum", 37);
  pid_t p = fork();
  if (p == 0) {
    failures = 0; open_all(false);
    by_each("11. and the store is opened with every row", 37);
    begin_transaction(g_m); for (int i = 0; i < 60; i++) insert(3, 500 + i, i); commit_transaction(g_m); vacuum();
    by_each("11. and written to", 97);
    fflush(stdout); _exit(failures != 0);
  }
  int st; waitpid(p, &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) failures++;
}

// ---- 12. everybody at once ------------------------------------------------------
static void crowd () {
  fresh(100);
  std::atomic<bool> stop(false); std::atomic<long> bad(0), reads(0), writes(0), vacuums(0), snaps(0);
  std::mutex said; auto say = [&] (const std::string& s) { std::lock_guard<std::mutex> l(said); if (bad < 6) printf("     %s\n", s.c_str()); bad++; };
  std::vector<std::thread> ts;
  // the first 100 rows are nobody's to change: each lookup finds its own
  for (int r = 0; r < 4; r++) ts.emplace_back([&, r] {
      unsigned seed = 100 + r;
      while (!stop) {
        begin_transaction(g_m);
        try {
          for (int i = 0; i < 20; i++) {
            int64_t k = rand_r(&seed) % 100;
            if (equal(&U, k) != 1) say("unique lost " + std::to_string(k));
            if (equal(&W, k) != 1) say("wide lost " + std::to_string(k));
            if (equal(&C, k % 10, k) != 1) say("composite lost " + std::to_string(k));
            reads += 3;
          }
          // a range as well, beside the writers that split its nodes (1.0.11)
          long whole = 0; bt_cursor_less_than(&U, 100, &whole, count_cb);
          if (whole != 100) say("a range of the unique index holds " + std::to_string(whole) + " of 100");
          long n = equal(&G, 4); if (n < 10) say("plain holds " + std::to_string(n) + " of 10");
        } catch (const std::exception& e) { say(std::string("a reader threw: ") + e.what()); }
        commit_transaction(g_m);
      }
    });
  // two writers, each with keys of its own, every index told the same
  std::map<int64_t, Row> kept[2];
  for (int w = 0; w < 2; w++) ts.emplace_back([&, w] {
      unsigned seed = 200 + w; int64_t next = 1000000 * (w + 1);
      while (!stop) {
        begin_transaction(g_m);
        std::map<int64_t, Row> was = kept[w]; bool undo = false;
        try {
          for (int i = 0; i < 8; i++) {
            int what = rand_r(&seed) % 4;
            if (kept[w].empty() || (what < 2 && kept[w].size() < 60)) { Row r = insert(20 + w, next, next % 7); kept[w][next] = r; next++; }
            else {
              auto it = kept[w].begin(); std::advance(it, rand_r(&seed) % kept[w].size());
              if (what != 3) { online_delete(g_m, &it->second); kept[w].erase(it); }
              else { Row n = it->second; n.val += 7; n.pointer = pointer_null(); online_update(g_m, ROW_KEY, &it->second, &n); it->second = n; }
            }
            // its own rows, read back in the middle of its transaction
            if (rand_r(&seed) % 3 == 0 && !kept[w].empty()) {
              auto it = kept[w].begin(); std::advance(it, rand_r(&seed) % kept[w].size());
              if (equal(&U, it->first) != 1) say("a writer lost its own row " + std::to_string(it->first));
              if (equal(&C, 20 + w, it->second.val) < 1) say("a writer lost its own row, composite");
            }
            writes++;
          }
        } catch (const std::exception& e) { say(std::string("a writer threw: ") + e.what()); undo = true; }
        if (undo || rand_r(&seed) % 4 == 0) { rollback_transaction(g_m); kept[w] = was; } else commit_transaction(g_m);
      }
    });
  // a snapshot that reads the same thing twice
  ts.emplace_back([&] {
      while (!stop) {
        begin_transaction(g_m); engine_isolate(g_m, SNAPSHOT);
        try {
          std::multiset<int64_t> a, b;
          engine_cursor(g_m, ROW_KEY, &a, sum_cb); usleep(2000);
          engine_cursor(g_m, ROW_KEY, &b, sum_cb);
          if (a != b) say("a snapshot changed: " + std::to_string(a.size()) + " rows, then " + std::to_string(b.size()));
          b.clear(); bt_cursor_rows_deep(&W, &b, sum_cb);
          if (a != b) say("a snapshot's index differs: " + std::to_string(a.size()) + " rows, " + std::to_string(b.size()));
          snaps++;
        } catch (const std::exception& e) { say(std::string("a snapshot threw: ") + e.what()); }
        commit_transaction(g_m);
      }
    });
  // and the vacuum, whose transaction ends either way
  ts.emplace_back([&] {
      unsigned seed = 9;
      while (!stop) {
        begin_transaction(g_m);
        try { truncate(); vacuums++; } catch (const std::exception& e) { say(std::string("a vacuum threw: ") + e.what()); }
        if (rand_r(&seed) % 2) commit_transaction(g_m); else rollback_transaction(g_m);
        usleep(4000);
      }
    });
  // three seconds of it, and more where the box is busy with something else,
  // until everybody has got on: what is asked is that they do, not how fast
  auto got_on = [&] { return reads > 100 && writes > 100 && snaps > 3 && vacuums > 10; };
  sleep(getenv("VACUUM_CHECK_SECONDS") ? atoi(getenv("VACUUM_CHECK_SECONDS")) : 3);
  for (int more = 0; more < 60 && !got_on(); more++) sleep(1);
  stop = true; for (auto& t : ts) t.join();
  printf("     %ld lookups, %ld writes, %ld snapshots, %ld vacuums\n", reads.load(), writes.load(), snaps.load(), vacuums.load());
  check("12. nobody missed a row, or met one twice", bad.load(), 0);
  check("12. and everybody got on", got_on() ? 1 : 0, 1);
  std::multiset<int64_t> want; for (int64_t i = 0; i < 100; i++) want.insert(i);
  for (int w = 0; w < 2; w++) for (auto& e : kept[w]) want.insert(e.first);
  for (int round = 0; round < 2; round++) {
    long wrong = other([&] {
        long n = 0; std::multiset<int64_t> got; engine_cursor(g_m, ROW_KEY, &got, sum_cb); n += got != want;
        for (int i = 0; i < 4; i++) { got.clear(); bt_cursor_rows_deep(X[i], &got, sum_cb); n += got != want; }
        return n;
      });
    check(round ? "12. and once more, after a vacuum" : "12. at the end the table and its indexes hold what was written", wrong, 0);
    vacuum();
  }
}

// ---- a vacuum killed ----------------------------------------------------------
// The kill falls in a vacuum and never in the writes before it: the process
// says when it has done with those. (A kill in the middle of a WRITE can
// leave an index a row off its table, a vacuum or none: README.md, "What a
// kill in a write leaves".)
static int killed () {
  const int ROUNDS = 100; unsigned seed = 3; long opened = 0, broken = 0;
  { pid_t p = fork(); if (p == 0) { fresh(1000); _exit(0); } int st; waitpid(p, &st, 0); }
  for (int round = 0; round < ROUNDS; round++) {
    int fd[2]; if (pipe(fd) != 0) return 1;
    pid_t p = fork();
    if (p == 0) {
      open_all(false); unsigned s = 50 + round; int64_t next = 100000 * (round + 1);
      std::vector<Row> mine;
      begin_transaction(g_m); for (int i = 0; i < 120; i++) mine.push_back(insert(rand_r(&s) % 10, next++, i)); commit_transaction(g_m);
      begin_transaction(g_m); for (int i = 0; i < 110; i++) { online_delete(g_m, &mine.back()); mine.pop_back(); } commit_transaction(g_m);
      if (write(fd[1], "v", 1) != 1) _exit(1);
      while (true) vacuum();
    }
    char c = 0; if (read(fd[0], &c, 1) != 1) c = 0;
    close(fd[0]); close(fd[1]);
    // the first of them, which has the dead rows to free, more often than not
    usleep(rand_r(&seed) % (round % 3 ? 6000 : 20000));
    kill(p, SIGKILL); int st; waitpid(p, &st, 0);
    // and a second process reads the store it left
    p = fork();
    if (p == 0) {
      open_all(false); begin_transaction(g_m);
      std::multiset<int64_t> want, got; engine_cursor(g_m, ROW_KEY, &want, sum_cb);
      int bad = (long)want.size() != 1000 + 10 * (round + 1) ? 1 : 0;
      if (bad) printf("     round %d: the table holds %zu rows of %d\n", round, want.size(), 1000 + 10 * (round + 1));
      for (int64_t i = 0; i < 1000; i++) if (want.count(i) != 1) bad |= 1;
      for (int i = 0; i < 4; i++) {
        got.clear(); bt_cursor_rows_deep(X[i], &got, sum_cb);
        if (got != want) { bad |= 2; printf("     round %d: %s holds %zu of %zu\n", round, XN[i], got.size(), want.size()); }
      }
      commit_transaction(g_m); fflush(stdout); _exit(bad);
    }
    waitpid(p, &st, 0);
    if (WIFEXITED(st)) opened++; else { printf("     round %d: the reader ended by signal %d\n", round, WTERMSIG(st)); }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) broken++;
  }
  check("a store whose vacuum was killed opens, a hundred times", opened, ROUNDS);
  check("and every index holds every row", broken, 0);
  return failures != 0;
}

// the sections side by side, as many as there are processors, each a process
// with a store and an output file of its own; the crowd alone, at the end
struct Section { const char* name; void (*run) (); };
static const Section SECTIONS[] = {
  { "beside", beside }, { "rolled-back", rolled_back }, { "in-flight", in_flight }, { "across-moves", across_moves }, { "open-cursor", open_cursor },
  { "snapshot", snapshot_reads }, { "statement", statement_reads }, { "late-snapshot", late_snapshot },
  { "snapshot-scans", snapshot_scans }, { "waited-for", waited_for }, { "one-waits", one_waits }, { "asleep", asleep }, { "asleep-twice", asleep_twice }, { "look-again", look_again }, { "shapes", shapes }, { "freed-together", freed_together },
  { "refused", refused }, { "refused-then-opened", refused_then_opened }, { "refused-merge", refused_merge }, { "twins", twins }, { "damaged", damaged }, { "crowd", crowd } };
static const size_t N = sizeof SECTIONS / sizeof *SECTIONS;

static std::string base (size_t i) { return "/tmp/mvccs-vacuum-" + std::to_string(getppid()) + "-" + SECTIONS[i].name; }
static pid_t start (size_t i) {
  fflush(stdout);
  pid_t p = fork();
  if (p != 0) return p;
  HEX = base(i) + "-hexmap.bin"; DAT = base(i) + "-data.bin";
  if (freopen((base(i) + ".out").c_str(), "w", stdout) == nullptr) _exit(2);
  setvbuf(stdout, nullptr, _IOLBF, 0);
  alarm(150); SECTIONS[i].run(); fflush(stdout);
  remove(HEX.c_str()); remove(DAT.c_str());
  _exit(failures != 0);
}

int main (int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  int red = 0;
  if (argc > 1 && std::string(argv[1]) == "kill") {
    HEX = "/tmp/mvccs-vacuum-" + std::to_string(getpid()) + "-hexmap.bin"; DAT = "/tmp/mvccs-vacuum-" + std::to_string(getpid()) + "-data.bin";
    red = killed();
    remove(HEX.c_str()); remove(DAT.c_str());
  } else {
    std::vector<size_t> todo; std::map<pid_t, size_t> going; std::map<size_t, int> ended;
    for (size_t i = 0; i < N; i++) if (argc < 2 || std::string(argv[1]) == SECTIONS[i].name) todo.push_back(i);
    size_t at = 0, wide = std::max(1u, std::thread::hardware_concurrency());
    while (at < todo.size() || !going.empty()) {
      bool alone = at < todo.size() && std::string(SECTIONS[todo[at]].name) == "crowd";
      if (at < todo.size() && going.size() < (alone ? 1 : wide)) { going[start(todo[at])] = todo[at]; at++; continue; }
      int st; pid_t p = wait(&st); if (p < 0) break;
      ended[going[p]] = st; going.erase(p);
    }
    for (auto& e : ended) {
      const std::string out = "/tmp/mvccs-vacuum-" + std::to_string(getpid()) + "-" + SECTIONS[e.first].name + ".out";
      if (FILE* f = fopen(out.c_str(), "r")) { char line[512]; while (fgets(line, sizeof line, f)) fputs(line, stdout); fclose(f); remove(out.c_str()); }
      if (!WIFEXITED(e.second)) printf("FAIL %s ended by signal %d\n", SECTIONS[e.first].name, WTERMSIG(e.second));
      if (!WIFEXITED(e.second) || WEXITSTATUS(e.second) != 0) red++;
    }
  }
  printf(red ? "vacuum beside other sessions: RED\n" : "vacuum beside other sessions: all green\n");
  return red != 0;
}
