// Two sessions and one row (mvccs-lib.cicili, the section of that name): what
// the second to write a row does when the first has committed, or given up.
// Through 1.0.8 it wrote on the version it had begun with: two live versions
// of one row, or an edit dropped and nothing said.
//
// Four indexes stand on the table as in vacuum-check: a plain one, a unique
// one, a composite of two levels, and a unique composite; and a row is found
// by a scan or by any of them. After every case the table is asked by a scan
// and by each index.
//
//   update_check             every section
//   update_check SECTION     one of them
//
// STORE_MAP=1 for the mapped store, MVCCS_LOG_INDEX=0 for trees alone,
// MVCCS_DEFER_INDEX=0 for entries mapped at once.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <signal.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "engine.hpp"
#include "filestream.hpp"
#include "mapstream.hpp"
#include "test-store.hpp"
#include "zexception.hpp"

static std::string HEX, DAT;
static Zigurat::binarystream* open_store (const std::string& path) {
  const std::ios_base::openmode mode = std::ios::in | std::ios::out | std::ios::trunc;
  return test_stream(path, mode);
}

static uint8_t ROW_KEY[20] = { 12,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 };
static uint8_t KEYS[6][20] = {
  { 13,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 }, { 14,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 },
  { 15,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 }, { 16,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 },
  { 17,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 }, { 18,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 } };
static BTreeIndex G, U, C, V;                    // grp; uid; (grp, tag); (tag, uid)
static Memory* g_m;

struct Row : public BaseTable {
  int64_t grp = 0, uid = 0, tag = 0, val = 0;
  int64_t pack_size () override { return 32; }
  void pack (Zigurat::binarystream& io) override { io.write_std_long(grp); io.write_std_long(uid); io.write_std_long(tag); io.write_std_long(val); }
  void unpack (Zigurat::binarystream& io) override { io.read_std_long(grp); io.read_std_long(uid); io.read_std_long(tag); io.read_std_long(val); }
  void map (void*) override {
    int64_t c[2] = { grp, tag }, v[2] = { tag, uid };
    bt_map(&G, grp, pointer.address); bt_map(&U, uid, pointer.address);
    bt_map_multi(&C, c, pointer.address); bt_map_multi(&V, v, pointer.address);
  }
  void unmap (void*) override {
    int64_t c[2] = { grp, tag }, v[2] = { tag, uid };
    bt_unmap(&G, grp, pointer.address); bt_unmap(&U, uid, pointer.address);
    bt_unmap_multi(&C, c, pointer.address); bt_unmap_multi(&V, v, pointer.address);
  }
};

static void attach (BTreeIndex* x, const char* name, uint8_t* key, int64_t cat, int64_t uniq, int64_t levels, uint8_t* dep) {
  x->m = g_m; x->name = name; x->hash_key = intern_key(key); x->table_key = ROW_KEY;
  x->catalogue_id = cat; x->is_unique = uniq; x->branching_factor = 3;
  x->min_degree = 2; x->max_degree = 4;
  x->root_address = -1; x->record_pointer = pointer_null(); x->levels = levels;
  x->is_dependent = 0; x->dep_hash_key = dep ? intern_key(dep) : nullptr;
  bt_select_record(x);
}

static void fresh () {
  remove(HEX.c_str()); remove(DAT.c_str());
  g_m = engine_memory_new();
  memory_open(g_m, open_store(HEX), open_store(DAT), 8192);
  memory_reader_paths(g_m, HEX.c_str(), DAT.c_str());
  globals_set_memory(g_m);
  begin_transaction(g_m);
  attach(&G, "UG", KEYS[0], 640001, 0, 1, nullptr);
  attach(&U, "UU", KEYS[1], 640002, 1, 1, nullptr);
  attach(&C, "UC", KEYS[2], 640003, 0, 2, KEYS[3]);
  attach(&V, "UV", KEYS[4], 640004, 1, 2, KEYS[5]);
  commit_transaction(g_m);
}

static void name_indexes (void*) { trunc_index(&G); trunc_index(&U); trunc_index(&C); trunc_index(&V); }
static void remap (void* mm, Pointer* p) { Row r; r.pointer = *p; read_row((Memory*)mm, &r); r.map(nullptr); }
static void vacuum () { begin_transaction(g_m); truncate_table(g_m, ROW_KEY, name_indexes, remap); commit_transaction(g_m); }

static void vacuum_beside () { std::thread t(vacuum); t.join(); }

static const char* const LEVEL[5] = { "READ UNCOMMITTED", "READ COMMITTED", "REPEATABLE READ", "SNAPSHOT", "SERIALIZABLE" };
static IsolationLevel level_of (int i) { static const IsolationLevel l[5] = { READ_UNCOMMITTED, READ_COMMITTED, REPEATABLE_READ, SNAPSHOT, SERIALIZABLE }; return l[i]; }

static int failures = 0;
static void check (const std::string& what, long got, long want) {
  if (got == want) printf("ok   %-86s %ld\n", what.c_str(), got);
  else { printf("FAIL %-86s got %ld want %ld\n", what.c_str(), got, want); failures++; }
}

struct Baton {
  std::mutex mx; std::condition_variable cv; int at = 0;
  void to (int n) { std::unique_lock<std::mutex> l(mx); at = n; cv.notify_all(); }
  void wait (int n) { std::unique_lock<std::mutex> l(mx); cv.wait(l, [&] { return at >= n; }); }
};

static Row insert (int64_t grp, int64_t uid, int64_t tag, int64_t val) {
  Row r; r.grp = grp; r.uid = uid; r.tag = tag; r.val = val; online_insert(g_m, ROW_KEY, &r); return r;
}

// ---- a statement, as a compiled UPDATE or DELETE is one: a cursor whose
// callback asks the whole WHERE of what it is handed, and writes -------------
enum How { SCAN, BY_G, BY_U, BY_C, BY_V, HOWS };
static const char* const HOW[HOWS] = { "a scan", "the plain index", "the unique index", "the composite", "the unique composite" };
struct Stmt {
  int64_t grp = -1, uid = -1, tag = -1;          // the WHERE; -1 not asked
  int64_t add = 0, move = -1; bool del = false, read = false;
  int64_t set = -1;                              // SET val = set, whatever it was
  long calls = 0, sum = 0; std::vector<int64_t> seen;
};
static bool stmt_cb (void* u, Pointer* p) {
  Stmt& s = *(Stmt*)u; Row r; r.pointer = *p; read_row(g_m, &r);
  if ((s.grp >= 0 && r.grp != s.grp) || (s.uid >= 0 && r.uid != s.uid) || (s.tag >= 0 && r.tag != s.tag)) return true;
  s.calls++;
  if (s.read) { s.sum += r.val; s.seen.push_back(r.uid); return true; }
  if (s.del) { online_delete(g_m, &r); return true; }
  Row n = r; n.pointer = pointer_null(); n.val = s.set >= 0 ? s.set : r.val + s.add; if (s.move >= 0) n.grp = s.move;
  online_update(g_m, ROW_KEY, &r, &n);
  return true;
}
static void equal (BTreeIndex* x, int64_t k, void* u, bool (*cb) (void*, Pointer*)) { int64_t ks[1] = { k }; bt_cursor_equal_multi(x, ks, u, cb); }
// how many rows it wrote
static long run (Stmt& s, How how) {
  const int64_t before = engine_rows_written(); int64_t c[2] = { s.grp, s.tag }, v[2] = { s.tag, s.uid };
  switch (how) {
    case SCAN: engine_cursor(g_m, ROW_KEY, &s, stmt_cb); break;
    case BY_G: equal(&G, s.grp, &s, stmt_cb); break;
    case BY_U: equal(&U, s.uid, &s, stmt_cb); break;
    case BY_C: bt_cursor_equal_multi(&C, c, &s, stmt_cb); break;
    default:   bt_cursor_equal_multi(&V, v, &s, stmt_cb); break;
  }
  return (long)(engine_rows_written() - before);
}

// 0 done, 1 refused to be tried again (code 9391), 2 `unique key', 3 anything else
template <typename F> static int attempt (F f) {
  try { f(); return 0; }
  catch (const Zigurat::ZiguratException& e) { if (e.code() == 9391) return 1; if (e.code() == 1063) return 2; printf("     threw: %s\n", e.what()); return 3; }
  catch (const std::exception& e) { printf("     threw: %s\n", e.what()); return 3; }
}
// a thread's first statement opens /dev/urandom, which can stand for
// milliseconds beside a disk being synced: one that finds nothing, so that
// the next begins when it is meant to
static void warm () { Stmt s; s.uid = 1L << 40; s.read = true; run(s, BY_U); }
template <typename F> static void other (F f) {
  std::thread t([&] { begin_transaction(g_m); if (attempt(f)) failures++; commit_transaction(g_m); }); t.join();
}

// every live row, by a scan, and by every index the same
struct All { std::multimap<int64_t, Row> rows; };
static bool all_cb (void* u, Pointer* p) { Row r; r.pointer = *p; read_row(g_m, &r); ((All*)u)->rows.emplace(r.uid, r); return true; }
static std::multimap<int64_t, Row> table (long* bad) {
  All s, x[4]; BTreeIndex* X[4] = { &G, &U, &C, &V };
  other([&] { engine_cursor(g_m, ROW_KEY, &s, all_cb); for (int i = 0; i < 4; i++) bt_cursor_rows_deep(X[i], &x[i], all_cb); });
  for (int i = 0; i < 4; i++) {
    bool same = x[i].rows.size() == s.rows.size();
    for (auto a = s.rows.begin(), b = x[i].rows.begin(); same && a != s.rows.end(); ++a, ++b) same = a->first == b->first && a->second.pointer.address == b->second.pointer.address;
    if (!same) { (*bad)++; if (*bad < 6) printf("     %s holds %zu rows, a scan %zu\n", X[i]->name, x[i].rows.size(), s.rows.size()); }
  }
  return s.rows;
}

// ---- 1. every pair of levels, every way to a row, every kind of write --------
// A has written the row and not ended; B's statement finds it, waits, and A
// commits or rolls back.
static void pairs () {
  fresh(); long bad = 0, cases = 0, index = 0, asleep = 0; int64_t uid = 0;
  enum { ADD, DROP, MOVE, KINDS };
  const char* const KIND[KINDS] = { "adds 1", "deletes", "moves it" };
  struct Case { int a, b, kind, how; bool ends, del; int64_t uid; int refused = 0; long wrote = 0; int order = 0; };
  std::vector<Case> all;
  for (int a = 0; a < 5; a++) for (int b = 0; b < 5; b++) for (int kind = 0; kind < KINDS; kind++) for (int how = 0; how < HOWS; how++)
    for (int ends = 0; ends < 2; ends++) for (int del = 0; del < 2; del++) all.push_back({ a, b, kind, how, ends == 1, del == 1, uid++ });
  begin_transaction(g_m); for (Case& c : all) insert(c.uid * 2, c.uid, 7, 100); commit_transaction(g_m);
  // a scan at a level that locks takes every row it reads, its neighbours'
  // too: those cases one at a time, the others beside each other
  auto locks = [] (int level, int how) { return (level == 2 || level == 4) && how == SCAN; };
  std::vector<Case*> todo[2]; for (Case& c : all) todo[locks(c.a, (c.how + c.kind) % HOWS) || locks(c.b, c.how)].push_back(&c);
  std::atomic<size_t> next(0); int phase = 0;
  auto work = [&] {
    for (size_t i; (i = next++) < todo[phase].size(); ) {
      Case& c = *todo[phase][i]; Baton t; const int64_t grp = c.uid * 2; std::atomic<int> ended(0);
      std::thread two([&] {
          t.wait(1);
          begin_transaction(g_m); warm();
          c.refused = attempt([&] {
              if (c.a == 4 && c.b == 4) t.to(2);       // it waits for A's turn to end
              engine_set_isolation(level_of(c.b));
              c.order = ended; t.to(2);
              Stmt s; s.grp = grp; s.uid = c.uid; s.tag = 7; s.del = c.del; s.add = 10; c.wrote = run(s, (How)c.how);
            });
          if (c.refused) rollback_transaction(g_m); else commit_transaction(g_m);
          t.to(3);
        });
      begin_transaction(g_m);
      if (attempt([&] {
              engine_set_isolation(level_of(c.a));
              Stmt s; s.grp = grp; s.uid = c.uid; s.tag = 7; s.del = c.kind == DROP; s.add = 1; if (c.kind == MOVE) s.move = grp + 1;
              if (run(s, (How)((c.how + c.kind) % HOWS)) != 1) throw std::runtime_error("the first writer wrote nothing");
            })) bad++;
      t.to(1); t.wait(2); { std::unique_lock<std::mutex> l(t.mx); if (!t.cv.wait_for(l, std::chrono::milliseconds(12), [&] { return t.at >= 3; })) asleep++; }
      ended = 1; if (c.ends) rollback_transaction(g_m); else commit_transaction(g_m); ended = 2;
      two.join();
    }
  };
  std::vector<std::thread> ts; for (int i = 0; i < 6; i++) ts.emplace_back(work); for (auto& t : ts) t.join();
  next = 0; phase = 1; work();
  // mapped at once, a moved row's new entry is there to be read, elsewhere
  const char* env = getenv("MVCCS_DEFER_INDEX"); const bool deferred = !env || env[0] != '0';
  auto rows = table(&index);
  for (Case& c : all) {
    // what is to be: the levels' rule, with A before B
    long live = 1, val = 100, grp = c.uid * 2, wrote = 1; int refused = 0;
    if (!c.ends) { if (c.kind == DROP) live = 0; else val = 101; if (c.kind == MOVE) grp++; }
    // B's statement began after A's end: its turn came late. 1: as A ended,
    // and either is right
    const bool turn = c.order == 2 || (c.order == 1 && !c.refused);
    if (c.b == 0) {
      // a dirty read finds what is there when it looks: a row on its way out
      // is gone, and one a rollback brings back may be passed by, or met after
      const bool found = c.kind == ADD || (c.kind == MOVE && deferred && (c.how == BY_G || c.how == BY_C));
      if (c.kind != ADD && !c.ends) wrote = 0;
      else if (c.ends && (c.how == SCAN || !found)) wrote = c.wrote ? 1 : 0;
    } else if (!c.ends) {
      if (c.b == 1 || turn) wrote = c.kind == ADD ? 1 : 0;
      else if (c.b == 3) { wrote = 0; refused = 1; }
      // the locking levels wait where they read: a row gone, or out of the
      // WHERE, is no longer theirs to write
      else { wrote = 0; refused = c.kind == ADD ? 1 : 0; }
    }
    if (wrote) { if (c.del) live = 0; else val += 10; }
    auto at = rows.equal_range(c.uid); long n = 0, v = 0, g = 0; for (auto r = at.first; r != at.second; ++r) { n++; v = r->second.val; g = r->second.grp; }
    cases++;
    if (n != live || (live && (v != val || g != grp)) || c.refused != refused || (!c.refused && c.wrote != wrote)) {
      bad++;
      if (bad < 12) printf("     A at %s %s, B at %s %s, by %s, A %s: B %s, wrote %ld; %ld live, val %ld, grp %+ld (want %s, %ld; %ld, %ld, %+ld)\n",
                           LEVEL[c.a], KIND[c.kind], LEVEL[c.b], c.del ? "deletes" : "adds 10", HOW[c.how], c.ends ? "rolls back" : "commits",
                           c.refused == 1 ? "refused" : c.refused ? "threw" : "ok", c.wrote, n, v, g - c.uid * 2, refused ? "refused" : "ok", wrote, live, val, grp - c.uid * 2);
    }
  }
  check("1. " + std::to_string(cases) + " cases of two writers and one row: wrong", bad, 0);
  check("1. and every index holds what a scan does", index, 0);
  check("1. most of them waited", asleep > cases / 2 ? 1 : 0, 1);
}

// ---- 2. read, and written later on what was read ------------------------------
// B reads the row in one statement, A changes it and commits, B writes in its
// next what it worked out. READ COMMITTED lets it; the three above refuse
static void lost () {
  fresh(); long index = 0; int64_t uid = 0;
  begin_transaction(g_m); for (int i = 0; i < 100; i++) insert(i, i, 7, 100); commit_transaction(g_m);
  for (int b = 0; b < 5; b++) {
    long wrong = 0;
    for (int how = 0; how < HOWS; how++) for (int late = 0; late < 2; late++) {
      const int64_t me = uid++; Baton t; int refused = 0; long read = 0;
      std::thread two([&] {
          begin_transaction(g_m); warm();
          refused = attempt([&] {
              engine_set_isolation(level_of(b));
              Stmt s; s.grp = s.uid = me; s.tag = 7; s.read = true; run(s, (How)how); read = s.sum;
              t.to(1); t.wait(2);
              Stmt w; w.grp = w.uid = me; w.tag = 7; w.set = read + 10; run(w, (How)how);
            });
          if (refused) rollback_transaction(g_m); else commit_transaction(g_m);
        });
      t.wait(1); begin_transaction(g_m);
      Stmt s; s.grp = s.uid = me; s.tag = 7; s.add = 1; run(s, SCAN);
      // late: B's second statement begins before A has committed
      if (late) { t.to(2); usleep(12000); commit_transaction(g_m); } else { commit_transaction(g_m); t.to(2); }
      two.join();
      auto rows = table(&index); auto at = rows.equal_range(me); long n = 0, v = 0; for (auto r = at.first; r != at.second; ++r) { n++; v = r->second.val; }
      if (read != 100 || n != 1 || refused != (b >= 2 ? 1 : 0) || v != (b >= 2 ? 101 : 110)) { wrong++; printf("     by %s: refused %d, %ld live, val %ld\n", HOW[how], refused, n, v); }
    }
    check(std::string("2. ") + LEVEL[b] + (b >= 2 ? ": a change since it read is not written over" : ": writes what it was told to"), wrong, 0);
  }
  // a level asked for late: what was committed before it is no conflict
  for (int b : { 2, 4 }) {
    const int64_t me = uid++; long wrote = 0; begin_transaction(g_m);
    { Stmt s; s.uid = me; s.read = true; run(s, BY_U); }
    other([&] { Stmt s; s.uid = me; s.add = 1; run(s, BY_U); });
    int refused = attempt([&] { engine_set_isolation(level_of(b)); Stmt s; s.uid = me; s.add = 10; wrote = run(s, BY_U); });
    if (refused) rollback_transaction(g_m); else commit_transaction(g_m);
    check(std::string("2. ") + LEVEL[b] + " asked for after the change was made: written", wrote, 1);
  }
  check("2. and every index holds what a scan does", index, 0);
}

// ---- 3. a row written more than once by the first -----------------------------
static void chains () {
  fresh(); long index = 0; int64_t uid = 0;
  const char* const WHAT[4] = { "updated three times", "updated twice, then deleted", "updated by three transactions in turn", "deleted, and one put in its place" };
  for (int what = 0; what < 4; what++) {
    long wrong = 0;
    for (int b = 0; b < 5; b++) for (int how = 0; how < HOWS; how++) for (int del = 0; del < 2; del++) {
      const int64_t me = uid++; Baton t; int refused = 0; long wrote = 0, calls = 0;
      begin_transaction(g_m); insert(me, me, 7, 100); commit_transaction(g_m);
      auto add = [&] { Stmt s; s.uid = me; s.add = 1; run(s, BY_U); }; auto drop = [&] { Stmt s; s.uid = me; s.del = true; run(s, BY_U); };
      begin_transaction(g_m);
      if (what == 3) drop(); else add();
      if (what < 2) add();
      if (what == 0) add();
      if (what == 1) drop();
      if (what == 3) insert(me, me, 7, 500);
      std::thread two([&] {
          begin_transaction(g_m); warm();
          refused = attempt([&] { engine_set_isolation(level_of(b)); t.to(2); Stmt s; s.grp = s.uid = me; s.tag = 7; s.del = del; s.add = 10; wrote = run(s, (How)how); calls = s.calls; });
          if (refused) rollback_transaction(g_m); else commit_transaction(g_m);
        });
      t.wait(2); usleep(20000); commit_transaction(g_m);
      if (what == 2) for (int i = 0; i < 2; i++) { begin_transaction(g_m); if (attempt(add)) wrong++; commit_transaction(g_m); }
      two.join();
      auto rows = table(&index); auto at = rows.equal_range(me); long n = 0, v = 0; for (auto r = at.first; r != at.second; ++r) { n++; v = r->second.val; }
      // B adds, is refused, or finds it gone: never two rows, never an edit of B's lost or A's
      bool good;
      if (what == 3) good = b == 0 ? true : n == 1 && v == 500;           // the new row is no version of the old one
      // and is not asked again over a row that is no more
      else if (what == 1) good = n == 0 && wrote == 0 && (b != 1 || calls == 1);
      else { const long base = 103; good = refused ? b >= 2 && n == 1 && v == base : del ? (n == 0 || (wrote == 0 && b == 0)) && b < 2 : n == 1 && v == base + 10 * wrote && (b != 1 || wrote == 1) && b < 2; }
      if (!good) { wrong++; if (wrong < 6) printf("     %s, B at %s %s by %s: refused %d, wrote %ld, %ld live, val %ld\n", WHAT[what], LEVEL[b], del ? "deletes" : "adds", HOW[how], refused, wrote, n, v); }
    }
    check(std::string("3. a row ") + WHAT[what] + ": wrong", wrong, 0);
  }
  check("3. and every index holds what a scan does", index, 0);
}

// ---- 4. counters ---------------------------------------------------------------
// eight sessions add one to four rows, each by its own road, a vacuum beside
// them; refused, a transaction is rolled back and made again
static void counters () {
  for (int level = 0; level < 6; level++) {
    fresh(); long index = 0; std::atomic<long> wrong(0), again(0), done(0), nothing(0); std::atomic<bool> stop(false);
    begin_transaction(g_m); for (int i = 0; i < 4; i++) insert(i, i, 7, 0); commit_transaction(g_m);
    std::vector<std::thread> ts; const long each = level < 2 ? 60 : 25;
    for (int w = 0; w < 8; w++) ts.emplace_back([&, w] {
        for (long i = 0; i < each; ) {
          long wrote = 0; begin_transaction(g_m);
          int r = attempt([&] { engine_set_isolation(level_of(level == 5 ? w % 5 : level)); Stmt s; s.grp = s.uid = (w + i) % 4; s.tag = 7; s.add = 1; wrote = run(s, (How)((w + i) % HOWS)); });
          if (r == 0 && wrote == 1) { commit_transaction(g_m); done++; i++; continue; }
          rollback_transaction(g_m);
          if (r > 1) { wrong++; i++; } else if (r == 1) again++; else nothing++;
          usleep(500 * (w + 1));
        }
      });
    std::thread v([&] { while (!stop) { usleep(20000); vacuum(); } });
    for (auto& t : ts) t.join(); stop = true; v.join();
    long sum = 0, n = 0; for (auto& r : table(&index)) { n++; sum += r.second.val; }
    const std::string what = level == 5 ? "every level at once" : LEVEL[level];
    printf("     %s: %ld done, %ld refused and made again, %ld found nothing\n", what.c_str(), done.load(), again.load(), nothing.load());
    check("4. " + what + ": the rows add up", sum, 8 * each);
    check("4. " + what + ": four rows, in every index", n + 100 * index, 4);
    check("4. " + what + ": threw", wrong, 0);
    if (level < 2) check("4. " + what + ": nobody was refused", again, 0);
  }
}

// ---- 5. one UNIQUE key, two sessions --------------------------------------------
static void twins () {
  fresh(); long index = 0; int64_t uid = 0;
  for (int which = 0; which < 2; which++) {             // by the plain key, by the composite one
    long wrong = 0;
    for (int a = 0; a < 5; a++) for (int b = 0; b < 5; b++) for (int ends = 0; ends < 2; ends++) for (int how = 0; how < 2; how++) {
      if (a == 4 && b == 4) continue;                   // one at a time
      const int64_t me = uid; uid += 2; Baton t; int refused = 0; V.is_unique = which; U.is_unique = 1 - which;
      // B inserts the key, or updates a row of its own to it
      if (how) { begin_transaction(g_m); insert(2, me + 1, 7, 2); commit_transaction(g_m); }
      begin_transaction(g_m); engine_set_isolation(level_of(a)); insert(1, me, 7, 1);
      std::thread two([&] {
          begin_transaction(g_m); warm();
          refused = attempt([&] { engine_set_isolation(level_of(b));
              if (how) { struct Own { int64_t from, to; } o{ me + 1, me }; equal(&U, me + 1, &o, [] (void* u, Pointer* p) -> bool { Row r; r.pointer = *p; read_row(g_m, &r); Row n = r; n.pointer = pointer_null(); n.uid = ((Own*)u)->to; online_update(g_m, ROW_KEY, &r, &n); return true; }); }
              else insert(2, me, 7, 2); });
          if (refused) rollback_transaction(g_m); else commit_transaction(g_m);
        });
      usleep(12000); if (ends) rollback_transaction(g_m); else commit_transaction(g_m); two.join();
      auto rows = table(&index); auto at = rows.equal_range(me); long n = 0, v = 0; for (auto r = at.first; r != at.second; ++r) { n++; v = r->second.val; }
      const long own = how ? (long)rows.count(me + 1) : 0;
      if (n != 1 || v != (ends ? 2 : 1) || refused != (ends ? 0 : 2) || own != (how && !ends ? 1 : 0)) { wrong++; if (wrong < 6) printf("     A at %s %s, B at %s %s: refused %d, %ld rows, %ld's\n", LEVEL[a], ends ? "rolls back" : "commits", LEVEL[b], how ? "updates to it" : "inserts", refused, n, v); }
    }
    check(std::string("5. one key for two, by ") + (which ? "a composite" : "a single one") + ": wrong", wrong, 0);
  }
  V.is_unique = U.is_unique = 1;
  // eight sessions and the same three hundred keys, five a transaction
  std::vector<std::thread> ts; std::atomic<long> got(0), other_than(0); const int64_t base = uid + 1000;
  for (int w = 0; w < 8; w++) ts.emplace_back([&, w] {
      for (int64_t i = 0; i < 300; i += 5) {
        begin_transaction(g_m); long mine = 0; int r = 0;
        for (int64_t j = i; j < i + 5 && r != 3; j++) { r = attempt([&] { insert(w, base + j, 7, w); }); if (r == 0) mine++; }
        if (r == 3) { other_than++; rollback_transaction(g_m); } else { commit_transaction(g_m); got += mine; }
      }
    });
  for (auto& t : ts) t.join();
  auto rows = table(&index); long twice = 0, there = 0; for (int64_t j = 0; j < 300; j++) { const long n = (long)rows.count(base + j); there += n > 0; twice += n > 1; }
  check("5. eight sessions and three hundred keys: each is there", there, 300);
  check("5. and none twice", twice, 0);
  check("5. and each was somebody's", got, 300);
  check("5. and nobody waited it out", other_than, 0);
  check("5. and every index holds what a scan does", index, 0);
}

// ---- 6. a refused write leaves nothing ------------------------------------------
static void refused () {
  fresh(); long index = 0;
  begin_transaction(g_m); for (int64_t i = 0; i < 10; i++) insert(i, i, 7, 100); commit_transaction(g_m);
  auto live = [&] { return (long)table(&index).size(); };
  // an insert, among others of its transaction before it and after
  begin_transaction(g_m); insert(20, 20, 7, 1); long r = attempt([] { insert(21, 5, 7, 1); }); insert(22, 22, 7, 1); commit_transaction(g_m);
  check("6. an insert under a taken key is refused", r, 2);
  check("6. and the rows beside it stand alone", live(), 12);
  // by the last of its indexes, when the others have it
  U.is_unique = 0; begin_transaction(g_m); r = attempt([] { insert(24, 5, 7, 1); }); commit_transaction(g_m); U.is_unique = 1;
  check("6. and one refused by the last of its indexes", r, 2);
  check("6. stands in none of the others", live() + 100 * index, 12);
  // an update, of a row that was there, and of one this transaction made
  begin_transaction(g_m); insert(23, 23, 7, 1);
  auto to = [] (int64_t from) { return attempt([&] { int64_t f = from; equal(&U, from, &f, [] (void*, Pointer* p) -> bool { Row r; r.pointer = *p; read_row(g_m, &r); Row n = r; n.pointer = pointer_null(); n.uid = 5; n.grp = 99; n.val = -1; online_update(g_m, ROW_KEY, &r, &n); return true; }); }); };
  check("6. an update to a taken key is refused", to(3), 2);
  check("6. and one of a row made in the same transaction", to(23), 2);
  Stmt s; s.uid = 23; s.add = 5; check("6. which can still be updated", run(s, BY_U), 1);
  commit_transaction(g_m);
  auto rows = table(&index); auto of = [&] (int64_t uid) { auto at = rows.equal_range(uid); return at.first == at.second ? -1L : (long)at.first->second.val; };
  check("6. the rows are thirteen", (long)rows.size(), 13);
  check("6. the first as it was", of(3), 100);
  check("6. the second with its later edit alone", of(23), 6);
  // one statement that gives every row one key: the first of them, no more
  begin_transaction(g_m); long wrote = 0;
  struct Same { long n; } same{0};
  r = attempt([&] { const int64_t b = engine_rows_written(); engine_cursor(g_m, ROW_KEY, &same, [] (void* u, Pointer* p) -> bool { Row r; r.pointer = *p; read_row(g_m, &r); Row n = r; n.pointer = pointer_null(); n.uid = 777; ((Same*)u)->n++; online_update(g_m, ROW_KEY, &r, &n); return true; }); wrote = (long)(engine_rows_written() - b); });
  check("6. one UPDATE that gives two rows one key is refused", r, 2);
  check("6. at its second row", same.n, 2);
  commit_transaction(g_m);
  rows = table(&index); check("6. one row has the key", (long)rows.count(777), 1); check("6. and the rows are thirteen", (long)rows.size(), 13);
  // a wait that runs out
  const int was = engine_set_lock_wait_ms(60); Baton t;
  std::thread two([&] { begin_transaction(g_m); Stmt s; s.uid = 1; s.add = 1; run(s, BY_U); insert(50, 50, 7, 1); t.to(1); t.wait(2); commit_transaction(g_m); });
  t.wait(1); begin_transaction(g_m); insert(51, 51, 7, 1);
  int over = 0;
  try { Stmt s; s.uid = 1; s.add = 1; run(s, BY_U); } catch (const std::exception& e) { over += std::string(e.what()) == "lock wait timeout"; }
  try { insert(52, 50, 7, 1); } catch (const std::exception& e) { over += std::string(e.what()) == "lock wait timeout"; }
  check("6. a row and a key waited for too long", over, 2);
  commit_transaction(g_m); t.to(2); two.join(); engine_set_lock_wait_ms(was);
  rows = table(&index); check("6. and nothing of either stands", (long)rows.size() + 100 * (long)rows.count(50), 115);
  check("6. and every index holds what a scan does", index, 0);
}

// ---- 7. a statement, and the transaction that begins under it --------------------
// a server's connection begins one transaction by itself: every later one is
// opened by the first row a statement stages
static void begun_inside () {
  fresh(); long index = 0;
  begin_transaction(g_m); for (int64_t i = 0; i < 40; i++) insert(i % 3, i, 7, 0); commit_transaction(g_m);
  long wrong = 0, lost_level = 0;
  for (int round = 1; round <= 5; round++) for (How how : { SCAN, BY_G }) {
    long calls = 0;
    if (how == SCAN) { Stmt s; s.add = 1; run(s, SCAN); calls = s.calls; } else for (int64_t g = 0; g < 3; g++) { Stmt s; s.grp = g; s.add = 1; run(s, BY_G); calls += s.calls; }
    if (calls != 40) wrong++;
    commit_transaction(g_m);
  }
  long off = 0; for (auto& r : table(&index)) off += r.second.val != 10;
  check("7. an UPDATE of a whole table meets each row once", wrong, 0);
  check("7. and each was added to once a statement", off, 0);
  for (int l = 0; l < 5; l++) for (int w = 0; w < 2; w++) {
    engine_set_isolation(level_of(l));
    if (engine_isolation() != level_of(l)) lost_level++;
    Stmt s; s.uid = 3; s.read = !w; run(s, BY_U); Stmt a; a.read = !w; run(a, SCAN);
    if (engine_isolation() != level_of(l)) lost_level++;
    commit_transaction(g_m);
    if (engine_isolation() != READ_COMMITTED) lost_level++;
  }
  check("7. a level asked for lasts to the end of its transaction, and no longer", lost_level, 0);
  // SNAPSHOT reads as of its transaction's beginning, and not of the end of the
  // one before
  long first = 0, second = 0;
  other([] { Stmt s; s.add = 10; run(s, SCAN); }); engine_set_isolation(SNAPSHOT); { Stmt s; s.read = true; run(s, SCAN); first = s.sum; } commit_transaction(g_m);
  check("7. a snapshot sees what was committed before it", first, 800);
  engine_set_isolation(SNAPSHOT); { Stmt s; s.read = true; run(s, SCAN); first = s.sum; }
  other([] { Stmt s; s.add = 1000; run(s, SCAN); }); { Stmt s; s.read = true; run(s, SCAN); second = s.sum; } commit_transaction(g_m);
  check("7. a snapshot reads the same twice", second, first);
  // the same where it is the server's default, and nobody asks for it
  globals_set_default_isolation_level(SNAPSHOT); commit_transaction(g_m);
  { Stmt s; s.read = true; run(s, SCAN); first = s.sum; } other([] { engine_set_isolation(READ_COMMITTED); Stmt s; s.add = 1; run(s, SCAN); });
  vacuum_beside(); { Stmt s; s.read = true; run(s, SCAN); second = s.sum; } commit_transaction(g_m);
  check("7. and one that is the default, beside a vacuum", second, first);
  globals_set_default_isolation_level(READ_COMMITTED); commit_transaction(g_m);
  // a commit inside a statement ends the transaction, and not the statement
  struct Each { long n; } e{0};
  engine_cursor(g_m, ROW_KEY, &e, [] (void* u, Pointer* p) -> bool { Row r; r.pointer = *p; read_row(g_m, &r); Row n = r; n.pointer = pointer_null(); n.val = 0; online_update(g_m, ROW_KEY, &r, &n); commit_transaction(g_m); return ++((Each*)u)->n < 400; });
  check("7. a statement that commits as it goes meets each row once", e.n, 40);
  check("7. and every index holds what a scan does", index, 0);
}

// ---- 8. the readers that lock ----------------------------------------------------
// at REPEATABLE READ and SERIALIZABLE, beside writers: each row once, whatever
// moves under them
static void readers () {
  fresh(); long index = 0; const long N = 30;
  begin_transaction(g_m); for (int64_t i = 0; i < N; i++) insert(1, i, 7, 100); commit_transaction(g_m);
  for (int level : { 2, 4 }) {
    std::atomic<bool> stop(false); std::atomic<long> wrong(0), reads(0), writes(0), threw(0); std::vector<std::thread> ts;
    for (int w = 0; w < 3; w++) ts.emplace_back([&, w] {
        unsigned seed = 5 + w;
        while (!stop) { begin_transaction(g_m); if (attempt([&] { Stmt s; s.uid = rand_r(&seed) % N; s.add = 1; run(s, BY_U); })) { threw++; rollback_transaction(g_m); } else { commit_transaction(g_m); writes++; } usleep(300); }
      });
    std::thread rd([&] {
        for (int i = 0; i < 60; i++) {
          begin_transaction(g_m);
          if (attempt([&] {
                  engine_set_isolation(level_of(level)); const How how = (How)(i % HOWS);
                  Stmt s; s.read = true; if (how == SCAN || how == BY_G || how == BY_C) { s.grp = 1; s.tag = 7; run(s, how); if (s.seen.size() != (size_t)N || std::set<int64_t>(s.seen.begin(), s.seen.end()).size() != (size_t)N) { wrong++; if (wrong < 5) printf("     by %s: %zu rows\n", HOW[how], s.seen.size()); } }
                  else { s.uid = i % N; s.tag = 7; run(s, how); if (s.seen.size() != 1) { wrong++; printf("     by %s: %zu rows\n", HOW[how], s.seen.size()); } }
                  reads++;
                })) threw++;
          rollback_transaction(g_m);
        }
      });
    rd.join(); stop = true; for (auto& t : ts) t.join();
    printf("     %s: %ld reads beside %ld writes\n", LEVEL[level], reads.load(), writes.load());
    check(std::string("8. ") + LEVEL[level] + ": a read that found a row twice, or not", wrong, 0);
    check(std::string("8. ") + LEVEL[level] + ": threw", threw, 0);
  }
  // two of them and one row, one by a scan and one by an index: the second waits
  Baton t; double waited = 0;
  std::thread two([&] { t.wait(1); begin_transaction(g_m); engine_set_isolation(REPEATABLE_READ); auto a = std::chrono::steady_clock::now(); Stmt s; s.uid = 3; s.read = true; run(s, BY_U); waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - a).count(); commit_transaction(g_m); });
  begin_transaction(g_m); engine_set_isolation(REPEATABLE_READ); { Stmt s; s.uid = 3; s.read = true; run(s, SCAN); } t.to(1); usleep(40000); commit_transaction(g_m); two.join();
  check("8. two readers that lock, one row, two roads: the second waits", waited > 0.02 ? 1 : 0, 1);
  table(&index); check("8. and every index holds what a scan does", index, 0);
}

// ---- 9. a write outside a cursor's callback --------------------------------------
// it is told, and handed the newer version's place by nobody: the caller finds
// the row again
static void outside () {
  fresh(); long index = 0; Row r, n;
  begin_transaction(g_m); r = insert(1, 1, 7, 100); commit_transaction(g_m);
  other([] { Stmt s; s.uid = 1; s.add = 1; run(s, BY_U); });
  begin_transaction(g_m); n = r; n.pointer = pointer_null(); n.val = 5;
  check("9. an update of a version that is over is refused", attempt([&] { online_update(g_m, ROW_KEY, &r, &n); }), 1);
  check("9. and a delete", attempt([&] { online_delete(g_m, &r); }), 1);
  commit_transaction(g_m);
  auto rows = table(&index); check("9. the row is one", (long)rows.size(), 1); check("9. as the other left it", rows.empty() ? -1 : (long)rows.begin()->second.val, 101);
  // a throw out of a callback gives everything back: the walks after it go on
  long threw = 0; for (int i = 0; i < 40; i++) { begin_transaction(g_m); try { engine_cursor(g_m, ROW_KEY, nullptr, [] (void*, Pointer*) -> bool { throw std::runtime_error("mine"); }); } catch (const std::runtime_error&) { threw++; } commit_transaction(g_m); }
  check("9. forty statements their callers threw out of", threw, 40);
  rows = table(&index); check("9. and the table is still read", (long)rows.size() + index, 1);
}

// ---- 10. two that wait for each other ----------------------------------------------
static void circles () {
  fresh(); long index = 0; int64_t uid = 0;
  for (int keys = 0; keys < 2; keys++) for (int n = 2; n <= 5; n += 3) {
    long wrong = 0; double slowest = 0;
    for (int level = 0; level < 4; level++) {              // SERIALIZABLE is one at a time
      const int64_t base = uid; uid += 10; std::atomic<int> ready(0), refused(0), done(0), threw(0);
      begin_transaction(g_m); if (!keys) for (int i = 0; i < n; i++) insert(base + i, base + i, 7, 0); commit_transaction(g_m);
      const auto began = std::chrono::steady_clock::now(); std::vector<std::thread> ts;
      for (int w = 0; w < n; w++) ts.emplace_back([&, w] {
          for (int tries = 0; tries < 50; tries++) {
            begin_transaction(g_m);
            int r = attempt([&] {
                engine_set_isolation(level_of(level));
                for (int step = 0; step < 2; step++) {
                  const int64_t at = base + (w + step) % n;
                  if (keys) insert(at, at, 7, w); else { Stmt s; s.uid = at; s.add = 1; run(s, BY_U); }
                  if (step == 0 && tries == 0) { ready++; while (ready < n) usleep(100); }
                }
              });
            // a key the other has by now is the other's
            if (r == 0 || r == 2) { if (r) rollback_transaction(g_m); else commit_transaction(g_m); done++; return; }
            rollback_transaction(g_m); if (r == 1) refused++; else threw++;
            usleep(1000 * (w + 1));
          }
        });
      for (auto& t : ts) t.join();
      const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(); if (took > slowest) slowest = took;
      long sum = 0, live = 0; for (auto& r : table(&index)) if (r.first >= base && r.first < base + 10) { live++; sum += r.second.val; }
      if (done != n || threw || refused < 1 || (!keys && (live != n || sum != 2 * n))) { wrong++; printf("     %s, %d in a circle: %d done, %d refused, %d threw, %ld rows, sum %ld\n", LEVEL[level], n, done.load(), refused.load(), threw.load(), live, sum); }
    }
    const std::string what = std::string("10. ") + std::to_string(n) + (keys ? " and as many keys" : " and as many rows") + " in a circle";
    check(what + ": wrong", wrong, 0); check(what + ": told at once", slowest < 2 ? 1 : 0, 1);
  }
  check("10. and every index holds what a scan does", index, 0);
}

// ---- 11. a queue: a job that is free, and not the one somebody has ------------------
static void queue () {
  fresh(); long index = 0; const long N = 60;
  begin_transaction(g_m); for (int64_t i = 0; i < N; i++) insert(1, i, 7, 0); commit_transaction(g_m);
  // by every road, one row held
  Baton t; std::thread holder([&] { begin_transaction(g_m); Stmt s; s.uid = 5; s.add = 1; run(s, BY_U); t.to(1); t.wait(2); rollback_transaction(g_m); });
  t.wait(1); begin_transaction(g_m); const auto began = std::chrono::steady_clock::now(); long wrong = 0;
  check("11. off until it is asked for", engine_skip_held(1), 0);
  for (How how : { SCAN, BY_G, BY_C }) for (int w = 0; w < 2; w++) { Stmt s; s.grp = 1; s.tag = 7; s.read = !w; long n = run(s, how); if (s.calls != N - 1 || (w && n != N - 1)) wrong++; }
  for (How how : { BY_U, BY_V }) { Stmt s; s.uid = 5; s.tag = 7; s.add = 1; if (run(s, how) != 0) wrong++; }
  check("11. a row in another's hands is passed by, read and written, by every road", wrong, 0);
  check("11. and nobody waits", std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() < 1 ? 1 : 0, 1);
  rollback_transaction(g_m); check("11. until the transaction ends", engine_skip_held(0), 0); t.to(2); holder.join();
  // six workers, each with a job in hand most of the time
  std::atomic<long> did[N]; for (auto& d : did) d = 0; std::atomic<long> threw(0); std::vector<std::thread> ts; const auto from = std::chrono::steady_clock::now();
  for (int w = 0; w < 6; w++) ts.emplace_back([&, w] {
      while (true) {
        begin_transaction(g_m); int64_t job = -1;
        int r = attempt([&] {
            engine_skip_held(1);
            while (true) {
              Stmt look; look.grp = 1; look.read = true; run(look, BY_G); if (look.seen.empty()) break;
              const int64_t at = look.seen[(size_t)(w * 7) % look.seen.size()];
              Stmt take; take.grp = 1; take.uid = at; take.move = 2; take.add = w + 1; if (run(take, BY_U) == 1) { job = at; break; }
            }
          });
        if (r || job < 0) { if (r) threw++; rollback_transaction(g_m); if (r) continue; return; }
        did[job]++; usleep(10000); commit_transaction(g_m);
      }
    });
  for (auto& x : ts) x.join();
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
  long once = 0; for (auto& d : did) once += d == 1; long moved = 0; for (auto& r : table(&index)) moved += r.second.grp == 2;
  check("11. six workers and sixty jobs: each done once", once, N); check("11. and every one is", moved, N); check("11. and nobody was refused", threw, 0);
  printf("     %.2f s for 60 jobs of 10 ms among six\n", took);
  check("11. side by side, and not in a row", took < 0.45 ? 1 : 0, 1);
  check("11. and every index holds what a scan does", index, 0);
}

// ---- 12. a turn, where every transaction's level is SERIALIZABLE ----------------------
// nobody asks for the level, so a transaction's first statement or first row
// takes the turn; and nobody has it who is in no transaction (1.0.11)
static void turns () {
  fresh(); long index = 0; globals_set_default_isolation_level(SERIALIZABLE); engine_set_lock_wait_ms(700);
  Baton t; std::atomic<long> threw(0), early(0);
  auto one = [&] (int64_t uid, bool look) { begin_transaction(g_m); if (attempt([&] { if (look) { Stmt s; s.uid = 1; s.add = 1; run(s, BY_U); } else insert(uid, uid, 7, 0); })) { threw++; rollback_transaction(g_m); } else commit_transaction(g_m); };
  begin_transaction(g_m); insert(1, 1, 7, 0); commit_transaction(g_m);
  begin_transaction(g_m); rollback_transaction(g_m);
  // this thread is between two transactions; and one that begins and does nothing
  std::thread idle([&] { begin_transaction(g_m); t.to(1); t.wait(2); rollback_transaction(g_m); }); t.wait(1);
  std::thread([&] { one(2, false); }).join(); std::thread([&] { one(0, true); }).join(); t.to(2); idle.join();
  check("12. a turn is not kept by who has committed, nor by who has done nothing", threw, 0);
  // two rows of one transaction, another's first row between them: it waits
  // without the store in its hands, or the first could not go on
  for (int look = 0; look < 2; look++) {
    Baton b; std::atomic<bool> through(false);
    std::thread first([&] { begin_transaction(g_m); if (attempt([&] { insert(10 + 10 * look, 10 + 10 * look, 7, 0); b.to(1); usleep(200000); if (through) early++; insert(11 + 10 * look, 11 + 10 * look, 7, 0); })) threw++; commit_transaction(g_m); });
    b.wait(1); std::thread second([&] { one(12 + 10 * look, look != 0); through = true; }); second.join(); first.join();
  }
  check("12. one waits for the other's end, by a row and by a statement", early, 0); check("12. and nobody is refused", threw, 0);
  // a statement that waited reads what was committed meanwhile; a write
  // outside any statement waits as they do
  { Baton b; long met = 0; Row old;
    std::thread first([&] { begin_transaction(g_m); old = insert(30, 30, 7, 0); b.to(1); usleep(200000); insert(31, 30 + 1, 7, 0); commit_transaction(g_m); b.to(2); });
    b.wait(1); std::thread second([&] { begin_transaction(g_m); if (attempt([&] { Stmt s; s.tag = 7; s.read = true; run(s, SCAN); for (int64_t u : s.seen) met += u == 30 || u == 31; })) threw++; commit_transaction(g_m); }); second.join(); first.join();
    check("12. a statement that waited reads the two rows made meanwhile", met, 2);
    Baton d; std::thread third([&] { begin_transaction(g_m); insert(32, 32, 7, 0); d.to(1); usleep(200000); insert(33, 33, 7, 0); commit_transaction(g_m); });
    d.wait(1); std::thread fourth([&] { begin_transaction(g_m); if (attempt([&] { Row n = old; n.pointer = pointer_null(); n.val = 9; online_update(g_m, ROW_KEY, &old, &n); })) threw++; commit_transaction(g_m); }); fourth.join(); third.join();
    check("12. a write outside a statement waits, and neither is refused", threw, 0); }
  std::vector<std::thread> ts; for (int w = 0; w < 6; w++) ts.emplace_back([&, w] { for (int i = 0; i < 20; i++) one(100 + 20 * w + i, i % 2); }); for (auto& x : ts) x.join();
  check("12. six at once, twenty times each: none refused", threw, 0);
  globals_set_default_isolation_level(READ_COMMITTED); long rows = 0, counted = 0;
  std::thread([&] { for (auto& r : table(&index)) { rows++; if (r.first == 1) counted += r.second.val; } }).join();
  check("12. the rows are there", rows + index, 2 + 5 + 4 + 60); check("12. the counter was missed by none", counted, 1 + 1 + 60);
}

// ---- 13. a transaction inside a transaction, on one thread: TRANSACTION BEGIN ... END ----
struct Inside { void* was; Inside () : was(engine_apart(g_m)) { } ~Inside () { engine_apart_end(g_m, was); } };
static double now_s () { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static long sees (int64_t uid) { Stmt s; s.uid = uid; s.read = true; run(s, BY_U); return s.calls; }
static bool inside_cb (void* u, Pointer* p) {
  Row r; r.pointer = *p; read_row(g_m, &r); if (r.tag != 5) return true; (*(long*)u)++;
  { Inside t; insert(900, 1000 + r.uid, 9, 0); commit_transaction(g_m); insert(900, 3000 + r.uid, 9, 0); }
  Row n = r; n.pointer = pointer_null(); n.val = r.val + 1; online_update(g_m, ROW_KEY, &r, &n); return true;
}
static long fds () { long n = 0; if (DIR* d = opendir("/proc/self/fd")) { while (readdir(d)) n++; closedir(d); } return n; }
static void inside () {
  fresh(); long bad = 0, threw = 0; double t;
  begin_transaction(g_m); insert(1, 1, 5, 0); const int64_t wrote = engine_rows_written();
  { Inside in; check("13. it does not see what its caller has not committed", sees(1), 0); insert(1, 2, 5, 0); check("     and sees its own", sees(2), 1); commit_transaction(g_m); insert(1, 3, 5, 0); }
  check("13. its caller sees its own still, and what the other committed", sees(1) * 100 + sees(2) * 10 + sees(3), 110); check("     and has written what it had written", (long)(engine_rows_written() - wrote), 0);
  rollback_transaction(g_m); other([&] { check("     rolled back, the other's stands", sees(1) * 100 + sees(2) * 10 + sees(3), 10); });
  // what it threw goes on where it stood, and its row with it
  begin_transaction(g_m); try { Inside in; insert(1, 4, 5, 0); throw std::runtime_error("out"); } catch (const std::runtime_error&) { threw++; } insert(1, 4, 5, 1); commit_transaction(g_m); check("13. left by what it threw, its key is free", threw * 10 + sees(4), 11);
  // its caller's row, and its caller's key: told at once
  begin_transaction(g_m); { Stmt s; s.uid = 2; s.add = 7; run(s, BY_U); } insert(1, 5, 5, 0); t = now_s(); std::string said, saidk;
  { Inside in; try { Stmt s; s.uid = 2; s.add = 1; run(s, BY_U); } catch (const std::exception& e) { said = e.what(); } }
  { Inside in; try { insert(1, 5, 5, 0); } catch (const std::exception& e) { saidk = e.what(); } }
  check("13. it wants its caller's row, and its caller's key: told so", said.find("its own caller's hands") != std::string::npos && saidk.find("its own caller's hands") != std::string::npos, 1); check("     at once", now_s() - t < 1, 1);
  commit_transaction(g_m); other([&] { Stmt s; s.uid = 2; s.read = true; run(s, BY_U); check("     and its caller goes on", s.sum * 10 + sees(5), 71); });
  // in the middle of its caller's statement
  long met = 0, sum = 0; begin_transaction(g_m); if (attempt([&] { engine_cursor(g_m, ROW_KEY, &met, inside_cb); })) threw += 100; commit_transaction(g_m);
  other([&] { for (auto& r : table(&bad)) if (r.second.tag == 5) sum += r.second.val; else if (r.second.tag == 9) sum += 1000; }); check("13. in each row of a statement: every row met once, written once", met * 100000 + sum, 300000 + 3000 + 7 + 1 + 3); check("     (nothing was thrown)", threw, 1);
  // three deep, and very often: whoever waits for the outermost's row waits still
  begin_transaction(g_m); { Stmt s; s.uid = 4; s.add = 10; run(s, BY_U); }
  for (int i = 0; i < 1500; i++) { Inside a; if (i % 3 == 0) insert(2, 5000 + i, 6, 0); { Inside b; if (i % 50 == 0) { insert(2, 7000 + i, 6, 0); commit_transaction(g_m); } } if (i % 2) commit_transaction(g_m); }
  std::atomic<bool> through{ false }; std::thread w([&] { begin_transaction(g_m); Stmt s; s.uid = 4; s.add = 100; run(s, BY_U); through = true; commit_transaction(g_m); }); usleep(100000); const bool early = through; commit_transaction(g_m); w.join();
  other([&] { Stmt s; s.uid = 4; s.read = true; run(s, BY_U); check("13. after 3 000 more its row is still its own", early * 1000 + s.sum, 112); long rows = 0; for (auto& r : table(&bad)) rows += r.second.tag == 6; check("     and each stands that was committed", rows, 250 + 30); });
  // a circle by way of another session, which waits for the caller
  begin_transaction(g_m); { Stmt s; s.uid = 4; s.add = 1; run(s, BY_U); } Baton b; int its = 9;
  std::thread x([&] { begin_transaction(g_m); if (attempt([&] { Stmt s; s.uid = 5; s.add = 1; run(s, BY_U); b.to(1); Stmt u; u.uid = 4; u.add = 1; run(u, BY_U); })) threw += 10000; commit_transaction(g_m); });
  b.wait(1); usleep(100000); t = now_s(); { Inside in; its = attempt([&] { Stmt s; s.uid = 5; s.add = 1; run(s, BY_U); }); } const double took = now_s() - t; commit_transaction(g_m); x.join();
  check("13. a circle that goes through its caller is told", its, 1); check("     at once, and the other goes on", took < 1 && threw < 10000, 1);
  // the levels: a snapshot is what it was, and a turn is its caller's
  begin_transaction(g_m); engine_set_isolation(SNAPSHOT); { auto all = [] { Stmt s; s.read = true; run(s, SCAN); return s.sum; }; const long had = all(); { Inside in; insert(1, 60, 5, 1000); commit_transaction(g_m); } const long has = all(); check("13. its caller's SNAPSHOT reads what it read", has - had, 0); } commit_transaction(g_m);
  globals_set_default_isolation_level(SERIALIZABLE); t = now_s(); threw = 0;
  std::thread([&] { begin_transaction(g_m); if (attempt([&] { insert(1, 61, 5, 0); Inside in; sees(1); insert(1, 62, 5, 0); { Inside deeper; insert(1, 63, 5, 0); commit_transaction(g_m); } commit_transaction(g_m); })) threw++; commit_transaction(g_m); engine_thread_end(g_m); }).join();
  std::thread([&] { begin_transaction(g_m); if (attempt([&] { met = sees(61) * 100 + sees(62) * 10 + sees(63); })) threw++; commit_transaction(g_m); engine_thread_end(g_m); }).join(); globals_set_default_isolation_level(READ_COMMITTED);
  check("13. at SERIALIZABLE it runs in its caller's turn", met * 10 + threw, 1110); check("     and waits for none, nor leaves it taken", now_s() - t < 2, 1); check("13. every index with its table", bad, 0);
  // a thread that ends lets go of what the engine keeps for it
  auto many = [] (int n) { for (int i = 0; i < n; i++) std::thread([&] { begin_transaction(g_m); sees(2); if (i % 2) insert(3, 99000, 7, 0); engine_thread_end(g_m); }).join(); };
  many(3); const long some = fds(); many(200); check("13. 200 threads that ended: descriptors they left", fds() - some, 0); other([&] { check("     and rows", sees(99000), 0); });
}

// ---- 14. a full disk ------------------------------------------------------------------------
// The room for a page is taken before the page is written: a row that has none is refused,
// and what is there may be committed. And where a file's writes are refused after all, by a
// filesystem that takes no room ahead, no commit of that process says yes again: through
// 1.2.0 the refusal was cleared by the next seek, and with room again by the COMMIT it stood
static std::atomic<bool> NO_ROOM{ false };       // a write past the data file's end is refused, and nobody said so before
static std::atomic<bool> NO_DISK{ false };       // and every sync there is
static std::atomic<long> REFUSE_AT{ 0 };         // the data file's Nth write from here is
static bool the_data (int fd, struct stat* st) { struct stat d; return !fstat(fd, st) && !stat(DAT.c_str(), &d) && d.st_ino == st->st_ino && d.st_dev == st->st_dev; }
extern "C" ssize_t pwrite (int fd, const void* s, size_t n, off_t at) {
  static auto to = (ssize_t (*) (int, const void*, size_t, off_t))dlsym(RTLD_NEXT, "pwrite");
  struct stat st; if (REFUSE_AT > 0 && the_data(fd, &st) && --REFUSE_AT == 0) { errno = EIO; return -1; }
  if (NO_ROOM && the_data(fd, &st) && at + (off_t)n > st.st_size) { errno = ENOSPC; return -1; }
  return to(fd, s, n, at);
}
extern "C" int fsync (int fd) { static auto to = (int (*) (int))dlsym(RTLD_NEXT, "fsync"); if (NO_DISK) { errno = EIO; return -1; } return to(fd); }
extern "C" int fallocate (int fd, int how, off_t at, off_t n) {
  static auto to = (int (*) (int, int, off_t, off_t))dlsym(RTLD_NEXT, "fallocate");
  if (NO_ROOM) { errno = EOPNOTSUPP; return -1; } return to(fd, how, at, n);
}
static void most (rlim_t n) { struct rlimit l; getrlimit(RLIMIT_FSIZE, &l); l.rlim_cur = n; setrlimit(RLIMIT_FSIZE, &l); }
static int in_a_child (int (*f) ()) { fflush(stdout); const pid_t p = fork(); if (p == 0) { int e = 99; signal(SIGXFSZ, SIG_IGN); std::thread([&] { try { e = f(); } catch (const std::exception& x) { printf("     threw: %s\n", x.what()); } }).join(); fflush(stdout); _exit(e); } int st; waitpid(p, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 255; }
static void again () {                           // the store as the last process left it
  g_m = engine_memory_new(); memory_open(g_m, test_stream(HEX, std::ios::in | std::ios::out), test_stream(DAT, std::ios::in | std::ios::out), 8192); memory_reader_paths(g_m, HEX.c_str(), DAT.c_str()); globals_set_memory(g_m); begin_transaction(g_m);
  attach(&G, "UG", KEYS[0], 640001, 0, 1, nullptr); attach(&U, "UU", KEYS[1], 640002, 1, 1, nullptr); attach(&C, "UC", KEYS[2], 640003, 0, 2, KEYS[3]); attach(&V, "UV", KEYS[4], 640004, 1, 2, KEYS[5]); commit_transaction(g_m);
  if (memory_cut(g_m)) { if (table_cut(g_m, ROW_KEY)) rebuild_indexes(g_m, ROW_KEY, name_indexes, remap); memory_mended(g_m); }
}
static void put_some (int from, int n) { for (int i = 0; i < n; i++) insert(4, from + i, 8, 0); }
static int whole (size_t rows) { long bad = 0; const size_t n = table(&bad).size(); if (n != rows || bad) printf("     %zu rows, not %zu, and %ld indexes that do not agree\n", n, rows, bad); return n != rows || bad; }
static void full () {
  if (journalled()) { printf("ok   14. (a store with a journal: journal-check.cpp)\n"); return; }
  // a file by itself, refused in the middle of a piece, and there is room again
  check("14. a file whose write was refused stands as it did then, and says so ever after", in_a_child([] {
    const std::string path = DAT + ".x"; Zigurat::filestream f(path, std::ios::in | std::ios::out | std::ios::trunc); f.write(std::string(6000, 'a').data(), 6000); f.flush(); most(8192); f.seekp(4096); f.write(std::string(8000, 'b').data(), 8000); f.flush(); const bool told = !f.good();
    most(RLIM_INFINITY); f.clear(); f.seekp(0); f.write("c", 1); f.flush(); f.clear(); f.seekp(1); f.write("d", 1); const bool synced = f.sync_to_disk(); f.close(); std::ifstream i(path, std::ios::binary); const std::string is((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>()); unlink(path.c_str());
    return !told ? 1 : synced ? 2 : is != std::string(4096, 'a') + std::string(4096, 'b') ? 3 : 0; }), 0);
  check("14. a row there is no room for is refused, and what is there is committed", in_a_child([] {
    fresh(); begin_transaction(g_m); put_some(9000, 50); commit_transaction(g_m); struct stat st; stat(DAT.c_str(), &st); most((rlim_t)st.st_size + 3 * 8192); begin_transaction(g_m); long in = 0; try { for (; in < 4000; in++) insert(4, 9100 + in, 8, 0); } catch (const std::exception&) { }
    if (in == 0 || in >= 4000) return 1; commit_transaction(g_m); begin_transaction(g_m); try { put_some(20000, 400); return 2; } catch (const std::exception&) { rollback_transaction(g_m); } most(RLIM_INFINITY); begin_transaction(g_m); put_some(20000, 400); commit_transaction(g_m); return whole((size_t)(450 + in)); }), 0);
  if (mapped_store()) return;                    // (a mapped file is longer than its writes, and its end is no write)
  check("14. a write refused, and room again by the COMMIT: it is refused, and every one after it", in_a_child([] {
    fresh(); begin_transaction(g_m); put_some(9000, 50); commit_transaction(g_m); NO_ROOM = true; begin_transaction(g_m); try { put_some(9100, 400); } catch (const std::exception&) { } NO_ROOM = false;
    std::string said; try { commit_transaction(g_m); return 1; } catch (const std::exception& e) { said = e.what(); rollback_transaction(g_m); } if (said.find("could not be put on the disk") == std::string::npos) return 2;
    begin_transaction(g_m); try { put_some(20000, 1); commit_transaction(g_m); return 3; } catch (const std::exception&) { rollback_transaction(g_m); } return 0; }), 0);
  check("     and the next process has what was committed", in_a_child([] { again(); if (int e = whole(50)) return e; begin_transaction(g_m); put_some(9100, 400); commit_transaction(g_m); return whole(450); }), 0);
  // the data file's Nth write, in the middle of a tree's split maybe: the hexmap stops there too,
  // or the rows' locks were taken off it and nothing said that a tree was cut
  static long nth = 0; static size_t had = 0; long wrongs = 0, met = 0;
  for (size_t many : { 30, 53 }) for (had = many, nth = 1; nth <= 60; nth++) {
    const int e = in_a_child([] { setenv("MVCCS_LOG_INDEX", "0", 1); setenv("MVCCS_DEFER_INDEX", "0", 1); fresh(); begin_transaction(g_m); put_some(9000, (int)had); commit_transaction(g_m);
      bool threw = false; begin_transaction(g_m); REFUSE_AT = nth; try { put_some(9100, 2); } catch (const std::exception&) { threw = true; } const bool was = REFUSE_AT <= 0; REFUSE_AT = 0;
      try { if (!threw) { commit_transaction(g_m); if (was) return 1; } } catch (const std::exception&) { threw = true; } if (threw) rollback_transaction(g_m); return was ? 2 : 0; });
    if (e == 0) break;
    met++; wrongs += e != 2 || in_a_child([] { again(); return whole(had); }) != 0; }
  check("14. refused at one write and another of an INSERT: the next process has it whole", wrongs, 0); check("     (writes there were)", met > 60, 1);
  check("14. a TRUNCATE the disk refuses says so", in_a_child([] {
    fresh(); begin_transaction(g_m); put_some(9000, 50); commit_transaction(g_m); begin_transaction(g_m); for (int i = 0; i < 30; i++) { Stmt s; s.uid = 9000 + i; s.del = true; run(s, BY_U); } commit_transaction(g_m);
    NO_DISK = true; begin_transaction(g_m); try { truncate_table(g_m, ROW_KEY, name_indexes, remap); return 1; } catch (const std::exception& e) { rollback_transaction(g_m); return strstr(e.what(), "cannot be truncated") ? 0 : 2; } }), 0);
  check("     and the next process has the rows that are left", in_a_child([] { again(); return whole(20); }), 0);
}

struct Section { const char* name; void (*run) (); };
static const Section SECTIONS[] = { { "pairs", pairs }, { "lost", lost }, { "chains", chains }, { "counters", counters }, { "twins", twins }, { "refused", refused }, { "begun-inside", begun_inside }, { "readers", readers }, { "outside", outside }, { "circles", circles }, { "queue", queue }, { "turns", turns }, { "inside", inside }, { "full", full } };
static const size_t N = sizeof SECTIONS / sizeof *SECTIONS;

int main (int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  const std::string base = "/tmp/mvccs-update-" + std::to_string(getpid()) + "-"; std::map<pid_t, size_t> going; std::map<size_t, int> ended; int red = 0;
  for (size_t i = 0; i < N; i++) {
    if (argc > 1 && std::string(argv[1]) != SECTIONS[i].name) continue;
    fflush(stdout); pid_t p = fork();
    if (p == 0) {
      const std::string b = base + SECTIONS[i].name; HEX = b + "-hexmap.bin"; DAT = b + "-data.bin";
      if (freopen((b + ".out").c_str(), "w", stdout) == nullptr) _exit(2);
      setvbuf(stdout, nullptr, _IOLBF, 0); alarm(150); SECTIONS[i].run(); fflush(stdout); _exit(failures != 0);
    }
    going[p] = i;
  }
  while (!going.empty()) { int st; pid_t p = wait(&st); if (p < 0) break; ended[going[p]] = st; going.erase(p); }
  for (auto& e : ended) {
    const std::string b = base + SECTIONS[e.first].name;
    if (FILE* f = fopen((b + ".out").c_str(), "r")) { char line[512]; while (fgets(line, sizeof line, f)) fputs(line, stdout); fclose(f); }
    for (const char* x : { ".out", "-hexmap.bin", "-data.bin" }) remove((b + x).c_str());
    if (!WIFEXITED(e.second)) printf("FAIL %s ended by signal %d\n", SECTIONS[e.first].name, WTERMSIG(e.second));
    if (!WIFEXITED(e.second) || WEXITSTATUS(e.second) != 0) red++;
  }
  printf(red ? "two sessions and one row: RED\n" : "two sessions and one row: all green\n");
  return red != 0;
}
