// ROWS AN OLDER RELEASE DOUBLED (mvccs-lib.cicili, the section of that name): a
// row in two live versions, which two sessions that updated it at once left
// through 1.0.8, and rows that share a UNIQUE key, which two that inserted it did.
//
// This engine makes neither, so the store is GOLDEN: 1.0.8 wrote it, by this file
// compiled with -DFORK_SEED against that release (golden/README). Every check
// works on a copy.
//
//   fork_check               every section
//   fork_check NAME ...      those (SECTIONS, below)
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <sys/mman.h>
#include <thread>
#include <sys/wait.h>
#include <time.h>
#include <tuple>
#include <unistd.h>
#include <vector>
#include "engine.hpp"
#include "mapstream.hpp"
#include "zexception.hpp"

static const int64_t PAGE = 8192;
static std::string HEX, DAT;
static Memory* g_m;
// one table with plain indexes alone, and one whose name is UNIQUE
static uint8_t A_KEY[20] = { 12,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 }, B_KEY[20] = { 13,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 };
static uint8_t KEYS[4][20] = { { 13,5,7 }, { 14,5,7 }, { 15,5,7 }, { 16,5,7 } };
static BTreeIndex AI, AV, BI, BN;
static int FRESH = 0;                            // indexes a store said it met for the first time
struct Row : public BaseTable {
  int64_t id = 0, name = 0, val = 0;
  int64_t pack_size () override { return 24; }
  void pack (Zigurat::binarystream& io) override { io.write_std_long(id); io.write_std_long(name); io.write_std_long(val); }
  void unpack (Zigurat::binarystream& io) override { io.read_std_long(id); io.read_std_long(name); io.read_std_long(val); }
};
struct A : public Row {
  static const uint8_t* key () { return A_KEY; }
  void map (void*) override { bt_map(&AI, id, pointer.address); bt_map(&AV, val, pointer.address); }
  void unmap (void*) override { bt_unmap(&AI, id, pointer.address); bt_unmap(&AV, val, pointer.address); }
};
struct B : public Row {
  static const uint8_t* key () { return B_KEY; }
  void map (void*) override { bt_map(&BI, id, pointer.address); bt_map(&BN, name, pointer.address); }
  void unmap (void*) override { bt_unmap(&BI, id, pointer.address); bt_unmap(&BN, name, pointer.address); }
};
static void attach (BTreeIndex* x, const char* n, const uint8_t* table, uint8_t* key, int64_t cat, int64_t uniq, int64_t levels = 1, uint8_t* dep = nullptr) {
  x->m = g_m; x->name = n; x->hash_key = intern_key(key); x->table_key = table; x->catalogue_id = cat; x->is_unique = uniq; x->branching_factor = 9;
  x->min_degree = 8; x->max_degree = 16; x->root_address = -1; x->record_pointer = pointer_null(); x->levels = levels; x->is_dependent = 0; x->dep_hash_key = dep ? intern_key(dep) : nullptr; FRESH += bt_select_record(x);
}
static void open_store (bool fresh) {
  const std::ios_base::openmode mode = std::ios::in | std::ios::out | (fresh ? std::ios::trunc : (std::ios_base::openmode)0);
  g_m = engine_memory_new(); memory_open(g_m, new Zigurat::mapstream(HEX, mode), new Zigurat::mapstream(DAT, mode), PAGE); memory_reader_paths(g_m, HEX.c_str(), DAT.c_str()); globals_set_memory(g_m);
  begin_transaction(g_m); attach(&AI, "A_ID", A_KEY, KEYS[0], 640001, 0); attach(&AV, "A_VAL", A_KEY, KEYS[1], 640002, 0); attach(&BI, "B_ID", B_KEY, KEYS[2], 640003, 0); attach(&BN, "B_NAME", B_KEY, KEYS[3], 640004, 1); commit_transaction(g_m);
}
typedef std::tuple<int64_t, int64_t, int64_t> Key;
typedef std::multiset<Key> Rows;
template <typename T> struct Shim { std::function<bool (T&)> f; static bool call (void* u, Pointer* p) { T r; r.pointer = *p; read_row(g_m, &r); return ((Shim*)u)->f(r); } };
template <typename T> static void scan (std::function<bool (T&)> f) { Shim<T> s{ f }; engine_cursor(g_m, T::key(), &s, &Shim<T>::call); }
template <typename T> static void by (BTreeIndex* x, int64_t k, std::function<bool (T&)> f) { Shim<T> s{ f }; int64_t ks[1] = { k }; bt_cursor_equal_multi(x, ks, &s, &Shim<T>::call); }
template <typename T> static Rows table () { Rows r; scan<T>([&] (T& t) { r.insert(Key(t.id, t.name, t.val)); return true; }); return r; }
template <typename T> static void insert (int64_t id, int64_t name, int64_t val) { T r; r.id = id; r.name = name; r.val = val; online_insert(g_m, T::key(), &r); }
template <typename T> static void set (BTreeIndex* x, int64_t id, int64_t name, int64_t val) { by<T>(x, id, [&] (T& r) { T n = r; n.pointer = pointer_null(); if (name) n.name = name; if (val) n.val = val; online_update(g_m, T::key(), &r, &n); return true; }); }

#ifdef FORK_SEED
// ---- what 1.0.8 is run for ------------------------------------------------------------
static void begin () { begin_transaction(g_m); }
static void commit () { commit_transaction(g_m); }
// FIRST and SECOND at once: the second waits for the first, and writes on what it had read
static void both (std::function<void ()> first, std::function<void ()> second) {
  begin(); first(); std::thread t([&] { begin(); second(); commit(); }); usleep(60000); commit(); t.join();
}
template <typename T> static void idx (void*);
template <> void idx<A> (void*) { trunc_index(&AI); trunc_index(&AV); }
template <> void idx<B> (void*) { trunc_index(&BI); trunc_index(&BN); }
template <typename T> static void remap (void* mm, Pointer* p) { T r; r.pointer = *p; read_row((Memory*)mm, &r); r.map(nullptr); }
int main (int argc, char** argv) {
  HEX = std::string(argv[1]) + "-hexmap.bin"; DAT = std::string(argv[1]) + "-data.bin"; open_store(true);
  // rows that are what they should be, updated and vacuumed over and over, so that
  // many of them name an address some other row has now
  begin(); for (int i = 100; i < 400; i++) insert<A>(i, i, 1); commit(); srand(7);
  for (int c = 0; c < 6; c++) { for (int k = 0; k < 15; k++) { begin(); for (int i = 0; i < 10; i++) set<A>(&AI, 100 + rand() % 300, 0, 2 + c * 100 + k); commit(); } if (c < 5) { begin(); truncate_table(g_m, A_KEY, &idx<A>, &remap<A>); commit(); } }
  begin(); for (int i = 1; i <= 8; i++) insert<A>(i, i, 10); commit();
  both([] { set<A>(&AI, 1, 0, 11); }, [] { set<A>(&AI, 1, 1001, 0); });                       // 1: twice
  both([] { set<A>(&AI, 2, 0, 21); }, [] { set<A>(&AI, 2, 1002, 0); });                       // 2: and then the first of them again, alone
  begin(); by<A>(&AV, 21, [] (A& r) { A n = r; n.pointer = pointer_null(); n.val = 22; online_update(g_m, A_KEY, &r, &n); return true; }); commit();
  both([] { set<A>(&AI, 3, 0, 31); }, [] { set<A>(&AI, 3, 1003, 0); });                       // 3: and then both, by one UPDATE
  begin(); set<A>(&AI, 3, 0, 33); commit();
  both([] { set<A>(&AI, 4, 0, 41); by<A>(&AV, 41, [] (A& r) { A n = r; n.pointer = pointer_null(); n.val = 42; online_update(g_m, A_KEY, &r, &n); return true; }); }, [] { set<A>(&AI, 4, 1004, 0); });   // 4: one of them wrote it twice
  begin(); set<A>(&AI, 5, 0, 51);                                                                 // 5: three sessions
  { std::thread t([] { begin(); set<A>(&AI, 5, 1005, 0); commit(); }), u([] { usleep(20000); begin(); set<A>(&AI, 5, 2005, 0); commit(); }); usleep(90000); commit(); t.join(); u.join(); }
  both([] { set<A>(&AI, 6, 0, 61); }, [] { set<A>(&AI, 6, 1006, 0); });                       // 6: and then one deleted
  begin(); by<A>(&AV, 61, [] (A& r) { online_delete(g_m, &r); return true; }); commit();
  begin(); set<A>(&AI, 7, 0, 71); commit(); begin(); set<A>(&AI, 7, 0, 72); commit();             // 7: one session, twice
  // names: 1 changed by two sessions to two names; 2 and 3, 4 and 5 inserted under one at once
  begin(); insert<B>(1, 1, 1); insert<B>(9, 9, 9); commit();
  both([] { set<B>(&BI, 1, 201, 0); }, [] { set<B>(&BI, 1, 202, 0); });
  both([] { insert<B>(2, 77, 1); }, [] { insert<B>(3, 77, 2); }); both([] { insert<B>(4, 78, 1); }, [] { insert<B>(5, 78, 2); });
  begin(); for (auto& k : table<A>()) if (std::get<0>(k) < 100) printf("A id %ld name %ld val %ld\n", (long)std::get<0>(k), (long)std::get<1>(k), (long)std::get<2>(k)); for (auto& k : table<B>()) printf("B id %ld name %ld val %ld\n", (long)std::get<0>(k), (long)std::get<1>(k), (long)std::get<2>(k)); commit();
  fflush(stdout); _exit(0);
}
#else

// the machine's clock, some seconds off
static std::atomic<long> OFF{ 0 };
extern "C" int clock_gettime (clockid_t which, struct timespec* t) noexcept {
  static auto to = (int (*) (clockid_t, struct timespec*))dlsym(RTLD_NEXT, "clock_gettime");
  const int e = to(which, t); if (which == CLOCK_REALTIME) t->tv_sec += OFF; return e;
}
static int failures = 0;
static void check (const std::string& what, long got, long want) {
  if (got == want) printf("ok   %-92s %ld\n", what.c_str(), got); else { printf("FAIL %-92s got %ld want %ld\n", what.c_str(), got, want); failures++; }
}
static void check (const std::string& what, const std::string& got, const std::string& want) { check(what + (got == want ? "" : "\n     said: " + got), got == want, 1); }
static std::string here;
static std::string contents (const std::string& path) { std::ifstream i(path, std::ios::binary); return std::string((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>()); }
template <typename F> static void apart (F f) { std::exception_ptr threw; std::thread t([&] { try { f(); } catch (...) { threw = std::current_exception(); } }); t.join(); if (threw) std::rethrow_exception(threw); }

static void idx_a (void*) { trunc_index(&AI); trunc_index(&AV); }
static void idx_b (void*) { trunc_index(&BI); trunc_index(&BN); }
template <typename T> static void remap (void* mm, Pointer* p) { T r; r.pointer = *p; read_row((Memory*)mm, &r); r.map(nullptr); }
template <typename T> static void drop (void* mm, Pointer* p) { T r; r.pointer = *p; read_row((Memory*)mm, &r); online_delete((Memory*)mm, &r); }
static std::string found () { char t[600]; engine_truncate_found(t, sizeof t); return t; }
static size_t trunc_a () { return truncate_forks(g_m, A_KEY, idx_a, remap<A>, drop<A>); }
static size_t trunc_b () { return truncate_forks(g_m, B_KEY, idx_b, remap<B>, drop<B>); }
template <typename T> static Rows seen () { begin_transaction(g_m); Rows r = table<T>(); commit_transaction(g_m); return r; }
// what the indexes hold beside what the table does
template <typename T> static long astray (BTreeIndex* one, BTreeIndex* two, bool name) {
  long bad = 0; begin_transaction(g_m); const Rows all = table<T>(); Rows a, b;
  Shim<T> s{ [&] (T& t) { a.insert(Key(t.id, t.name, t.val)); return true; } }, u{ [&] (T& t) { b.insert(Key(t.id, t.name, t.val)); return true; } };
  bt_cursor_rows_deep(one, &s, &Shim<T>::call); bt_cursor_rows_deep(two, &u, &Shim<T>::call); bad += a != all; bad += b != all;
  std::map<int64_t, long> n, m; for (auto& k : all) { n[std::get<0>(k)]++; m[name ? std::get<1>(k) : std::get<2>(k)]++; }
  for (auto& e : n) { long c = 0; by<T>(one, e.first, [&] (T&) { c++; return true; }); bad += c != e.second; }
  for (auto& e : m) { long c = 0; by<T>(two, e.first, [&] (T&) { c++; return true; }); bad += c != e.second; }
  commit_transaction(g_m); return bad;
}
static long astray () { return astray<A>(&AI, &AV, false) + astray<B>(&BI, &BN, true); }
// when the version at P was committed, off the file itself: the sixth word of its control
static int64_t birth (const Pointer& p) { int64_t t = 0; std::ifstream d(DAT, std::ios::binary); d.seekg(p.address + 40); d.read((char*)&t, 8); return t; }
static Rows low (const Rows& r) { Rows l; for (auto& k : r) if (std::get<0>(k) < 100) l.insert(k); return l; }
static Rows high (const Rows& r) { Rows l; for (auto& k : r) if (std::get<0>(k) >= 100) l.insert(k); return l; }
static const Rows FORKED = { Key(1, 1, 11), Key(1, 1001, 10), Key(2, 2, 22), Key(2, 1002, 10), Key(3, 3, 33), Key(3, 1003, 33), Key(4, 4, 42), Key(4, 1004, 10),
  Key(5, 5, 51), Key(5, 1005, 10), Key(5, 2005, 10), Key(6, 1006, 10), Key(7, 7, 72), Key(8, 8, 10) };
// of each the one committed last; of the third's two, which one UPDATE had met both, the one whose road was the later
static const Rows SETTLED = { Key(1, 1001, 10), Key(2, 2, 22), Key(3, 1003, 33), Key(4, 1004, 10), Key(5, 1005, 10), Key(6, 1006, 10), Key(7, 7, 72), Key(8, 8, 10) };
static const Rows NAMES = { Key(1, 201, 1), Key(1, 202, 1), Key(2, 77, 1), Key(3, 77, 2), Key(4, 78, 1), Key(5, 78, 2), Key(9, 9, 9) };
static const std::string A_SAYS = "5 row(s) stand in 11 versions, made by a release before 1.0.9 for two sessions that updated one row at once; 0 deleted. engine_settle_forks(1) before a TRUNCATE keeps of each the one committed last";
// (its two versions have not one name, which is the table's UNIQUE key: it may be one row, and nothing says so)
static std::string doubt (long forks, long versions) { return std::to_string(forks) + " row(s) may stand in " + std::to_string(versions) + " versions, or be " + std::to_string(versions) + " rows: a release before 1.2.1 left no proof of which, and none is deleted. Compare them"; }
static const std::string B_FORK = doubt(1, 2);
static const std::string B_SHARE = "2 row(s) have a UNIQUE key another row has too (B_NAME): change or delete one of each";

// a copy of the golden store, and F over it in a thread
static void over (const std::string& tag, std::function<void ()> f) {
  const std::string b = "/tmp/mvccs-fork-" + std::to_string(getpid()) + tag; HEX = b + "-hexmap.bin"; DAT = b + "-data.bin";
  { std::ofstream h(HEX, std::ios::binary), d(DAT, std::ios::binary); h << contents(here + "/golden/forked-hexmap.bin"); d << contents(here + "/golden/forked-data.bin"); }
  apart([&] { open_store(false); f(); });
  unlink(HEX.c_str()); unlink(DAT.c_str());
}

static void told () {
  over("-t", [] {
    const Rows a = seen<A>(), b = seen<B>(); check("1. the store as 1.0.8 left it", low(a) == FORKED && b == NAMES && high(a).size() == 300, 1);
    { std::map<int64_t, std::pair<int64_t, Rows>> last; begin_transaction(g_m); scan<A>([&] (A& x) { if (x.id > 99) return true; auto& e = last[x.id]; const int64_t b = birth(x.pointer); if (b > e.first) e = { b, {} }; if (b == e.first) e.second.insert(Key(x.id, x.name, x.val)); return true; }); commit_transaction(g_m);
      long bad = 0; for (auto& k : SETTLED) { auto& e = last[std::get<0>(k)].second; bad += !e.count(k) || e.size() != (std::get<0>(k) == 3 ? 2 : 1); } check("1. (the versions this test takes for the last committed are, by their stamps)", bad, 0); }
    for (int i = 1; i <= 3; i++) {
      const std::string n = "1. TRUNCATE " + std::to_string(i);
      begin_transaction(g_m); trunc_a(); check(n + " says the forks", found(), A_SAYS); trunc_b(); check(n + " says the fork and the shared names", found(), B_FORK + "; " + B_SHARE); commit_transaction(g_m);
      check("     and touches no row", seen<A>() == a && seen<B>() == b, 1); check("     nor an index", astray(), 0);
    }
  });
  // a rollback takes nothing of it back, since it has done nothing
  over("-r", [] { const Rows a = seen<A>(); begin_transaction(g_m); trunc_a(); rollback_transaction(g_m); begin_transaction(g_m); trunc_a(); check("1. rolled back, and said again", found(), A_SAYS); commit_transaction(g_m); check("     the rows the same", seen<A>() == a, 1); });
}

static void lived_with () {
  // what a store does with a fork nobody settles: its versions are updated, alone and
  // together, the versions between are freed, and it is found after each
  over("-l", [] {
    size_t all = 0;
    for (int i = 0; i < 12; i++) {
      begin_transaction(g_m); by<A>(&AI, 1, [&] (A& r) { if (i % 3 == 2 || (std::get<1>(Key(r.id, r.name, r.val)) == 1) == (i % 3 == 0)) { A n = r; n.pointer = pointer_null(); n.val += 1000; online_update(g_m, A_KEY, &r, &n); } return true; }); commit_transaction(g_m);
      begin_transaction(g_m); const size_t freed = trunc_a(); if (i > 0) all += freed;
      if (found() != A_SAYS) { check("2. updated " + std::to_string(i + 1) + " times and found", found(), A_SAYS); commit_transaction(g_m); return; }
      commit_transaction(g_m);
    }
    check("2. updated twelve times, one side, the other and both, found after each", failures, 0); check("     the versions between do not gather: freed", (long)all, 15); check("     each in its indexes", astray(), 0);
  });
  // the one committed last is kept, wherever it stands: the other side's was made later
  // and lies in front of it, in the place of a version that was freed
  for (int side : { 1, 1001 }) over("-w", [side] {
    for (int name : { 1001 + 1 - side, side }) { begin_transaction(g_m); by<A>(&AI, 1, [&] (A& r) { if (r.name != name) return true; A n = r; n.pointer = pointer_null(); n.val = name + 5000; online_update(g_m, A_KEY, &r, &n); return true; }); commit_transaction(g_m); begin_transaction(g_m); trunc_a(); commit_transaction(g_m); }
    begin_transaction(g_m); engine_settle_forks(1); trunc_a(); commit_transaction(g_m); Rows one; for (auto& k : seen<A>()) if (std::get<0>(k) == 1) one.insert(k);
    check("2. updated, truncated, the other side updated: that one is kept", one == Rows{ Key(1, side, side + 5000) }, 1);
  });
}

// a row's two versions that one UPDATE meets each time, and a TRUNCATE after each: the
// versions between are gone, and which of the two was the later one before is known all
// the same, whichever of them has the higher address by then
static void by_one_update () {
  long wrong = 0, above = 0, below = 0; std::string said;
  for (int times = 0; times < 14; times++) for (int alone = 0; alone < 3; alone++) over("-b", [&] {
    // the first of the two updated once by itself, and the later one from then on
    const int64_t later = alone == 1 ? 3 : 1003;
    if (alone) { begin_transaction(g_m); trunc_a(); commit_transaction(g_m); begin_transaction(g_m); by<A>(&AI, 3, [&] (A& r) { if (r.name != later) return true; A n = r; n.pointer = pointer_null(); n.val = 40; online_update(g_m, A_KEY, &r, &n); return true; }); commit_transaction(g_m); }
    for (int i = 0; i < times; i++) {
      begin_transaction(g_m); if (i % 3 == 2) insert<A>(1000 + i, 1, 1); set<A>(&AI, 3, 0, 100 + i); commit_transaction(g_m);
      begin_transaction(g_m); trunc_a(); if (i % 5 == 4) rollback_transaction(g_m); else commit_transaction(g_m); }
    int64_t at[2] = { 0, 0 }; begin_transaction(g_m); by<A>(&AI, 3, [&] (A& r) { at[r.name == later] = r.pointer.address; return true; }); commit_transaction(g_m); if (times) (at[1] > at[0] ? above : below)++;
    begin_transaction(g_m); engine_settle_forks(1); trunc_a(); commit_transaction(g_m);
    long left = 0; for (auto& k : seen<A>()) if (std::get<0>(k) == 3) left += std::get<1>(k) == later ? 1 : 100;
    if (left != 1 || astray() != 0) { wrong++; said += std::to_string(times) + "/" + std::to_string(alone) + " "; }
  });
  if (wrong) printf("     at %s\n", said.c_str());
  check("2. both updated at once and truncated, up to 13 times: another than the later one kept", wrong, 0); check("     (it had the higher address in some, and the lower in some)", above > 2 && below > 2, 1);
}

static void settled () {
  over("-s", [] {
    const Rows a = seen<A>(), b = seen<B>();
    begin_transaction(g_m); check("3. the word is off until it is said", engine_settle_forks(1), 0); trunc_a(); const std::string said = found(); trunc_b(); const std::string saidb = found();
    check("3. settled, and said so", said, "5 row(s) stood in 11 versions, made by a release before 1.0.9: the one committed last is kept, the 6 other(s) deleted");
    check("     the shared names are nobody's to settle, nor is a row under two of them", saidb, B_FORK + "; " + B_SHARE);
    std::thread t([&] { check("     nobody else sees it before the commit", seen<A>() == a && seen<B>() == b, 1); }); t.join();
    rollback_transaction(g_m); check("3. rolled back, every version is there again", seen<A>() == a && seen<B>() == b, 1); check("     and in its indexes", astray(), 0);
    begin_transaction(g_m); trunc_a(); check("     the word went with the transaction", found(), A_SAYS); commit_transaction(g_m);
    begin_transaction(g_m); engine_settle_forks(1); trunc_a(); trunc_b(); commit_transaction(g_m);
    const Rows now = seen<A>(), nowb = seen<B>(); check("3. committed: of each row the version committed last", low(now) == SETTLED, 1); check("     every other row as it was", high(now) == high(a), 1);
    check("     the shared names both there, and the one row's two", nowb == NAMES, 1); check("     and each index with its table", astray(), 0);
    begin_transaction(g_m); trunc_a(); const std::string after = found(); trunc_b(); check("3. the next TRUNCATE has nothing to say of the one", after, ""); check("     and the names to say of the other", found(), B_FORK + "; " + B_SHARE); commit_transaction(g_m);
    begin_transaction(g_m); check("     nothing is kept that need not be", (long)trunc_a(), 0); by<B>(&BN, 77, [] (B& r) { if (r.id != 3) return true; online_delete(g_m, &r); return true; }); by<B>(&BN, 78, [] (B& r) { if (r.id != 5) return true; B n = r; n.pointer = pointer_null(); n.name = 79; online_update(g_m, B_KEY, &r, &n); return true; }); by<B>(&BN, 201, [] (B& r) { online_delete(g_m, &r); return true; }); commit_transaction(g_m);
    begin_transaction(g_m); trunc_b(); check("3. two of the names deleted, one changed: nothing to say", found(), ""); commit_transaction(g_m); check("     and each index with its table", astray(), 0);
    // the settled row is one row to two sessions again
    begin_transaction(g_m); set<A>(&AI, 1, 0, 500); std::thread u([] { begin_transaction(g_m); set<A>(&AI, 1, 500, 0); commit_transaction(g_m); }); usleep(40000); commit_transaction(g_m); u.join();
    long n = 0; begin_transaction(g_m); by<A>(&AI, 1, [&] (A& r) { n += r.name == 500 && r.val == 500 ? 1 : 100; return true; }); commit_transaction(g_m); check("3. and two sessions that update it now make one version", n, 1);
  });
}

static void in_hand () {
  // a version another transaction has: that fork is for the next time, the others are not
  over("-h", [] {
    std::atomic<bool> has{ false }, go{ false };
    std::thread t([&] { begin_transaction(g_m); by<A>(&AI, 1, [] (A& r) { if (r.name != 1) return true; A n = r; n.pointer = pointer_null(); n.val = 111; online_update(g_m, A_KEY, &r, &n); return true; }); has = true; while (!go) usleep(1000); commit_transaction(g_m); });
    while (!has) usleep(1000);
    begin_transaction(g_m); engine_settle_forks(1); trunc_a(); check("4. one fork in another session's hands", found(), "5 row(s) stand in 11 versions, made by a release before 1.0.9; 5 deleted, and 1 not: another transaction has one of the row's versions in hand, and the next TRUNCATE may do it"); commit_transaction(g_m);
    go = true; t.join(); Rows want = SETTLED; want.erase(Key(1, 1001, 10)); want.insert(Key(1, 1001, 10)); want.insert(Key(1, 1, 111)); check("     is left, with what that session wrote", low(seen<A>()) == want, 1); check("     and each index with its table", astray(), 0);
    begin_transaction(g_m); engine_settle_forks(1); trunc_a(); commit_transaction(g_m); want.erase(Key(1, 1001, 10)); check("     and settled the next time, that write the last", low(seen<A>()) == want, 1); check("     and each index with its table", astray(), 0);
  });
  // and one that somebody may still read
  over("-o", [] {
    std::atomic<bool> has{ false }, go{ false }; Rows then;
    std::thread t([&] { begin_transaction(g_m); engine_set_isolation(SNAPSHOT); then = table<A>(); has = true; while (!go) usleep(1000); check("5. a SNAPSHOT from before still reads what it read", table<A>() == then, 1); commit_transaction(g_m); });
    while (!has) usleep(1000);
    begin_transaction(g_m); by<A>(&AI, 1, [] (A& r) { if (r.name != 1) return true; A n = r; n.pointer = pointer_null(); n.val = 111; online_update(g_m, A_KEY, &r, &n); return true; }); commit_transaction(g_m);
    begin_transaction(g_m); trunc_a(); check("5. a version between that may be read stays, and the fork is found", found(), A_SAYS); commit_transaction(g_m); begin_transaction(g_m); trunc_a(); check("     twice", found(), A_SAYS); commit_transaction(g_m);
    go = true; t.join(); begin_transaction(g_m); trunc_a(); check("     and once it may not", found(), A_SAYS); commit_transaction(g_m); check("     each index with its table", astray(), 0);
  });
  // and one a statement stands on: its UPDATE goes on to the row as it is
  over("-c", [] {
    std::atomic<bool> has{ false }, go{ false }; std::string said = "nothing"; int calls = 0;
    std::thread t([&] {
      begin_transaction(g_m);
      try { by<A>(&AI, 1, [&] (A& r) { if (r.name != 1) return true; calls++; has = true; while (!go) usleep(1000); A n = r; n.pointer = pointer_null(); n.val += 100000; online_update(g_m, A_KEY, &r, &n); return true; }); commit_transaction(g_m); said = "done"; }
      catch (const std::exception& e) { said = e.what(); rollback_transaction(g_m); }
    });
    while (!has) usleep(1000);
    begin_transaction(g_m); by<A>(&AI, 1, [] (A& r) { if (r.name != 1) return true; A n = r; n.pointer = pointer_null(); n.val = 111; online_update(g_m, A_KEY, &r, &n); return true; }); commit_transaction(g_m);
    begin_transaction(g_m); trunc_a(); check("5. under a statement that stands on a version since superseded", found(), A_SAYS); commit_transaction(g_m);
    go = true; t.join(); long val = 0; for (auto& k : seen<A>()) if (std::get<0>(k) == 1 && std::get<1>(k) == 1) val = std::get<2>(k);
    check("     its UPDATE goes on to the row as it is", said, "done"); check("     and writes on that", val, 100111);
  });
}

static void healthy () {
  // a table nobody forked, updated and truncated over and over: a freed version's place
  // is another row's a moment later, and none is taken for a fork
  const std::string b = "/tmp/mvccs-fork-" + std::to_string(getpid()) + "-g"; HEX = b + "-hexmap.bin"; DAT = b + "-data.bin";
  apart([] {
    open_store(true); srand(11); long said = 0, ended = 0; begin_transaction(g_m); for (int i = 0; i < 1000; i++) insert<A>(i, i, 0); commit_transaction(g_m);
    for (int c = 0; c < 60; c++) {
      std::thread t([&] { unsigned seed = c; for (int k = 0; k < 25; k++) { begin_transaction(g_m); for (int i = 0; i < 4; i++) set<A>(&AI, rand_r(&seed) % 500, 0, c + 1); if (rand_r(&seed) % 5) commit_transaction(g_m); else rollback_transaction(g_m); } });
      for (int k = 0; k < 25; k++) { begin_transaction(g_m); for (int i = 0; i < 4; i++) set<A>(&AI, 500 + rand() % 500, 0, c + 1); if (k % 7 == 3) { set<A>(&AI, 500 + k, 0, 5); set<A>(&AI, 500 + k, 0, 6); } if (rand() % 5) commit_transaction(g_m); else rollback_transaction(g_m); if (k == 12) { begin_transaction(g_m); engine_settle_forks(1); trunc_a(); said += found() != ""; commit_transaction(g_m); } }
      t.join(); begin_transaction(g_m); engine_settle_forks(1); trunc_a(); said += found() != ""; commit_transaction(g_m); ended += 1000 - (long)seen<A>().size();
    }
    check("6. 12 000 updates of 1 000 rows and 120 TRUNCATEs told to settle: forks said", said, 0); check("     rows ended", ended, 0); check("     each index with its table", astray(), 0);
  });
  unlink(HEX.c_str()); unlink(DAT.c_str());
}

// in a process of its own, killed at its end
static int in_a_process (const std::function<int ()>& f) { fflush(stdout); pid_t p = fork(); if (p == 0) { int e = 9; try { apart([&] { e = f(); }); } catch (const std::exception& x) { printf("     threw: %s\n", x.what()); } fflush(stdout); _exit(e); } int st; waitpid(p, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 99; }
static double seconds () { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

static void clocks () {
  // the machine's clock five minutes back, between two processes: the store's goes on
  const std::string b = "/tmp/mvccs-fork-" + std::to_string(getpid()) + "-k"; HEX = b + "-hexmap.bin"; DAT = b + "-data.bin";
  OFF = 300; check("7. (a machine whose clock is five minutes ahead, killed)", in_a_process([] { open_store(true); begin_transaction(g_m); for (int i = 0; i < 40; i++) insert<A>(i, i, 1); commit_transaction(g_m); begin_transaction(g_m); for (int i = 0; i < 20; i++) set<A>(&AI, i, 0, 2); commit_transaction(g_m); begin_transaction(g_m); trunc_a(); commit_transaction(g_m); return 0; }), 0);
  OFF = 0; check("7. the next one sees what it committed", in_a_process([] { open_store(false); return (int)seen<A>().size(); }), 40);
  check("     and so does the one after that, which nobody committed to between", in_a_process([] { open_store(false); return (int)seen<A>().size(); }), 40);
  check("7. it updates them, and does not wait for the machine", in_a_process([] { open_store(false); const double t = seconds(); long n = 0; begin_transaction(g_m); by<A>(&AI, 3, [&] (A& r) { A u = r; u.pointer = pointer_null(); u.val = 3; online_update(g_m, A_KEY, &r, &u); n++; return true; }); commit_transaction(g_m); return n != 1 ? 1 : seconds() - t > 2 ? 2 : 0; }), 0);
  // the places the first one freed are given to other rows, and those are updated
  check("7. and takes no two of its rows for one", in_a_process([] {
    open_store(false); int64_t next = 100; long said = 0;
    for (int c = 0; c < 6; c++) { begin_transaction(g_m); for (int i = 0; i < 12; i++) insert<A>(next++, 0, 1); commit_transaction(g_m); begin_transaction(g_m); for (int64_t i = 100; i < next; i++) set<A>(&AI, i, 0, 10 + c); commit_transaction(g_m); begin_transaction(g_m); engine_settle_forks(1); trunc_a(); said += found() != ""; commit_transaction(g_m); }
    return said ? 1 : seen<A>().size() != 40 + 72 ? 2 : astray() ? 3 : 0; }), 0);
  // set back under a process
  check("7. set back under a process: its commits go on, and are seen", in_a_process([] { open_store(false); begin_transaction(g_m); insert<A>(5000, 1, 1); commit_transaction(g_m); OFF = -3600; const double t = seconds(); for (int i = 1; i < 20; i++) { begin_transaction(g_m); insert<A>(5000 + i, 1, 1); set<A>(&AI, 5000, 0, 1 + i); commit_transaction(g_m); } long n = 0; for (auto& k : seen<A>()) n += std::get<0>(k) >= 5000 && (std::get<0>(k) != 5000 || std::get<2>(k) == 20); return n != 20 ? 1 : seconds() - t > 5 ? 2 : 0; }), 0);
  OFF = -3600; check("     and by the next", in_a_process([] { open_store(false); return (int)(seen<A>().size() - 100); }), 32); OFF = 0;
  unlink(HEX.c_str()); unlink(DAT.c_str());
}

// ---- 9. what the engine keeps for itself, whatever the time is, and the store's clock with it.
// Its records are met here off the file, as a killed or an earlier process left them
extern uint8_t TRANSACTIONS_HASHKEY[20], INDICES_HASHKEY[20];
void records_walk (Memory*, const uint8_t*, void*, void (*) (void*, Pointer*, int, int));
void offline_insert (Memory*, const uint8_t*, BaseTable*);
int64_t ptr_data (const Pointer*);
static std::vector<Pointer> kept_under (const uint8_t* key) { std::vector<Pointer> all; records_walk(g_m, key, &all, [] (void* v, Pointer* p, int, int) { ((std::vector<Pointer>*)v)->push_back(*p); }); return all; }
static void put (int64_t at, int64_t word) { const int fd = open(DAT.c_str(), O_WRONLY); if (pwrite(fd, &word, 8, at) != 8) failures++; close(fd); }
static int64_t word (int64_t at) { int64_t t = 0; std::ifstream d(DAT, std::ios::binary); d.seekg(at); d.read((char*)&t, 8); return t; }
struct Raw : public BaseTable { std::vector<int64_t> is; int64_t pack_size () override { return (int64_t)is.size() * 8; } void pack (Zigurat::binarystream& io) override { for (int64_t w : is) io.write_std_long(w); } void unpack (Zigurat::binarystream&) override { } };
static void forget_the_time () { for (const Pointer& p : kept_under(TRANSACTIONS_HASHKEY)) put(ptr_data(&p) + 8, 0); }
static void place_apart (const char* tag) { const std::string b = "/tmp/mvccs-fork-" + std::to_string(getpid()) + tag; HEX = b + "-hexmap.bin"; DAT = b + "-data.bin"; }
static void some (int from, int n) { begin_transaction(g_m); for (int i = 0; i < n; i++) insert<A>(from + i, i, 1); commit_transaction(g_m); }

// a sequence of 1 to 9999, or of -1 to -9999
static uint8_t N_KEY[20] = { 22,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 };
struct Sequence { Memory* m; const char* name; const uint8_t* hash_key; int64_t from, to, step, initialized; pthread_mutex_t guard; };
int64_t seq_next (Sequence*);
int64_t seq_current (Sequence*);
static Sequence numbers (int step) { Sequence s{}; s.m = g_m; s.name = "NUMBERS"; s.hash_key = intern_key(N_KEY); s.from = step > 0 ? 1 : -9999; s.to = step > 0 ? 9999 : 9999; s.step = step; pthread_mutex_init(&s.guard, nullptr); return s; }

static void kept () {
  // a store of an earlier release's, which says no time, written by a clock an hour ahead:
  // a TRUNCATE frees places in it, nothing is committed, and the next begins from the wall
  place_apart("-e"); OFF = 3600;
  check("9. (a store an hour ahead, that does not say so)", in_a_process([] { open_store(true); some(0, 40); begin_transaction(g_m); for (int i = 0; i < 20; i++) set<A>(&AI, i, 0, 2); commit_transaction(g_m); forget_the_time(); return 0; }), 0);
  OFF = 0; check("     truncated, and nothing after it", in_a_process([] { open_store(false); begin_transaction(g_m); const size_t freed = trunc_a(); commit_transaction(g_m); return (int)freed; }), 20);
  OFF = 300; check("9. the next one takes no two of its rows for one", in_a_process([] {
    open_store(false); begin_transaction(g_m); for (int i = 0; i < 20; i++) insert<A>(100 + i, 0, 1); commit_transaction(g_m); begin_transaction(g_m); for (int i = 0; i < 20; i++) set<A>(&AI, 100 + i, 0, 9); commit_transaction(g_m);
    begin_transaction(g_m); engine_settle_forks(1); trunc_a(); const std::string said = found(); commit_transaction(g_m); if (said != "") printf("     said: %s\n", said.c_str()); return said != "" ? 1 : seen<A>().size() != 60 ? 2 : astray() ? 3 : 0; }), 0);
  // an index's row in the catalogue, and a clock set back since the store was made
  place_apart("-i"); OFF = 3600; check("9. (a store made by a clock an hour ahead, and nothing committed)", in_a_process([] { open_store(true); for (const Pointer& p : kept_under(INDICES_HASHKEY)) put(p.address + 40, word(p.address + 40) + 1); return (int)kept_under(INDICES_HASHKEY).size(); }), 4);
  // (as an earlier release stamped them)
  in_a_process([] { open_store(false); struct timespec t; clock_gettime(CLOCK_REALTIME, &t); for (const Pointer& p : kept_under(INDICES_HASHKEY)) put(p.address + 40, (int64_t)t.tv_sec * 1000000); return 0; });
  OFF = 0; check("9. set back, the next one finds its indexes: rows under them", in_a_process([] { open_store(false); some(0, 30); return astray() ? 99 : (int)kept_under(INDICES_HASHKEY).size(); }), 4);
  OFF = 7200; check("     and so does one after that hour", in_a_process([] { open_store(false); return astray() ? 99 : (int)seen<A>().size(); }), 30);
  // the store has one twice: the first empty, the rows in the other's tree
  OFF = 0; in_a_process([] { open_store(false); for (const Pointer& p : kept_under(INDICES_HASHKEY)) { Raw r; for (int i = 0; i < 4; i++) r.is.push_back(word(ptr_data(&p) + 8 * i)); offline_insert(g_m, INDICES_HASHKEY, &r); put(ptr_data(&p) + 24, -1); } return 0; });
  // (an open killed when it has let one of each go, and rebuilt nothing)
  check("9. an index the store has twice, by such a clock: the open says every table is meant", in_a_process([] { FRESH = 0; open_store(false); const int one = (int)kept_under(INDICES_HASHKEY).size(); return memory_twice(g_m) != 4 || memory_cut(g_m) != 2 || !table_cut(g_m, A_KEY) || !table_cut(g_m, B_KEY) ? 99 : FRESH * 10 + one; }), 44);
  check("     and so does the next, killed as that one was", in_a_process([] { FRESH = 0; open_store(false); return memory_twice(g_m) || FRESH || !table_cut(g_m, A_KEY) || !table_cut(g_m, B_KEY) ? 99 : memory_cut(g_m); }), 2);
  check("     rebuilt, one again, every row under it", in_a_process([] { open_store(false); if (table_cut(g_m, A_KEY)) rebuild_indexes(g_m, A_KEY, idx_a, remap<A>); if (table_cut(g_m, B_KEY)) rebuild_indexes(g_m, B_KEY, idx_b, remap<B>); memory_mended(g_m); return astray() || kept_under(INDICES_HASHKEY).size() != 4 ? 99 : (int)seen<A>().size(); }), 30);
  check("     and so from there on, with nothing to say", in_a_process([] { FRESH = 0; open_store(false); return FRESH || memory_cut(g_m) || memory_twice(g_m) || astray() ? 99 : (int)seen<A>().size(); }), 30);
  // and a sequence: the number that went furthest, whichever row has it
  for (int step : { 1, -1 }) for (int first : { 0, 1 }) {
    check(std::string("9. a sequence the store has three times, ") + (step > 0 ? "going up" : "going down") + (first ? ", the first of them the furthest" : ", the first of them left behind"), in_a_process([=] {
      open_store(true); const int64_t at[2][3] = { { 4, 1001, 700 }, { 1001, 4, 700 } }; for (int64_t n : at[first]) { Raw r; r.is = { step * n }; offline_insert(g_m, N_KEY, &r); }
      Sequence s = numbers(step); begin_transaction(g_m); const int64_t n = seq_next(&s); commit_transaction(g_m); return n != step * 1001 ? 1 : (int)kept_under(N_KEY).size() * 10; }), 10);
    check("     and by the next process", in_a_process([=] { open_store(false); Sequence s = numbers(step); begin_transaction(g_m); const int64_t n = seq_next(&s); commit_transaction(g_m); return n == step * 1002 && kept_under(N_KEY).size() == 1 ? 0 : 1; }), 0);
  }
  // the lock of a row that was taken back, and nobody's id under it: the record of the last
  // commit is nobody's as well, and makes nothing of it
  place_apart("-n"); check("9. (a commit; a row taken back, whose lock a stop has left on the disk)", in_a_process([] { open_store(true); some(1, 1); begin_transaction(g_m); A r; r.id = 2; online_insert(g_m, A_KEY, &r); put(r.pointer.address + 8, 0); return word(r.pointer.address + 8) == 0 ? 0 : 1; }), 0);
  check("9. it is not committed by the next open", in_a_process([] { open_store(false); return (int)seen<A>().size(); }), 1);
  // the time of the last commit stands at one place, and no other time does
  place_apart("-o"); check("9. of ten commits' times the last one's is kept", in_a_process([] { open_store(true); for (int i = 0; i < 10; i++) some(i * 10, 1); long times = 0; int64_t last = 0, b = 0; for (const Pointer& p : kept_under(TRANSACTIONS_HASHKEY)) { const int64_t t = word(ptr_data(&p) + 8); times += t != 0; last = std::max(last, t); } begin_transaction(g_m); scan<A>([&] (A& r) { b = std::max(b, birth(r.pointer)); return true; }); commit_transaction(g_m); return times == 1 && last == b ? 0 : 1; }), 0);
  check("     and so by the next open", in_a_process([] { open_store(false); long times = 0; for (const Pointer& p : kept_under(TRANSACTIONS_HASHKEY)) times += word(ptr_data(&p) + 8) != 0; return (int)times; }), 1);
  // (a process killed between the two: the one before says its time still, and is freed)
  static int64_t* const at = (int64_t*)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  in_a_process([] { open_store(false); for (int i = 0; i < 3; i++) some(200 + i, 1); for (const Pointer& p : kept_under(TRANSACTIONS_HASHKEY)) if (word(ptr_data(&p) + 8) == 0) { *at = ptr_data(&p) + 8; put(*at, 1700000000000000); } return 0; });
  check("     an earlier one that says its time still says nothing after the next", in_a_process([] { if (*at == 0 || word(*at) != 1700000000000000) return 2; open_store(false); return word(*at) == 0 ? 0 : 1; }), 0);
  // more transactions at once than there are places to know them by
  place_apart("-m"); check("9. a transaction there is no place for is not begun, and is told", in_a_process([] {
    open_store(true); some(1, 1); begin_transaction(g_m); std::vector<void*> in; std::string said;
    try { for (int i = 0; i < 20000; i++) in.push_back(engine_apart(g_m)); } catch (const std::exception& e) { said = e.what(); }
    const size_t many = in.size(); while (!in.empty()) { engine_apart_end(g_m, in.back()); in.pop_back(); }
    set<A>(&AI, 1, 0, 5); commit_transaction(g_m); if (many != 16383) printf("     %zu were\n", many); return said.find("too many transactions") == std::string::npos ? 1 : many != 16383 ? 2 : seen<A>() == Rows{ Key(1, 0, 5) } ? 0 : 3; }), 0);
  for (const char* tag : { "-e", "-i", "-n", "-o", "-m" }) { place_apart(tag); unlink(HEX.c_str()); unlink(DAT.c_str()); } OFF = 0;
}

// ---- a row in very many versions, under one key of a tree. This engine makes none, so the
// controls are written by hand: rows that say they were made from one another's old version
static uint8_t D_KEY[20] = { 17,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 }, D_KEYS[3][20] = { { 18,5,7 }, { 19,5,7 }, { 21,5,7 } };
static BTreeIndex DC, DU;
struct D : public Row {
  static const uint8_t* key () { return D_KEY; }
  void map (void*) override { int64_t ks[2] = { id, name }; bt_map_multi(&DC, ks, pointer.address); bt_map(&DU, val, pointer.address); }
  void unmap (void*) override { int64_t ks[2] = { id, name }; bt_unmap_multi(&DC, ks, pointer.address); bt_unmap(&DU, val, pointer.address); }
};
// (its two columns together are a UNIQUE key from the second open on: this engine lets no two sessions in under one)
static void open_d (bool fresh) { open_store(fresh); begin_transaction(g_m); attach(&DC, "D_BOTH", D_KEY, D_KEYS[0], 640005, fresh ? 0 : 1, 2, D_KEYS[2]); attach(&DU, "D_VAL", D_KEY, D_KEYS[1], 640006, 1); commit_transaction(g_m); }
static void idx_d (void*) { trunc_index(&DC); trunc_index(&DU); }
static size_t trunc_d () { return truncate_forks(g_m, D_KEY, idx_d, remap<D>, drop<D>); }
static void many () {
  const std::string b = "/tmp/mvccs-fork-" + std::to_string(getpid()) + "-m"; HEX = b + "-hexmap.bin"; DAT = b + "-data.bin"; const int N = 30000;
  check("8. (a store)", in_a_process([] { open_d(true); begin_transaction(g_m); for (int i = 0; i < 5; i++) insert<D>(i, i, -1 - i); commit_transaction(g_m); for (int i = 0; i < N; i += 1000) { begin_transaction(g_m); for (int k = 0; k < 1000; k++) insert<D>(1, 1, i + k); commit_transaction(g_m); } begin_transaction(g_m); { Shim<D> s{ [&] (D& r) { D n = r; n.pointer = pointer_null(); n.val = -100; online_update(g_m, D_KEY, &r, &n); return true; } }; int64_t k[1] = { -2 }; bt_cursor_equal_multi(&DU, k, &s, &Shim<D>::call); } commit_transaction(g_m); return 0; }), 0);
  check("8. (made one row's versions)", in_a_process([] {
    std::vector<int64_t> all; int64_t old = -1; std::string d = contents(DAT); open_d(false); begin_transaction(g_m); int64_t kept = -1; scan<D>([&] (D& r) { if (r.val >= 0) all.push_back(r.pointer.address); if (r.val == -100) kept = r.pointer.address; return true; }); commit_transaction(g_m);
    memcpy(&old, &d[(size_t)kept + 24], 8); std::fstream f(DAT, std::ios::in | std::ios::out | std::ios::binary); for (int64_t at : all) { f.seekp(at + 24); f.write((const char*)&old, 8); } f.close(); return all.size() == N && old > 0 ? 0 : 1; }), 0);
  check("8. told, and settled, in no time that grows with their square", in_a_process([] {
    open_d(false); double t = seconds(); begin_transaction(g_m); trunc_d(); const std::string a = found(); commit_transaction(g_m); const double one = seconds() - t;
    t = seconds(); begin_transaction(g_m); engine_settle_forks(1); trunc_d(); const std::string c = found(); commit_transaction(g_m); const double two = seconds() - t;
    begin_transaction(g_m); long n = 0; { Shim<D> s{ [&] (D& r) { n += r.val == -100 ? 1 : 1000000; return true; } }; int64_t k[2] = { 1, 1 }; bt_cursor_equal_multi(&DC, k, &s, &Shim<D>::call); } const Rows left = table<D>(); commit_transaction(g_m);
    printf("     %d versions: %.2f s to tell, %.2f s to settle\n", N, one, two);
    if (a.find(std::to_string(N + 1) + " versions") == std::string::npos || c.find(std::to_string(N) + " other(s) deleted") == std::string::npos) printf("     said: %s; %s\n", a.c_str(), c.c_str());
    if (n != 1) printf("     by its key: %ld\n", n);
    return n != 1 ? 1 : left.size() != 5 ? 2 : one + two > 10 ? 3 : 0; }), 0);
  unlink(HEX.c_str()); unlink(DAT.c_str());
}

// ---- a clock set back under an earlier release, whose stamps went back with it: rows of
// their own in places that others still name, which look as if those were made from them
static size_t trunc (bool b) { return b ? trunc_b() : trunc_a(); }
template <typename T> static void put_in (int from, int n) { begin_transaction(g_m); for (int i = 0; i < n; i++) insert<T>(from + i, from + i, 1); commit_transaction(g_m); }
template <typename T> static void change (BTreeIndex* x, int from, int n) { begin_transaction(g_m); for (int i = 0; i < n; i++) set<T>(x, from + i, 0, 2); commit_transaction(g_m); }
// 20 rows, 40 changed and truncated an hour ahead; 40 more in the places of those, changed LATER seconds on; and
// what two TRUNCATEs say of it, and one told to settle: nothing, or that some thirty or forty rows are in doubt
template <typename T> static int stranger (BTreeIndex* x, long later, bool some, int* left) {
  const bool b = T::key() == B_KEY; const auto as_said = [=] (const std::string& said) { long n = 0; if (sscanf(said.c_str(), "%ld", &n) != 1) n = 0; const bool so = some ? n >= 30 && n <= 40 && said == doubt(n, 2 * n) : said == ""; if (!so) printf("     said: %s\n", said.c_str()); return so; };
  OFF = 3600; in_a_process([=] { open_store(true); put_in<T>(0, 20); put_in<T>(100, 40); change<T>(x, 100, 40); begin_transaction(g_m); trunc(b); commit_transaction(g_m); forget_the_time(); return 0; });
  OFF = 0; in_a_process([=] { open_store(false); put_in<T>(200, 40); OFF = later; change<T>(x, 200, 40); forget_the_time(); return 0; });
  OFF = 7200; int e = 0; for (int i = 0; i < 2 && !e; i++) e = in_a_process([=] { open_store(false); begin_transaction(g_m); trunc(b); const bool so = as_said(found()); commit_transaction(g_m); return !so; });
  if (!e) e = in_a_process([=] { open_store(false); begin_transaction(g_m); engine_settle_forks(1); trunc(b); const bool so = as_said(found()); commit_transaction(g_m); return !so + 2 * (seen<T>().size() != 100) + 4 * (astray() != 0); });
  *left = in_a_process([] { open_store(false); return (int)seen<T>().size(); }); OFF = 0; return e;
}
static void strangers () {
  int left = 0; place_apart("-u");
  check("10. rows with a UNIQUE key each, in places a clock an hour ahead had freed: none taken for another's", stranger<B>(&BI, 0, false, &left), 0); check("     and none is lost to a settling", left, 100);
  check("10. in a table with no such key it may be, says TRUNCATE, each time", stranger<A>(&AI, 0, true, &left), 0); check("     and none is lost to a settling", left, 100);
  check("10. where they were changed when that hour was past, the stamps say it and the keys do not", stranger<B>(&BI, 7000, true, &left), 0); check("     and none is lost to a settling", left, 100);
  unlink(HEX.c_str()); unlink(DAT.c_str());
  // what 1.2.0 made of a row that did stand twice: the roads shortened, and no name in the
  // version where they meet
  over("-0", [] {
    begin_transaction(g_m); trunc_a(); commit_transaction(g_m); for (int i = 0; i < 2; i++) { begin_transaction(g_m); for (int id = 1; id < 6; id++) set<A>(&AI, id, 0, 500 + i); commit_transaction(g_m); begin_transaction(g_m); trunc_a(); commit_transaction(g_m); }
    const Rows a = seen<A>(); std::set<int64_t> tops; begin_transaction(g_m); scan<A>([&] (A& r) { if (r.id < 6) tops.insert(word(r.pointer.address + 24)); return true; }); commit_transaction(g_m); for (int64_t t : tops) put(t + 24, -1);
    check("10. (five such, updated and truncated since)", (long)tops.size(), 5);
    for (int i = 0; i < 2; i++) { begin_transaction(g_m); engine_settle_forks(1); trunc_a(); check("10. shortened by 1.2.0, told to settle", found(), doubt(5, 11)); commit_transaction(g_m); check("     none deleted", seen<A>() == a, 1); check("     each index with its table", astray(), 0); }
  });
}

static void levels () {
  // the word said where the transaction has read the rows: its own reading is in nobody's way
  for (IsolationLevel how : { REPEATABLE_READ, SERIALIZABLE }) over("-v", [how] { begin_transaction(g_m); engine_set_isolation(how); table<A>(); engine_settle_forks(1); trunc_a(); check(std::string("9. looked at first, at ") + (how == SERIALIZABLE ? "SERIALIZABLE" : "REPEATABLE READ") + ", and settled", found(), "5 row(s) stood in 11 versions, made by a release before 1.0.9: the one committed last is kept, the 6 other(s) deleted"); commit_transaction(g_m); check("     each index with its table", astray(), 0); });
  // where the level is the server's, whoever has the turn is done before the rows are looked at
  over("-y", [] {
    globals_set_default_isolation_level(SERIALIZABLE); std::atomic<bool> has{ false }, asks{ false };
    std::thread t([&] { begin_transaction(g_m); by<A>(&AI, 8, [] (A&) { return true; }); has = true; while (!asks) usleep(1000); usleep(150000); by<A>(&AI, 1, [] (A& r) { if (r.name == 1001) online_delete(g_m, &r); return true; }); commit_transaction(g_m); });
    while (!has) usleep(1000);
    begin_transaction(g_m); engine_settle_forks(1); asks = true; trunc_a(); commit_transaction(g_m); t.join(); globals_set_default_isolation_level(READ_COMMITTED);
    Rows want = SETTLED; want.erase(Key(1, 1001, 10)); want.insert(Key(1, 1, 11)); check("9. another transaction ends one version of a row first: the other stays", low(seen<A>()) == want, 1); check("     each index with its table", astray(), 0);
  });
}

static const struct { const char* name; void (*run) (); } SECTIONS[] = { { "told", told }, { "lived", lived_with }, { "by-one", by_one_update }, { "clocks", clocks }, { "kept", kept }, { "many", many }, { "strangers", strangers }, { "levels", levels }, { "settled", settled }, { "in-hand", in_hand }, { "healthy", healthy } };
int main (int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0); here = argv[0]; here = here.find('/') == std::string::npos ? "." : here.substr(0, here.rfind('/')); if (const char* g = getenv("FORK_GOLDEN")) here = g;
  if (contents(here + "/golden/forked-data.bin").empty()) { printf("forks: SKIP (no golden store in this checkout)\n"); return 0; }
  int ran = 0;
  for (const auto& s : SECTIONS) { bool mine = argc < 2; for (int i = 1; i < argc; i++) mine = mine || !strcmp(argv[i], s.name); if (!mine) continue; ran++; printf("-- %s\n", s.name); try { s.run(); } catch (const std::exception& e) { printf("FAIL %s threw: %s\n", s.name, e.what()); failures++; } }
  if (!ran) { printf("no such section\n"); return 2; }
  printf("%s: %d failure(s)\n", failures ? "rows an older release doubled: RED" : "rows an older release doubled: all green", failures);
  return failures != 0;
}
#endif
