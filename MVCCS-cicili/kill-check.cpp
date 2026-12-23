// A WRITER KILLED AT EVERY WRITE IT MAKES (mvccs-lib.cicili: the control's
// writer, record_begin, and "A WRITER CUT IN THE MIDDLE OF A TREE").
//
// The engine writes its two files through one stream buffer each. This test
// puts one of its own in front of them, which counts the writes and ends the
// process (SIGKILL, by its own hand) at the N-th. A transaction is run so for
// EVERY N it has, each time over a fresh copy of one small store, and the
// next process opens what was left: the table must be as it was before the
// transaction or as it is after, every index must hold exactly its rows and
// find each by its key, and must do so still after another writer and a
// vacuum. Random kills hit such a moment once in a hundred times and say
// nothing of which it was; here each is met, by name:
//
//                      writes   wrong through 1.0.5   writes since   wrong
//     4 deletes           304                   112            105       0
//     6 inserts          2115                   502           1016       0
//     4 updates          1240                   172            587       0
//     some of each       1623                   218            762       0
//     rolled back        1259                   100            591       0
//     a page made         561                    37            280       0
//     a first vacuum     6421                     1           3366       0
//     a later one        5129                     0           2704       0
//
//   kill_check                 every section
//   kill_check NAME ...        those (SECTIONS, below, has the names)
//   kill_check cut KIND [half] one kind of transaction, and where each wrong
//                              one was cut (KINDS has them); half: the write
//                              it dies at is half made
//
// Over the mapped store, where a write is in the file once it is made. A file
// store keeps writes in a buffer that dies with the process, so its cuts are
// others, and not tried here.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <signal.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>
#include "engine.hpp"
#include "bufferstream.hpp"
#include "mapstream.hpp"

time_t version_time ();
int64_t mvccs_wall_micros ();

// ---- the buffer that counts --------------------------------------------------
static const int64_t PAGE = 8192;
static long cut_at = 0, cut_seen = 0;      // 0: none
static bool cut_half = false;
static long pages = 0;                     // pages made: a fill of most of one
static long births = 0, early = 0;         // settled records written, and those born at a time that had not come
static std::string CUT_BT;                 // where the dying process says where it stood
class cutbuf : public std::streambuf {
  std::streambuf* to;
  bool due () { return cut_at > 0 && ++cut_seen == cut_at; }
  void die () {
    void* f[24]; int n = backtrace(f, 24), fd = open(CUT_BT.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (fd >= 0) { backtrace_symbols_fd(f, n, fd); close(fd); }
    raise(SIGKILL);
  }
public:
  explicit cutbuf (std::streambuf* b) : to(b) {}
protected:
  std::streamsize xsputn (const char* s, std::streamsize n) override {
    if (due()) { if (cut_half && n > 1) to->sputn(s, n / 2); die(); }
    if (n > PAGE / 2) pages++;
    if (n == 16) { int64_t born; memcpy(&born, s + 8, 8); births += born != 0; early += born > mvccs_wall_micros(); }   // dump_control's: a death, a birth
    return to->sputn(s, n);
  }
  int_type overflow (int_type c) override { if (due()) die(); return to->sputc(traits_type::to_char_type(c)); }
  pos_type seekoff (off_type o, std::ios_base::seekdir d, std::ios_base::openmode m) override { return to->pubseekoff(o, d, m); }
  pos_type seekpos (pos_type p, std::ios_base::openmode m) override { return to->pubseekpos(p, m); }
  std::streamsize xsgetn (char* s, std::streamsize n) override { return to->sgetn(s, n); }
  int_type underflow () override { return to->sgetc(); }
  int_type uflow () override { return to->sbumpc(); }
  int sync () override { return to->pubsync(); }
};
// a mapped store's file, which is asked of its own buffer whatever stands in
// front of it: room for a page, above all, or no page is ever made here
struct cutstream : public Zigurat::mapstream {
  Zigurat::mapbuf* own;
  cutstream (const std::string& path, std::ios_base::openmode mode) : Zigurat::mapstream(path, mode), own(dynamic_cast<Zigurat::mapbuf*>(rdbuf())) {}
  void count () { rdbuf(new cutbuf(own)); }
  bool make_room (std::streamsize n) override { return own->make_room(n); }
  bool sync_to_disk () override { return own->sync_to_disk(); }
};

// ---- one table under four indexes, as vacuum-check.cpp has it ------------------
static std::string HEX, DAT;
static uint8_t ROW_KEY[20] = { 2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 };
static uint8_t G_KEY[20]   = { 3,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 };
static uint8_t U_KEY[20]   = { 42,44,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static uint8_t C_KEY[20]   = { 43,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static uint8_t D_KEY[20]   = { 44,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static uint8_t W_KEY[20]   = { 45,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 };
static BTreeIndex G, U, C, W;
static BTreeIndex* const X[4] = { &G, &U, &C, &W };
static const char* const XN[4] = { "the plain index", "the unique index", "the composite index", "the wide index" };
static Memory* g_m;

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
static void name_indexes (void*) { for (BTreeIndex* x : X) trunc_index(x); }
static void remap (void* mm, Pointer* p) { Row r; r.pointer = *p; read_row((Memory*)mm, &r); r.map(nullptr); }

// CUT: this process ends at its CUT-th write, counted from the open's first,
// or from here on with FROM_HERE. Answers what the open found (memory_cut),
// which is mended here, as a consumer that knows its tables does it
static int open_all (bool fresh, long cut = 0, bool from_here = false) {
  const std::ios_base::openmode mode = std::ios::in | std::ios::out | (fresh ? std::ios::trunc : (std::ios_base::openmode)0);
  cutstream* s[2] = { new cutstream(HEX, mode), new cutstream(DAT, mode) };
  auto count = [&] { s[0]->count(); s[1]->count(); cut_seen = 0; cut_at = cut; };
  if (cut && !from_here) count();
  g_m = engine_memory_new();
  memory_open(g_m, s[0], s[1], PAGE);
  memory_reader_paths(g_m, HEX.c_str(), DAT.c_str());
  begin_transaction(g_m);
  attach(&G, "G", G_KEY, 640001, 0, 3, 1, nullptr);
  attach(&U, "U", U_KEY, 640002, 1, 3, 1, nullptr);
  attach(&C, "C", C_KEY, 640003, 0, 3, 2, D_KEY);
  attach(&W, "W", W_KEY, 640004, 1, 65, 1, nullptr);
  commit_transaction(g_m);
  const int was = memory_cut(g_m);
  if (was) { if (table_cut(g_m, ROW_KEY)) rebuild_indexes(g_m, ROW_KEY, name_indexes, remap); memory_mended(g_m); }
  if (cut && from_here) count();
  return was;
}

typedef std::tuple<int64_t, int64_t, int64_t> Key;      // uid, grp, val
typedef std::multiset<Key> Rows;
static bool rows_cb (void* u, Pointer* p) { Row r; r.pointer = *p; read_row(g_m, &r); ((Rows*)u)->insert(Key(r.uid, r.grp, r.val)); return true; }
static bool count_cb (void* u, Pointer*) { (*(long*)u)++; return true; }
static Rows table () { Rows r; engine_cursor(g_m, ROW_KEY, &r, rows_cb); return r; }
static long equal (BTreeIndex* x, int64_t k, int64_t k2 = 0) { long n = 0; int64_t ks[2] = { k, k2 }; bt_cursor_equal_multi(x, ks, &n, count_cb); return n; }
static void insert (int64_t grp, int64_t uid, int64_t val) { Row r; r.grp = grp; r.uid = uid; r.val = val; online_insert(g_m, ROW_KEY, &r); }
struct Found { Row r; int64_t uid; };
static bool find_cb (void* u, Pointer* p) { Found* f = (Found*)u; Row r; r.pointer = *p; read_row(g_m, &r); if (r.uid != f->uid) return true; f->r = r; return false; }
static Row find (int64_t uid) { Found f; f.uid = uid; engine_cursor(g_m, ROW_KEY, &f, find_cb); return f.r; }
static void drop (int64_t uid) { Row r = find(uid); online_delete(g_m, &r); }
static void vacuum () { begin_transaction(g_m); truncate_table(g_m, ROW_KEY, name_indexes, remap); commit_transaction(g_m); }

// what is wrong between the table and its indexes: "" for nothing
static std::string wrong (const Rows& want) {
  std::string w; char b[160];
  for (int i = 0; i < 4; i++) { Rows got; bt_cursor_rows_deep(X[i], &got, rows_cb); if (got != want) { snprintf(b, sizeof b, "%s holds %zu of %zu; ", XN[i], got.size(), want.size()); w += b; } }
  long miss = 0; std::map<int64_t, long> g; std::map<std::pair<int64_t, int64_t>, long> c;
  for (auto& k : want) { g[std::get<1>(k)]++; c[{ std::get<1>(k), std::get<2>(k) }]++; miss += equal(&U, std::get<0>(k)) != 1 || equal(&W, std::get<0>(k)) != 1; }
  for (auto& e : g) miss += equal(&G, e.first) != e.second;
  for (auto& e : c) miss += equal(&C, e.first.first, e.first.second) != e.second;
  if (miss) { snprintf(b, sizeof b, "%ld keys not found as their rows say; ", miss); w += b; }
  return w;
}

// ---- what the killed transaction does -------------------------------------------
static void t_insert ()   { begin_transaction(g_m); for (int i = 0; i < 6; i++) insert(i % 3, 7 + i * 20, i); commit_transaction(g_m); }
static void t_delete ()   { begin_transaction(g_m); for (int64_t u : { 10, 200, 330, 590 }) drop(u); commit_transaction(g_m); }
static void t_update ()   { begin_transaction(g_m); for (int64_t u : { 20, 210, 340, 580 }) { Row r = find(u), n = r; n.val += 1; n.grp += 1; online_update(g_m, ROW_KEY, &r, &n); } commit_transaction(g_m); }
static void t_mixed ()    { begin_transaction(g_m); for (int i = 0; i < 4; i++) insert(i, 13 + i * 50, i); drop(30); drop(220); { Row r = find(400), n = r; n.uid = 405; online_update(g_m, ROW_KEY, &r, &n); } commit_transaction(g_m); }
static void t_rollback () { begin_transaction(g_m); for (int i = 0; i < 4; i++) insert(i, 17 + i * 50, i); drop(30); drop(220); rollback_transaction(g_m); }
static void t_vacuum ()   { vacuum(); }
static void t_many ()     { begin_transaction(g_m); for (int i = 0; i < 40; i++) insert(i % 7, 3 + i * 10, i % 4); commit_transaction(g_m); }
static void t_page ()     { begin_transaction(g_m); for (int i = 0; i < 2; i++) insert(i, 7 + i * 20, i); commit_transaction(g_m); }
struct Store { std::string h, d; };
static void make_store (const Store& s);
static void make_full (const Store& s);
struct Kind { const char* name; void (*f) (); void (*store) (const Store&); };
static const Kind KINDS[] = { { "insert", t_insert, make_store }, { "delete", t_delete, make_store }, { "update", t_update, make_store },
  { "mixed", t_mixed, make_store }, { "rollback", t_rollback, make_store }, { "vacuum", t_vacuum, make_store }, { "many", t_many, make_store },
  { "page", t_page, make_full }, { "vacuum-page", t_vacuum, make_full } };

// ---- processes and copies of a store ----------------------------------------------
static int failures = 0;
static void check (const std::string& what, long got, long want) {
  printf("%s %-72s", got == want ? "ok  " : "FAIL", what.c_str());
  if (got == want) printf(" %ld\n", got); else { printf(" got %ld want %ld\n", got, want); failures++; }
}
static std::string base () { return "/tmp/mvccs-kill-" + std::to_string(getpid()); }
static Store store (const char* tag) { return { base() + tag + "-h.bin", base() + tag + "-d.bin" }; }
static void remove (const Store& s) { std::remove(s.h.c_str()); std::remove(s.d.c_str()); }
static void copy (const Store& a, const Store& b) {
  for (auto& p : { std::make_pair(a.h, b.h), std::make_pair(a.d, b.d) }) { std::ifstream i(p.first, std::ios::binary); std::ofstream o(p.second, std::ios::binary | std::ios::trunc); o << i.rdbuf(); }
}
// F in a process of its own, over S: whether it lived to its end, and what F said
static bool run (const Store& s, std::function<std::string ()> f, std::string* said = nullptr) {
  int fd[2], st; if (pipe(fd)) { perror("pipe"); exit(3); }
  fflush(stdout); pid_t p = fork();
  if (p == 0) {
    close(fd[0]); HEX = s.h; DAT = s.d; std::string r;
    try { r = f(); } catch (const std::exception& e) { r = std::string("threw ") + e.what(); }
    if (write(fd[1], r.data(), r.size()) < 0) _exit(1);
    _exit(0);
  }
  close(fd[1]); std::string r; char b[4096]; ssize_t n; while ((n = read(fd[0], b, sizeof b)) > 0) r.append(b, n);
  close(fd[0]); waitpid(p, &st, 0); if (said) *said = r;
  return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}
static std::string text (const Rows& r) { std::string t; for (auto& k : r) t += std::to_string(std::get<0>(k)) + " " + std::to_string(std::get<1>(k)) + " " + std::to_string(std::get<2>(k)) + ";"; return t; }
static std::string look () { open_all(false); begin_transaction(g_m); return text(table()); }

// 64 rows, some dead, some of their chunks free again between the others
static void make_store (const Store& s) {
  run(s, [] {
    open_all(true); begin_transaction(g_m); for (int i = 0; i < 64; i++) insert(i % 5, i * 10, i % 3); commit_transaction(g_m);
    begin_transaction(g_m); for (int64_t u : { 50, 60, 310, 610 }) drop(u); commit_transaction(g_m); vacuum();
    begin_transaction(g_m); drop(70); drop(320); commit_transaction(g_m); return std::string(); });
}

// ROWS rows, a transaction each; or with none said, to the first past the
// 60th that made a page of the files, which it answers
static int fill (int rows) {
  open_all(true, 1L << 40, true);
  for (int i = 0; ; i++) {
    if (i == rows) return i;
    pages = 0; begin_transaction(g_m); insert(i % 5, i * 10, i % 3); commit_transaction(g_m);
    if (rows < 0 && i > 60 && pages) return i;
  }
}
// a store whose next row wants a page the files do not have
static void make_full (const Store& s) {
  std::string said; run(s, [] { return std::to_string(fill(-1)); }, &said);
  run(s, [&] { fill(atoi(said.c_str())); return std::string(); });
}

static std::string hexmap (const Store& s) { std::ifstream h(s.h, std::ios::binary); return std::string((std::istreambuf_iterator<char>(h)), std::istreambuf_iterator<char>()); }
// pages of S its hexmap describes and its data file does not hold: a store cut
// short, which its next consumer may refuse to open (cocolog does)
static long short_by (const Store& s) {
  std::string b = hexmap(s); std::ifstream d(s.d, std::ios::binary | std::ios::ate);
  while (!b.empty() && b.back() == 0) b.pop_back();
  return (long)(b.size() / (PAGE / 16)) - (long)(((int64_t)d.tellg() + PAGE - 1) / PAGE);
}
// controls that still carry a lock: their first byte's low bits, two before
// the byte that ends one
static long locked (const Store& s) { const std::string b = hexmap(s); long n = 0; for (size_t i = 2; i < b.size(); i++) n += (uint8_t)b[i] == 240 && (b[i - 2] & 3); return n; }

// WHAT THE NEXT PROCESS FINDS in S, of a table that was BEFORE and would be
// AFTER. Its first letter is a, b or x for neither, and its second m where
// the open found a writer cut; then what is wrong, or nothing
static std::string next_process (const Store& s, const std::string& before, const std::string& after) {
  std::string said; const long cut_short = short_by(s);
  const bool lived = run(s, [&] {
    const int was = open_all(false); begin_transaction(g_m); Rows now = table(); const std::string t = text(now);
    std::string r = t == before ? "b" : t == after ? "a" : "x"; r += was ? 'm' : '-';
    if (r[0] == 'x') r += "the table is neither (" + std::to_string(now.size()) + " rows); ";
    r += wrong(now); commit_transaction(g_m);
    if (memory_cut(g_m)) r += "still cut; ";
    // another writer, and a vacuum
    begin_transaction(g_m); for (int i = 0; i < 12; i++) insert(i % 4, 100001 + i * 3, i); drop(500); commit_transaction(g_m);
    begin_transaction(g_m); now = table(); std::string w = wrong(now); commit_transaction(g_m); if (w != "") r += "after the next writer: " + w;
    vacuum(); begin_transaction(g_m); Rows then = table(); w = wrong(then); commit_transaction(g_m); if (w != "" || then != now) r += "after a vacuum: " + w;
    return r; }, &said);
  if (!lived) said = "x-the next process did not live; ";
  if (const long n = locked(s)) said += std::to_string(n) + " record(s) still in the killed writer's hands; ";
  if (cut_short > 0) said += "the hexmap describes " + std::to_string(cut_short) + " page(s) more than the data file holds; ";
  return said;
}

// the functions the dying process stood in, the innermost first
static std::string stood () {
  std::ifstream i(CUT_BT); std::string l, r; int n = 0;
  while (n < 4 && std::getline(i, l)) {
    const size_t a = l.find('('), c = l.find('+', a == std::string::npos ? 0 : a);
    if (a == std::string::npos || c == std::string::npos || c == a + 1) continue;
    const std::string f = l.substr(a + 1, c - a - 1);
    if (f.find("cutbuf") != std::string::npos || f.find("Zigurat") != std::string::npos || f.compare(0, 4, "_ZNS") == 0) continue;
    r += f + " < "; n++;
  }
  return r;
}

// ---- 1. a kill at every write ------------------------------------------------------
static void cut_everywhere (const Kind& k, bool say) {
  const Store was = store("-base"), now = store("");
  CUT_BT = base() + "-bt.txt";
  k.store(was);
  std::string before, after; run(was, look, &before);
  copy(was, now); run(now, [&] { open_all(false); k.f(); return std::string(); }); run(now, look, &after);
  long cuts = 0, bad = 0, there = 0, mended = 0, needless = 0; std::string made;
  for (long n = 1; ; n++) {
    copy(was, now);
    if (run(now, [&] { open_all(false, n, true); pages = 0; k.f(); return std::to_string(pages) + " pages made"; }, &made)) break;
    cuts++;
    const std::string r = next_process(now, before, after);
    if (r[0] == 'a') there++;
    if (r[1] == 'm') { mended++; needless += r[0] == 'a'; }
    if (r.size() > 2) { bad++; if (say) printf("     cut %ld: %s\n         %s\n", n, r.c_str() + 2, stood().c_str()); }
  }
  printf("     %s: %ld writes, %s; the transaction there after %ld, the indexes rebuilt after %ld\n", k.name, cuts, made.c_str(), there, mended);
  check(std::string("1. ") + k.name + ": it ran to its end when no kill came", made.find("threw") == std::string::npos, 1);
  check(std::string("1. ") + k.name + (cut_half ? ", half of a write made" : "") + ": wrong after a kill at any write", bad, 0);
  check(std::string("1. ") + k.name + ": and no index rebuilt for a commit past its intention", needless, 0);
  std::remove(CUT_BT.c_str()); remove(was); remove(now);
}

// ---- 2. the process that opens what a killed one left is killed too ------------------
// the writer at every EVERY-th write, and then its opener at every STEP-th
static void cut_twice (const Kind& k, long every, long step) {
  const Store was = store("-base"), left = store("-left"), now = store("");
  CUT_BT = base() + "-bt.txt";
  k.store(was);
  std::string before, after; run(was, look, &before);
  copy(was, now); run(now, [&] { open_all(false); k.f(); return std::string(); }); run(now, look, &after);
  long opens = 0, bad = 0;
  std::string end;
  for (long n = 1 + every / 2; ; n += every) {
    copy(was, left);
    if (run(left, [&] { open_all(false, n, true); k.f(); return std::string(); }, &end)) { bad += end != ""; break; }
    for (long o = 1 + n % step; ; o += step) {
      copy(left, now);
      if (run(now, [&] { open_all(false, o); return std::string(); }, &end)) { bad += end != ""; break; }
      opens++; bad += next_process(now, before, after).size() > 2;
    }
  }
  check(std::string("2. ") + k.name + ": wrong after the opener's kill too, in " + std::to_string(opens) + " openers", bad, 0);
  std::remove(CUT_BT.c_str()); remove(was); remove(left); remove(now);
}

// ---- 3. what is no writer cut ------------------------------------------------------------
static void not_cut () {
  const Store s = store(""); make_store(s); std::string said;
  run(s, [] { open_all(false); begin_transaction(g_m); return std::to_string(memory_cut(g_m)); }, &said);
  check("3. a store whose processes ended is not cut", said == "0", 1);
  // a reader that locks what it reads, killed with its locks
  run(s, [] { open_all(false); begin_transaction(g_m); engine_set_isolation(REPEATABLE_READ); table(); raise(SIGKILL); return std::string(); });
  const long held = locked(s);
  run(s, [] { return std::to_string(open_all(false)); }, &said);
  check("3. nor one whose reader was killed with its 58 rows locked, which are not", held == 58 && said == "0" && locked(s) == 0, 1);
  run(s, [] { open_all(false); begin_transaction(g_m); insert(1, 5555, 1); raise(SIGKILL); return std::string(); });
  run(s, [] { return std::to_string(open_all(false)) + " " + std::to_string(table_cut(g_m, ROW_KEY)); }, &said);
  check("3. one whose writer was killed with a row staged is", said == "1 0", 1);
  run(s, [] { return std::to_string(open_all(false)); }, &said);
  check("3. and once mended, no more", said == "0", 1);
  remove(s);
}

// ---- 4. a death with no time is a death ----------------------------------------------------
// what a kill left through 1.0.5, and what a machine that stops may: the row
// deleted, its time of death never written
static void no_time () {
  const Store s = store(""); make_store(s); std::string said;
  run(s, [] { open_all(false); begin_transaction(g_m); Row r = find(100); online_delete(g_m, &r); commit_transaction(g_m); return std::to_string(r.pointer.address); }, &said);
  { std::fstream d(s.d, std::ios::in | std::ios::out | std::ios::binary); d.seekp(atol(said.c_str()) + 32); const int64_t none = 0; d.write((const char*)&none, 8); }
  run(s, [] { open_all(false); begin_transaction(g_m); return std::to_string(table().count(Key(100, 0, 1))) + " " + std::to_string(table().size()); }, &said);
  check("4. a row whose death has no time is dead", said == "0 57", 1);
  remove(s);
}

// ---- 5. a record 1.0.5 was cut in the making of ------------------------------------------------
// it wrote a control before the marks of its data chunks, so a kill between
// them left a control over chunks still marked free. Made here by hand: some
// rows staged, and the marks of the last one's data as they were before it
static void torn () {
  const Store s = store(""); long bad = 0, stood = 0; std::string before, said;
  for (int rows = 1; rows <= 8; rows++) {
    make_store(s); run(s, look, &before);
    run(s, [&] {
      open_all(false); begin_transaction(g_m); std::string was; int64_t last = 0;
      for (int i = 0; i < rows; i++) { was = hexmap(s); Row r; r.grp = i; r.uid = 9001 + i; online_insert(g_m, ROW_KEY, &r); last = r.pointer.address / 16 + 3; }
      std::fstream h(HEX, std::ios::in | std::ios::out | std::ios::binary); h.seekp(last); h.write(was.data() + last, 2); h.close();
      raise(SIGKILL); return std::string(); });
    stood += locked(s) >= rows; said = next_process(s, before, before); bad += said != "bm";
    if (said != "bm") printf("     %d rows: %s\n", rows, said.c_str());
  }
  check("5. rows stood staged, the last with no data behind its control, eight times", stood, 8);
  check("5. and after the next open the table was not as before, or one still stood", bad, 0);
  remove(s);
}

// ---- 6. a commit is seen at once -------------------------------------------------------------
// a writer killed anywhere, and what the next process reads at once beside
// what one reads a tenth of a second later. Through 1.0.5 one in five differed
static void seen_at_once () {
  const Store s = store(""); unsigned seed = 5; long unseen = 0; int st;
  auto count = [&] { std::string r; run(s, [] { open_all(false); begin_transaction(g_m); return std::to_string(table().size()); }, &r); return r; };
  for (int round = 0; round < 60; round++) {
    int fd[2]; if (pipe(fd)) exit(3);
    fflush(stdout); pid_t p = fork();
    if (p == 0) {
      HEX = s.h; DAT = s.d; open_all(true); int64_t next = 0; if (write(fd[1], "g", 1) != 1) _exit(1);
      while (true) { begin_transaction(g_m); for (int i = 0; i < 400; i++) { insert(next % 10, next, i); next++; } commit_transaction(g_m); }
    }
    char c; if (read(fd[0], &c, 1) != 1) exit(3); close(fd[0]); close(fd[1]);
    usleep(3000 + rand_r(&seed) % 20000); kill(p, SIGKILL); waitpid(p, &st, 0);
    const std::string a = count(); usleep(100000); if (a != count()) unseen++;
  }
  check("6. a killed writer's last commit the next process does not see, of 60", unseen, 0);
  // and with other threads drawing on the clock in bursts, which put it ahead
  // again while the commit waits: no row is written with a birth to come
  std::string said;
  run(s, [] {
    open_all(true, 1L << 40, true); std::atomic<bool> stop(false); std::vector<std::thread> t;
    for (int i = 0; i < 3; i++) t.emplace_back([&] { while (!stop) { for (int k = 0; k < 200; k++) version_time(); usleep(700); } });
    births = early = 0;
    for (int i = 0; i < 400; i++) { begin_transaction(g_m); insert(i % 5, i, 0); commit_transaction(g_m); }
    stop = true; for (auto& x : t) x.join();
    return std::to_string(births >= 400) + " " + std::to_string(early); }, &said);
  check("6. every row was seen as it was written, and none before its time", said == "1 0", 1);
  if (said != "1 0") printf("     %s\n", said.c_str());
  remove(s);
}

static const Kind& kind (const std::string& n) { for (auto& k : KINDS) if (n == k.name) return k; fprintf(stderr, "no kind %s\n", n.c_str()); exit(2); }
struct Section { const char* name; std::function<void ()> f; };
static const std::vector<Section> SECTIONS = {
  { "insert", [] { cut_everywhere(kind("insert"), true); } }, { "delete", [] { cut_everywhere(kind("delete"), true); } },
  { "update", [] { cut_everywhere(kind("update"), true); } }, { "mixed", [] { cut_everywhere(kind("mixed"), true); } },
  { "rollback", [] { cut_everywhere(kind("rollback"), true); } }, { "vacuum", [] { cut_everywhere(kind("vacuum"), true); } },
  { "page", [] { cut_everywhere(kind("page"), true); } },
  { "half", [] { cut_half = true; cut_everywhere(kind("mixed"), true); } },
  { "twice-delete", [] { cut_twice(kind("delete"), 11, 23); } }, { "twice-mixed", [] { cut_twice(kind("mixed"), 97, 41); } },
  { "twice-insert", [] { cut_twice(kind("insert"), 113, 47); } }, { "twice-page", [] { cut_twice(kind("page"), 41, 67); } },
  { "not-cut", not_cut }, { "no-time", no_time }, { "torn", torn }, { "seen-at-once", seen_at_once } };

int main (int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  int red = 0;
  if (argc > 2 && std::string(argv[1]) == "cut") {
    cut_half = argc > 3 && std::string(argv[3]) == "half";
    cut_everywhere(kind(argv[2]), true); red = failures != 0;
  } else {
    std::vector<size_t> todo; std::map<pid_t, size_t> going; std::map<size_t, int> ended;
    for (size_t i = 0; argc < 2 && i < SECTIONS.size(); i++) todo.push_back(i);
    for (int a = 1; a < argc; a++) {
      size_t i = 0; while (i < SECTIONS.size() && std::string(argv[a]) != SECTIONS[i].name) i++;
      if (i == SECTIONS.size()) { fprintf(stderr, "no section %s\n", argv[a]); return 2; }
      todo.push_back(i);
    }
    auto out = [] (pid_t p) { return "/tmp/mvccs-kill-" + std::to_string(p) + ".out"; };
    std::map<size_t, std::string> outs; const size_t wide = std::max(1u, std::thread::hardware_concurrency());
    for (size_t at = 0; at < todo.size() || !going.empty(); ) {
      if (at < todo.size() && going.size() < wide) {
        fflush(stdout); pid_t p = fork();
        if (p == 0) { if (!freopen(out(getpid()).c_str(), "w", stdout)) _exit(9); setvbuf(stdout, nullptr, _IOLBF, 0); SECTIONS[todo[at]].f(); fflush(stdout); _exit(failures != 0); }
        going[p] = todo[at]; outs[todo[at]] = out(p); at++; continue;
      }
      int st; pid_t p = wait(&st); if (p < 0) break;
      ended[going[p]] = st; going.erase(p);
    }
    for (auto& e : ended) {
      if (FILE* f = fopen(outs[e.first].c_str(), "r")) { char line[1024]; while (fgets(line, sizeof line, f)) fputs(line, stdout); fclose(f); std::remove(outs[e.first].c_str()); }
      if (!WIFEXITED(e.second)) printf("FAIL %s ended by signal %d\n", SECTIONS[e.first].name, WTERMSIG(e.second));
      if (!WIFEXITED(e.second) || WEXITSTATUS(e.second) != 0) red++;
    }
  }
  printf(red ? "a writer killed at every write: RED\n" : "a writer killed at every write: all green\n");
  return red != 0;
}
