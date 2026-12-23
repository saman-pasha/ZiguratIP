// A READ OF A RANGE THROUGH A TREE, and what may happen under it (mvccs-lib
// .cicili, "A WALK AND THE SPLIT UNDER IT"). A cursor gives the guard back
// around its callback, and in that window a writer -- another session, or the
// callback itself -- splits the node the walk stands in. Through 1.0.10 the
// upper half of it was then passed by, and the walk said nothing.
//
// Three indexes stand on the table: a unique one on its id, which is a tree
// always, a plain one on GRP, which is a tree with MVCCS_LOG_INDEX=0, and a
// composite of two levels. The nodes are as small as they come (two to four
// keys), so nearly every insert splits one.
//
//   range_check             every section
//   range_check SECTION     one of them
//
// STORE_MAP=1 for the mapped store, MVCCS_LOG_INDEX=0 for trees alone.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>
#include "engine.hpp"
#include "filestream.hpp"
#include "mapstream.hpp"
#include "zexception.hpp"

static std::string HEX, DAT;
static Zigurat::binarystream* open_store (const std::string& path) {
  const std::ios_base::openmode mode = std::ios::in | std::ios::out | std::ios::trunc;
  const char* env = getenv("STORE_MAP");
  if (env && env[0] == '1') return new Zigurat::mapstream(path, mode);
  return new Zigurat::filestream(path, mode);
}

static uint8_t ROW_KEY[20] = { 42,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 };
static uint8_t KEYS[4][20] = {
  { 43,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 }, { 44,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 },
  { 45,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 }, { 46,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 } };
static BTreeIndex U, G, C;                       // id, unique; grp; (grp, tag)
static Memory* g_m;

struct Row : public BaseTable {
  int64_t id = 0, grp = 0, tag = 0, val = 0;
  int64_t pack_size () override { return 32; }
  void pack (Zigurat::binarystream& io) override { io.write_std_long(id); io.write_std_long(grp); io.write_std_long(tag); io.write_std_long(val); }
  void unpack (Zigurat::binarystream& io) override { io.read_std_long(id); io.read_std_long(grp); io.read_std_long(tag); io.read_std_long(val); }
  void map (void*) override { int64_t c[2] = { grp, tag }; bt_map(&U, id, pointer.address); bt_map(&G, grp, pointer.address); bt_map_multi(&C, c, pointer.address); }
  void unmap (void*) override { int64_t c[2] = { grp, tag }; bt_unmap(&U, id, pointer.address); bt_unmap(&G, grp, pointer.address); bt_unmap_multi(&C, c, pointer.address); }
};

static void attach (BTreeIndex* x, const char* name, uint8_t* key, int64_t cat, int64_t uniq, int64_t levels, uint8_t* dep) {
  x->m = g_m; x->name = name; x->hash_key = intern_key(key); x->table_key = ROW_KEY;
  x->catalogue_id = cat; x->is_unique = uniq; x->branching_factor = 3; x->min_degree = 2; x->max_degree = 4;
  x->root_address = -1; x->record_pointer = pointer_null(); x->levels = levels;
  x->is_dependent = 0; x->dep_hash_key = dep ? intern_key(dep) : nullptr;
  bt_select_record(x);
}
static void fresh () {
  if (g_m) { try { rollback_transaction(g_m); } catch (...) {} engine_memory_delete(g_m); }
  remove(HEX.c_str()); remove(DAT.c_str());
  g_m = engine_memory_new();
  memory_open(g_m, open_store(HEX), open_store(DAT), 8192);
  memory_reader_paths(g_m, HEX.c_str(), DAT.c_str());
  globals_set_memory(g_m);
  begin_transaction(g_m);
  attach(&U, "RU", KEYS[0], 650001, 1, 1, nullptr);
  attach(&G, "RG", KEYS[1], 650002, 0, 1, nullptr);
  attach(&C, "RC", KEYS[2], 650003, 0, 2, KEYS[3]);
  commit_transaction(g_m);
}
static void name_indexes (void*) { trunc_index(&U); trunc_index(&G); trunc_index(&C); }
static void remap (void* mm, Pointer* p) { Row r; r.pointer = *p; read_row((Memory*)mm, &r); r.map(nullptr); }

// A CASE OF ITS OWN THREAD: a thread keeps its own view of the two files for
// as long as it lives, and every case here has a store of its own
template <typename F> static void apart (F f) {
  std::exception_ptr threw;
  std::thread t([&] { try { f(); } catch (...) { threw = std::current_exception(); try { rollback_transaction(g_m); } catch (...) {} } });
  t.join(); if (threw) std::rethrow_exception(threw);
}
// another session's transaction, begun and over in the caller's window
template <typename F> static void other (F f) { std::thread t([&] { begin_transaction(g_m); f(); commit_transaction(g_m); }); t.join(); }
static void vacuum_beside () { other([] { truncate_table(g_m, ROW_KEY, name_indexes, remap); }); }

static const char* const LEVEL[5] = { "READ UNCOMMITTED", "READ COMMITTED", "REPEATABLE READ", "SNAPSHOT", "SERIALIZABLE" };
static IsolationLevel level_of (int i) { static const IsolationLevel l[5] = { READ_UNCOMMITTED, READ_COMMITTED, REPEATABLE_READ, SNAPSHOT, SERIALIZABLE }; return l[i]; }

static int failures = 0;
static void check (const std::string& what, long got, long want) {
  if (got == want) printf("ok   %-92s %ld\n", what.c_str(), got);
  else { printf("FAIL %-92s got %ld want %ld\n", what.c_str(), got, want); failures++; }
}

static Row insert (int64_t id, int64_t grp, int64_t tag, int64_t val = 0) {
  Row r; r.id = id; r.grp = grp; r.tag = tag; r.val = val; online_insert(g_m, ROW_KEY, &r); return r;
}

// ---- a walk, and what its callback does to the tree under it ---------------
struct Walk {
  std::map<int64_t, long> handed; long calls = 0, cap = 2000;
  std::function<void (Row&)> then;
};
static bool walk_cb (void* u, Pointer* p) {
  Walk& w = *(Walk*)u; Row r; r.pointer = *p; read_row(g_m, &r);
  w.handed[r.id]++; w.calls++;
  if (w.then) w.then(r);
  return w.calls < w.cap;
}
typedef std::function<bool (BTreeIndex*)> Below;
static bool below_cb (void* u, BTreeIndex* d) { return (*(Below*)u)(d); }

enum Kind { ALL, NE, LT, LE, GT, GE, EQ, KINDS };
static const char* const KIND[KINDS] = { "all of it", "<>", "<", "<=", ">", ">=", "=" };
static bool in_kind (Kind how, int64_t key, int64_t k) {
  switch (how) { case ALL: return true; case NE: return key != k; case LT: return key < k; case LE: return key <= k; case GT: return key > k; case GE: return key >= k; default: return key == k; }
}
static void range (BTreeIndex* x, Kind how, int64_t k, Walk& w) {
  switch (how) {
    case ALL: bt_cursor_rows_deep(x, &w, walk_cb); break;
    case NE: bt_cursor_not_equal(x, k, &w, walk_cb); break;
    case LT: bt_cursor_less_than(x, k, &w, walk_cb); break;
    case LE: bt_cursor_less_than_equal(x, k, &w, walk_cb); break;
    case GT: bt_cursor_greater_than(x, k, &w, walk_cb); break;
    case GE: bt_cursor_greater_than_equal(x, k, &w, walk_cb); break;
    default: { int64_t ks[1] = { k }; bt_cursor_equal_multi(x, ks, &w, walk_cb); }
  }
}

// ROWS stood before the walk: ids 10, 20 ...; group i % 3; the tag is the id
static const int64_t ROWS = 60;
static void rows () {
  fresh(); begin_transaction(g_m);
  for (int64_t i = 1; i <= ROWS; i++) insert(10 * i, i % 3, 10 * i);
  commit_transaction(g_m);
}
// where a walk goes: the unique tree, the plain index, the composite whole, and
// the lower level of one of its keys, as a WHERE of two columns is compiled
enum Road { BY_ID, BY_GRP, DEEP, LOWER, ROADS };
static const char* const ROAD[ROADS] = { "the unique index", "the plain index", "the composite", "a composite's lower column" };
static int64_t road_key (Road r, int64_t id) { return r == BY_GRP ? id / 10 % 3 : id; }

// one walk, its callback handed to THEN at each row; how many of the rows that
// stood before it, and are in it, were not handed exactly once
static long run (Road road, Kind how, int level, int64_t k, Walk& w, long& strangers) {
  begin_transaction(g_m); engine_set_isolation(level_of(level));
  if (road == DEEP) bt_cursor_rows_deep(&C, &w, walk_cb);
  else if (road == LOWER) { Below d = [&] (BTreeIndex* x) { range(x, how, k, w); return true; }; bt_cursor_equal_dep(&C, 1, &d, below_cb); }
  else range(road == BY_ID ? &U : &G, how, k, w);
  commit_transaction(g_m);
  long wrong = 0; strangers = 0;
  for (int64_t i = 1; i <= ROWS; i++) {
    const int64_t id = 10 * i; const bool in = in_kind(how, road_key(road, id), k) && (road != LOWER || i % 3 == 1);
    const auto it = w.handed.find(id);
    if ((it == w.handed.end() ? 0 : it->second) != (in ? 1 : 0)) wrong++;
  }
  for (const auto& h : w.handed) if (h.first % 10 || h.first > 10 * ROWS) strangers += h.second;
  return wrong;
}

// a row put where the walk has not been yet or has, turn about: 7 is prime to 61
struct Put { int64_t n = 0; void operator() () { const int64_t j = n * 7 % (ROWS + 1); insert(10 * j + 1 + n / (ROWS + 1), 1, 10 * j + 1 + n / (ROWS + 1)); n++; } };

static void splits (bool own) {
  for (int road = 0; road < ROADS; road++) {
    long wrong = 0, seen = 0, walks = 0, endless = 0;
    for (int how = 0; how < KINDS; how++) {
      if (road == DEEP && how) break;
      for (int level = 0; level < 5; level++) apart([&] {
        rows(); Walk w; Put put; long strangers;
        w.then = [&] (Row&) { if (own) { put(); put(); } else other([&] { put(); put(); }); };
        const int64_t k = road == BY_GRP ? 1 : how == EQ ? 310 : 250;
        const long bad = run((Road)road, (Kind)how, level, k, w, strangers);
        if (bad) printf("     %s, %s, %s: %ld of the rows that stood there not handed once\n", ROAD[road], KIND[how], LEVEL[level], bad);
        wrong += bad; walks++;
        // what another session commits meanwhile is READ UNCOMMITTED's to see
        if (own || level) { if (strangers) printf("     %s, %s, %s: %ld rows made since it began\n", ROAD[road], KIND[how], LEVEL[level], strangers); seen += strangers; }
        if (w.calls >= w.cap) endless++;
      });
    }
    const std::string t = std::string(ROAD[road]) + (own ? ", its own inserts splitting it" : ", another session's");
    check(t + ": rows of " + std::to_string(walks) + " walks not handed once", wrong, 0);
    check(t + ": rows made since the walk began", seen, 0);
    check(t + ": walks with no end", endless, 0);
  }
}
static void s_own () { splits(true); }
static void s_beside () { splits(false); }

// UPDATE t SET id = id + 1000 WHERE id >= 200, through the index on id: the
// statement moves every row it meets to where it has not been
static void s_move () {
  for (int level = 0; level < 5; level++) apart([&] {
    rows(); Walk w; long written = 0;
    w.then = [&] (Row& r) { Row n = r; n.pointer = pointer_null(); n.id = r.id + 1000; const int64_t b = engine_rows_written(); online_update(g_m, ROW_KEY, &r, &n); written += engine_rows_written() - b; };
    begin_transaction(g_m); engine_set_isolation(level_of(level)); range(&U, GE, 200, w); commit_transaction(g_m);
    check(std::string("an UPDATE that moves its own key, ") + LEVEL[level] + ": rows written", written, 41);
    check("     and its body run once a row", w.calls, 41);
  });
}

// a statement that inserts into the table it reads, one row for each it meets,
// above where it stands: it works on what was there when it began. By a scan
// as well; and with a COMMIT in its loop, on a connection whose level is
// SNAPSHOT, where the commit begins another transaction and another moment
// (not at READ UNCOMMITTED, which is shown whatever is committed as it goes)
static void s_feeds () {
  for (int how = 0; how < 3; how++) for (int level = how == 2 ? 1 : 0; level < 5; level++) apart([&] {
    rows(); Walk w; int64_t n = 0;
    if (how == 2) globals_set_default_isolation_level(level_of(level));
    w.then = [&] (Row& r) { insert(r.id + 100000 + 10000 * (r.id / 100000), 1, r.id); if (how == 2 && ++n % 5 == 0) commit_transaction(g_m); };
    begin_transaction(g_m); engine_set_isolation(level_of(level));
    if (how == 1) engine_cursor(g_m, ROW_KEY, &w, walk_cb); else range(&U, GE, 0, w);
    commit_transaction(g_m); globals_set_default_isolation_level(READ_COMMITTED);
    check(std::string(how == 1 ? "a scan that inserts a row for each it meets, " : how == 2 ? "a range that does, and commits, " : "a range that inserts a row for each it meets, ") + LEVEL[level], w.calls, ROWS);
  });
}

// a composite key's lower tree grows a new root, and the walk that comes to it
// later, or goes back to it, has the old one
static void s_root () {
  auto table = [] { fresh(); begin_transaction(g_m); insert(1, 1, 0); for (int64_t i = 0; i < 40; i++) insert(100 + i, 2, 10 * i); commit_transaction(g_m); };
  apart([&] { table(); Walk w; bool did = false; w.then = [&] (Row&) { if (!did) { did = true; for (int64_t i = 0; i < 40; i++) insert(1000 + i, 2, 10000 + i); } };
    begin_transaction(g_m); bt_cursor_rows_deep(&C, &w, walk_cb); commit_transaction(g_m);
    check("a composite walked whole, rows put under a later key as it begins: handed", w.calls, 41); });
  apart([&] { table(); Walk first, eq, all; first.then = [&] (Row&) { other([] { for (int64_t i = 0; i < 40; i++) insert(1000 + i, 2, 10000 + i); }); };
    Below d = [&] (BTreeIndex* x) { range(x, EQ, 0, first); range(x, EQ, 390, eq); range(x, GE, 0, all); return true; };
    begin_transaction(g_m); bt_cursor_equal_dep(&C, 2, &d, below_cb); commit_transaction(g_m);
    check("a lower column asked twice, its tree grown between: the second row found", eq.calls, 1);
    check("     and a range over it after that", all.calls, 40); });
}

// a TRUNCATE moves the index in a walk's window; what this transaction deletes
// after it is marked in the new tree alone
static void s_vacuum () {
  for (int level = 0; level < 5; level++) apart([&] {
    rows(); Walk w; bool did = false;
    w.then = [&] (Row& r) { if (did) return; did = true; vacuum_beside(); Walk d; d.then = [] (Row& q) { online_delete(g_m, &q); }; range(&U, EQ, 300, d); (void)r; };
    begin_transaction(g_m); engine_set_isolation(level_of(level)); range(&U, GE, 100, w); commit_transaction(g_m);
    check(std::string("a TRUNCATE in the walk's window, then a row deleted, ") + LEVEL[level] + ": the row handed", w.handed.count(300) ? 1 : 0, 0);
    check("     and the others once each", w.calls, 50);
  });
  long wrong = 0, strangers;
  for (int level = 0; level < 5; level++) apart([&] {
    rows(); Walk w; Put put; w.then = [&] (Row&) { if (w.calls % 7 == 3) vacuum_beside(); other([&] { put(); put(); }); };
    wrong += run(BY_ID, GE, level, 100, w, strangers);
  });
  check("TRUNCATEs and splits in one walk's windows, five levels: rows not handed once", wrong, 0);
}

// TRUNCATE takes a row's dead version, another row has its place, and the first
// row still names it (reference_address)
static void add (int64_t id, int64_t d) { Walk w; w.then = [&] (Row& r) { Row n = r; n.pointer = pointer_null(); n.val += d; online_update(g_m, ROW_KEY, &r, &n); }; range(&U, EQ, id, w); }
static std::map<int64_t, std::vector<int64_t>> table_now () {
  std::map<int64_t, std::vector<int64_t>> v;
  other([&] { Walk w; w.then = [&] (Row& r) { v[r.id].push_back(r.val); }; engine_cursor(g_m, ROW_KEY, &w, walk_cb); });
  return v;
}
static void s_stranger () {
  for (int how = 0; how < 2; how++) apart([&] {
    fresh();
    other([] { insert(1, 0, 0, 100); }); other([] { add(1, 1); }); vacuum_beside(); other([] { insert(2, 0, 0, 200); });
    Walk w; bool did = false;
    w.then = [&] (Row& r) {
      if (!did) { did = true; other([] { add(2, 7); }); other([&] { engine_set_isolation(REPEATABLE_READ); Walk q; range(&U, EQ, 1, q); }); }
      Row n = r; n.pointer = pointer_null(); n.val += 1000; online_update(g_m, ROW_KEY, &r, &n);
    };
    begin_transaction(g_m);
    if (how) engine_cursor(g_m, ROW_KEY, &w, walk_cb); else range(&U, GE, 0, w);
    commit_transaction(g_m);
    auto v = table_now();
    const std::string by = how ? ", by a scan" : ", by an index";
    check("a row whose old version's place is another's, both updated" + by + ": the first", v[1].size() == 1 ? v[1][0] : -1, 1101);
    check("     the other", v[2].size() == 1 ? v[2][0] : -1, 1207);
  });
}

// an index dropped, and a key taken out, in a walk's window
static void s_dropped () {
  apart([&] { rows(); Walk w; bool did = false; long threw = 0; w.then = [&] (Row&) { if (!did) { did = true; other([] { bt_drop_storage(&U, g_m); }); } };
    begin_transaction(g_m); try { range(&U, GE, 100, w); } catch (const std::exception& e) { printf("     %s\n", e.what()); threw++; } commit_transaction(g_m);
    check("an index dropped in a walk's window ends the walk quietly", threw, 0); });
  if (const char* e = getenv("MVCCS_LOG_INDEX"); !e || e[0] != '0') { printf("     (a key taken out: the plain index is a log here)\n"); return; }
  // what another key's new entries fall on is the allocator's to say: from one
  // entry to sixteen, and one of them takes the place the walk goes to next
  long twice = 0, seven = 0;
  for (int n = 1; n <= 16; n++) apart([&] {
    fresh(); other([] { insert(500, 5, 0); insert(700, 7, 0); }); other([] { insert(701, 7, 1); insert(702, 7, 2); });
    other([] { for (int64_t i = 1; i < 10; i++) insert(500 + i, 5, i); });
    Walk w; bool did = false;
    w.then = [&] (Row&) { if (did) return; did = true;
      other([] { bt_unmap_key(&G, 5); }); other([&] { for (int64_t i = 0; i < n; i++) insert(710 + i, 7, 100 + i); }); };
    begin_transaction(g_m); range(&G, ALL, 0, w); commit_transaction(g_m);
    for (auto& h : w.handed) { if (h.second != 1) twice++; if (h.first >= 700 && h.first < 703) seven++; }
  });
  check("the key in hand taken out in its window, 16 times: rows handed twice", twice, 0);
  check("     and the next key's, three a time", seven, 48);
  apart([&] {
    fresh(); other([] { for (int64_t i = 0; i < 10; i++) insert(500 + i, 5, i); insert(600, 6, 0); insert(700, 7, 0); });
    Walk w; bool did = false; w.then = [&] (Row&) { if (!did) { did = true; other([] { bt_unmap_key(&G, 6); }); } };
    begin_transaction(g_m); range(&G, ALL, 0, w); commit_transaction(g_m);
    check("another key taken out in the window: rows handed", w.calls, 11);
  });
}

// writers at random beside walks of every kind; what nobody touches is handed once
static void s_stress () {
  rows(); std::atomic<bool> stop(false); std::atomic<long> made(0), threw(0); std::vector<std::thread> ws;
  const char* e = getenv("RANGE_SECONDS"); const double seconds = e ? atof(e) : 3;
  for (int t = 0; t < 3; t++) ws.emplace_back([&, t] {
    unsigned seed = 77 + t; int64_t n = 0;
    while (!stop) try {
      begin_transaction(g_m);
      // among the ids that stand, each writer's its own; taken again after a TRUNCATE
      for (int i = 0; i < 3; i++) { const int64_t id = 10 * (rand_r(&seed) % (ROWS + 1)) + 1 + 3 * t + n++ % 3;
        Row r = insert(id, rand_r(&seed) % 3, id); if (rand_r(&seed) % 3) online_delete(g_m, &r); }
      if (rand_r(&seed) % 4) commit_transaction(g_m); else rollback_transaction(g_m);
      made++;
    } catch (const std::exception&) { threw++; try { rollback_transaction(g_m); } catch (...) {} }
  });
  ws.emplace_back([&] { while (!stop) { try { begin_transaction(g_m); truncate_table(g_m, ROW_KEY, name_indexes, remap); commit_transaction(g_m); } catch (const std::exception&) { try { rollback_transaction(g_m); } catch (...) {} } usleep(30000); } });
  long walks = 0, wrong = 0, strangers, refused = 0; unsigned seed = 5;
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds((long)(seconds * 1000));
  while (std::chrono::steady_clock::now() < end) {
    const int road = rand_r(&seed) % ROADS, how = road == DEEP ? 0 : rand_r(&seed) % KINDS, level = rand_r(&seed) % 5;
    Walk w; w.cap = 1000000; if (rand_r(&seed) % 2) w.then = [] (Row&) { std::this_thread::yield(); };
    try {
      const long bad = run((Road)road, (Kind)how, level, road == BY_GRP ? 1 : 250, w, strangers);
      if (bad) printf("     %s, %s, %s: %ld wrong\n", ROAD[road], KIND[how], LEVEL[level], bad);
      wrong += bad; walks++;
    } catch (const std::exception& x) { refused++; if (!strstr(x.what(), "roll back and try again") && !strstr(x.what(), "timeout")) { printf("     %s\n", x.what()); wrong++; } try { rollback_transaction(g_m); } catch (...) {} }
  }
  stop = true; for (auto& t : ws) t.join();
  printf("     %ld walks, %ld refused, beside %ld transactions\n", walks, refused, (long)made);
  check("writers, rollbacks and TRUNCATEs at random: rows nobody touched not handed once", wrong, 0);
}

static const struct { const char* name; void (*run) (); } SECTIONS[] = {
  { "own", s_own }, { "beside", s_beside }, { "move", s_move }, { "feeds", s_feeds }, { "root", s_root }, { "vacuum", s_vacuum }, { "stranger", s_stranger }, { "dropped", s_dropped }, { "stress", s_stress } };

int main (int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  const std::string base = "/tmp/mvccs-range-" + std::to_string(getpid()); HEX = base + "-hexmap.bin"; DAT = base + "-data.bin";
  int ran = 0;
  for (const auto& s : SECTIONS) if (argc < 2 || !strcmp(argv[1], s.name)) {
    printf("-- %s\n", s.name); ran++;
    try { if (!strcmp(s.name, "stress")) apart(s.run); else s.run(); } catch (const std::exception& e) { printf("FAIL %s: %s\n", s.name, e.what()); failures++; try { rollback_transaction(g_m); } catch (...) {} }
  }
  remove(HEX.c_str()); remove(DAT.c_str());
  if (!ran) { printf("no such section\n"); return 2; }
  printf("%s: %d failure(s)\n", failures ? "range_check: RED" : "range_check: all green", failures);
  return failures ? 1 : 0;
}
