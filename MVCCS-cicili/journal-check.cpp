// A MACHINE THAT STOPS AT EVERY WRITE IT MAKES (StreamIO/storejournal.hpp). Not a
// process: that is kill-check.cpp's, and it leaves every write it made. When the
// power goes a file is on the disk as it was at its last sync, and of what was
// written since, any part: some sectors of a write and not others, a later write
// and not an earlier one, the file longer or not.
//
// This test stands in front of the C library's pwrite, ftruncate, fsync and
// fdatasync, and keeps what a store's three files and its byte order mark are told,
// in order. A run of transactions goes by once -- sessions opened and closed among
// them -- and what the disk could hold is then made up for a stop at EVERY call there
// was, by the dice, several times over. A process opens each, as after a restart: the
// table must be as it was at the last commit that returned, or as the one under way
// would have left it, and nothing else; every index must hold its rows; and so still
// after another writer, a vacuum and a clean close. One in four is stopped once more
// while it is being opened; one in eight is a process killed there, whose machine
// stops while the next one opens; and where the mark on the disk is the machine's, an
// older release may be the one that opens it, which knows no journal.
//
//   journal_check               every section
//   journal_check NAME ...      those (SECTIONS, below)
//   journal_check before        the same stops over the two files mapped shared, as
//                               through 1.0.12: how many leave it wrong. Not a check
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <random>
#include <set>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <tuple>
#include <unistd.h>
#include <vector>
#include "engine-compat.hpp"
#include "engine.hpp"
#include "filestream.hpp"
#include "mapstream.hpp"
#include "test-store.hpp"
#include "zexception.hpp"

// ---- what the files are told ---------------------------------------------------
// LOST is a sync that was refused: what had not been on the disk may be there and may not,
// page by page, and the next sync says nothing of it, though the kernel has it still. READ
// is the kernel told to let go of what it has: from there on the file reads as the disk
enum Told { WRITE, LENGTH, SYNC, LOST, READ };
struct Op { Told what; int file; int64_t at; std::string bytes; };
static std::vector<Op> LOG;
static std::vector<std::pair<dev_t, ino_t>> WHOSE;      // the hexmap, the data, the journal, the mark
static bool logging = false;
static long refuse_from = 0, refuse_many = 0, calls = 0; // refuse the journal's calls [from, from + many)
static int refuse_with = 0;
static bool refuse_cuts = false;                         // its ftruncate among them
static int refuse_syncs[3] = { 0, 0, 0 };                // and the next N syncs of each file
static int no_room = 0;                                  // a full disk: 1 no file has a block it had not, 2 nor any it has past its end
static long unread_from = 0, unread_many = 0, reads = 0; // refuse the journal's preads [from, from + many)
static std::function<void ()> before_each;

static int file_of (int fd) {
  struct stat st; if (WHOSE.empty() || fstat(fd, &st)) return -1;
  for (size_t i = 0; i < WHOSE.size(); i++) if (WHOSE[i].first == st.st_dev && WHOSE[i].second == st.st_ino) return (int)i;
  return -1;
}
// a call that is to be told; before it, the end of a process may come, and then it is not
static bool told (int file) { if (logging && file >= 0 && before_each) before_each(); return logging && file >= 0; }
typedef std::mt19937_64 Dice;
static Dice* refuse_dice = nullptr;                      // or one in nine of them, by the dice
static bool refused (int file, bool sync = false) { if (!refuse_with || file < 0 || file > 2) return false; if (sync && refuse_syncs[file] > 0) { refuse_syncs[file]--; errno = refuse_with; return true; } if (file != 2 && !(sync && refuse_dice)) return false; if (refuse_dice) { if ((*refuse_dice)() % 9) return false; errno = refuse_with; return true; } calls++; if (calls < refuse_from || calls >= refuse_from + refuse_many) return false; errno = refuse_with; return true; }
template <typename F> static F real (const char* name) { return (F)dlsym(RTLD_NEXT, name); }
extern "C" ssize_t pwrite (int fd, const void* s, size_t n, off_t at) {
  static auto to = real<ssize_t (*) (int, const void*, size_t, off_t)>("pwrite");
  const int f = file_of(fd); struct stat st; if (no_room && f >= 0 && !fstat(fd, &st) && at + (off_t)n > (no_room > 1 ? st.st_size : std::max((off_t)st.st_blocks * 512, st.st_size))) { errno = ENOSPC; return -1; }
  if (refused(f)) { if (refuse_with == ENOSPC && n > 512) return to(fd, s, n / 1024 * 512, at); return -1; }
  if (told(f)) { LOG.push_back({ WRITE, f, (int64_t)at, std::string((const char*)s, n) }); }
  return to(fd, s, n, at);
}
extern "C" ssize_t pread (int fd, void* s, size_t n, off_t at) {
  static auto to = real<ssize_t (*) (int, void*, size_t, off_t)>("pread");
  if (unread_many && file_of(fd) == 2) { reads++; if (reads >= unread_from && reads < unread_from + unread_many) { errno = EIO; return -1; } }
  return to(fd, s, n, at);
}
extern "C" int fallocate (int fd, int how, off_t at, off_t n) {
  static auto to = real<int (*) (int, int, off_t, off_t)>("fallocate");
  if (no_room && file_of(fd) >= 0) { const off_t was = lseek(fd, 0, SEEK_CUR), hole = lseek(fd, at, SEEK_HOLE); lseek(fd, was, SEEK_SET); if (hole >= at + n) return 0; errno = ENOSPC; return -1; }
  return to(fd, how, at, n);
}
extern "C" int ftruncate (int fd, off_t n) noexcept {
  static auto to = real<int (*) (int, off_t)>("ftruncate");
  const int f = file_of(fd); if (refuse_cuts && refused(f)) return -1;
  if (told(f)) { LOG.push_back({ LENGTH, f, (int64_t)n, "" }); }
  return to(fd, n);
}
// (the disk is made of the log: nothing has to wait for the real one)
static void lets_go (int fd, int file);
extern "C" int posix_fadvise (int fd, off_t, off_t, int how) { const int f = file_of(fd); if (how == POSIX_FADV_DONTNEED && told(f)) { lets_go(fd, f); } return 0; }
static int synced (int fd) { const int f = file_of(fd); const bool no = refused(f, true); const int e = errno; if (told(f)) { LOG.push_back({ no ? LOST : SYNC, f, 0, "" }); } errno = e; return no ? -1 : 0; }
extern "C" int fsync (int fd) { return synced(fd); }
extern "C" int fdatasync (int fd) { return synced(fd); }

// ---- what a disk could hold ------------------------------------------------------
static const int FILES = 4;
static std::string BASE[FILES];                          // the files as the log began
static void write_over (std::string& to, int64_t at, const char* s, size_t n) { if (to.size() < (size_t)at + n) to.resize((size_t)at + n); memcpy(&to[(size_t)at], s, n); }

// FILE of the log's first K calls, up to the last sync, asked or refused: what the disk has
// into IS, and what the file was told since. After a refused one the kernel's page and the
// disk's may differ, until something is written in the page again: then all of it is to be
// written. (Which pages were lost is the run's to say, and the same for every stop: a
// process that lets go reads it.)
static bool goes (size_t i, int64_t page) {
  const uint64_t h = (uint64_t)(i + 1) * 0x9E3779B97F4A7C15ull, how = h >> 45 & 3;   // all of them, none, or some
  return how == 0 || (how > 1 && ((h ^ (uint64_t)(page + 1) * 0xC2B2AE3D27D4EB4Full) >> 40 & 1));
}
static std::vector<Op> since_a_sync (int file, size_t k, std::string& is, std::string* as_the_kernel_has = nullptr) {
  size_t after = 0; bool lost = false;
  for (size_t i = k; i-- > 0; ) if (LOG[i].file == file && (LOG[i].what == SYNC || LOG[i].what == LOST)) { if (after == 0) after = i + 1; lost = lost || LOG[i].what == LOST; }
  std::vector<Op> open; std::string has = is; std::set<int64_t> dirty, differ;
  for (size_t i = 0; i < k; i++) {
    const Op& o = LOG[i]; if (o.file != file) continue;
    if (o.what == LENGTH) { has.resize((size_t)o.at); if (i < after && !lost) is.resize((size_t)o.at); if (i >= after) open.push_back(o); else if (lost) for (int64_t p = o.at / 4096; p <= (int64_t)(is.size() / 4096); p++) dirty.insert(p); continue; }
    if (o.what == WRITE) {
      write_over(has, o.at, o.bytes.data(), o.bytes.size());
      if (!lost) { if (i < after) write_over(is, o.at, o.bytes.data(), o.bytes.size()); else open.push_back(o); continue; }
      int64_t from = o.at, to = o.at + (int64_t)o.bytes.size();
      for (int64_t p = o.at / 4096; p * 4096 < o.at + (int64_t)o.bytes.size(); p++) { if (differ.erase(p)) { from = std::min(from, p * 4096); to = std::max(to, std::min((p + 1) * 4096, (int64_t)has.size())); } dirty.insert(p); }
      if (i >= after) open.push_back({ WRITE, file, from, has.substr((size_t)from, (size_t)(to - from)) });
      continue;
    }
    if (!lost) continue;
    if (o.what == READ) { if (dirty.empty()) { has = is; differ.clear(); } continue; }
    // the pages that are to be written, each of them written or let go
    is.resize(has.size());
    for (int64_t p : dirty) {
      if (p * 4096 >= (int64_t)has.size()) continue;
      if (o.what == LOST && goes(i, p)) differ.insert(p); else write_over(is, p * 4096, has.data() + p * 4096, std::min((size_t)4096, has.size() - (size_t)p * 4096));
    }
    dirty.clear();
  }
  if (as_the_kernel_has) *as_the_kernel_has = has;
  return open;
}
static std::string as_written (int file, size_t k) { std::string is = BASE[file], has; since_a_sync(file, k, is, &has); return has; }
static void lets_go (int fd, int file) {
  static auto to = real<ssize_t (*) (int, const void*, size_t, off_t)>("pwrite");
  std::string is = BASE[file]; const bool all = since_a_sync(file, LOG.size(), is).empty();
  if (all) for (size_t at = 0; at < is.size(); ) { const ssize_t n = to(fd, is.data() + at, is.size() - at, (off_t)at); if (n <= 0) abort(); at += (size_t)n; }
  LOG.push_back({ READ, file, 0, "" });
}
// And what the disk could have of it all. Of what came after the last sync: the file's
// length is as it was after some of the calls, and each GRAIN bytes, or each page of 4 KB,
// as they were at some moment since. A sector of the JOURNAL that was being written may
// hold anything (one of the files' may not: the journal has lines, and no disk is a
// store's that loses what it had)
static std::string on_disk (int file, size_t k, Dice& dice, size_t grain) {
  std::string is = BASE[file]; const std::vector<Op> open = since_a_sync(file, k, is);
  if (open.empty()) return is;
  // some moment since: as often the first or the last of them as any other
  const size_t calls = open.size(); auto some = [&] { const uint64_t d = dice(); return d % 4 == 0 ? 0 : d % 4 == 1 ? calls : (size_t)(d / 4 % (calls + 1)); };
  enum { NONE, ALL, BY_GRAIN, BY_PAGE, MOST, IN_ORDER, END_FIRST } const mood = (decltype(NONE))(dice() % 7);
  const size_t known = mood == END_FIRST ? 0 : some();   // the calls its length has heard of
  const size_t moment = some(); const bool spoilt = file == 2 && dice() % 3 == 0, over = mood == END_FIRST || dice() % 3 == 0;
  std::string now = is; std::map<int64_t, std::vector<std::pair<size_t, std::string>>> seen;   // each grain's past, since the sync
  int64_t cut_to = INT64_MAX;                            // what a cut the disk has not heard of took away
  int64_t length = (int64_t)is.size();
  for (size_t j = 0; j < calls; j++) {
    const Op& o = open[j];
    if (o.what == LENGTH) {
      if (o.at < (int64_t)now.size()) {
        // cut: past it the old blocks are the file's until its length says so, and
        // what is written there from here on goes to others; or, on a filesystem
        // that keeps no such order, over them
        if (j >= known && !over) cut_to = std::min(cut_to, o.at);
        for (auto it = seen.lower_bound(o.at / (int64_t)grain); j < known && it != seen.end(); ) it = seen.erase(it);
      }
      now.resize((size_t)o.at); if (j < known) { length = o.at; if (is.size() > (size_t)o.at) is.resize((size_t)o.at); }
      continue;
    }
    if (o.at >= cut_to) { write_over(now, o.at, o.bytes.data(), o.bytes.size()); continue; }
    for (int64_t g = o.at / (int64_t)grain; g * (int64_t)grain < o.at + (int64_t)o.bytes.size(); g++) {
      auto& past = seen[g];
      if (past.empty()) { std::string was = (size_t)g * grain < is.size() ? is.substr((size_t)g * grain, grain) : ""; was.resize(grain); past.push_back({ 0, was }); }
      std::string next = past.back().second; const int64_t from = std::max(o.at, g * (int64_t)grain), to = std::min(o.at + (int64_t)o.bytes.size(), (g + 1) * (int64_t)grain);
      memcpy(&next[(size_t)(from - g * (int64_t)grain)], &o.bytes[(size_t)(from - o.at)], (size_t)(to - from)); past.push_back({ j + 1, next });
    }
    write_over(now, o.at, o.bytes.data(), o.bytes.size());
    if (j < known) length = std::max(length, o.at + (int64_t)o.bytes.size());
  }
  is.resize((size_t)length); int64_t page = -1; size_t pages = 0, nth = 0, from = dice() % (seen.size() * grain / 4096 + 2);
  for (auto& s : seen) {
    const int64_t at = s.first * (int64_t)grain; if (at >= length) continue;
    if (at / 4096 != page) { page = at / 4096; pages = mood == END_FIRST ? (nth++ < from ? 0 : calls) : mood == MOST && dice() % 8 ? calls : some(); }
    const size_t till = mood == NONE ? 0 : mood == ALL ? calls : mood == IN_ORDER ? moment : mood == BY_GRAIN ? some() : pages;
    size_t v = s.second.size() - 1; while (s.second[v].first > till) v--;
    std::string& it = s.second[v].second;
    if (spoilt && s.second.size() > 1 && dice() % 8 == 0) for (size_t b = dice() % grain; b < grain; b++) it[b] = (char)dice();
    memcpy(&is[(size_t)at], it.data(), std::min(grain, (size_t)(length - at)));
  }
  return is;
}

// ---- one table under four indexes, as kill-check.cpp has it ------------------------
static const int64_t PAGE = 8192;
static std::string HEX, DAT;
static uint8_t ROW_KEY[20] = { 2,4,6,8,10,12,14,16,18,20,22,24,26,28,30,32,34,36,38,41 };
static uint8_t KEYS[5][20] = { { 3,5,7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,42 }, { 42,44,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 },
  { 43,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 }, { 44,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 }, { 45,45,46,48,50,52,54,56,58,60,62,64,66,68,70,72,74,76,78,81 } };
static BTreeIndex G, U, C, W;
static BTreeIndex* const X[4] = { &G, &U, &C, &W };
static const char* const XN[4] = { "the plain index", "the unique index", "the composite index", "the wide index" };
static Memory* g_m;
struct Row : public BaseTable {
  int64_t grp = 0, uid = 0, val = 0;
  int64_t pack_size () override { return 24; }
  void pack (Zigurat::binarystream& io) override { io.write_std_long(grp); io.write_std_long(uid); io.write_std_long(val); }
  void unpack (Zigurat::binarystream& io) override { io.read_std_long(grp); io.read_std_long(uid); io.read_std_long(val); }
  void map (void*) override { int64_t ks[2] = { grp, val }; bt_map(&G, grp, pointer.address); bt_map(&U, uid, pointer.address); bt_map_multi(&C, ks, pointer.address); bt_map(&W, uid, pointer.address); }
  void unmap (void*) override { int64_t ks[2] = { grp, val }; bt_unmap(&G, grp, pointer.address); bt_unmap(&U, uid, pointer.address); bt_unmap_multi(&C, ks, pointer.address); bt_unmap(&W, uid, pointer.address); }
};
static void attach (BTreeIndex* x, const char* name, uint8_t* key, int64_t cat, int64_t uniq, int64_t branching, int64_t levels, uint8_t* dep) {
  x->m = g_m; x->name = name; x->hash_key = intern_key(key); x->table_key = ROW_KEY; x->catalogue_id = cat; x->is_unique = uniq; x->branching_factor = branching;
  x->min_degree = branching - 1; x->max_degree = (branching - 1) * 2; x->root_address = -1; x->record_pointer = pointer_null(); x->levels = levels;
  x->is_dependent = 0; x->dep_hash_key = dep ? intern_key(dep) : nullptr; bt_select_record(x);
}
static void name_indexes (void*) { for (BTreeIndex* x : X) trunc_index(x); }
static void remap (void* mm, Pointer* p) { Row r; r.pointer = *p; read_row((Memory*)mm, &r); r.map(nullptr); }

// a mapped store's writes, seen one by one, for `before'
struct seenbuf : public std::streambuf {
  Zigurat::storebuf* to; int file;
  seenbuf (Zigurat::storebuf* b, int f) : to(b), file(f) {}
  int64_t at () { return (int64_t)to->pubseekoff(0, std::ios::cur, std::ios::in | std::ios::out); }
  std::streamsize xsputn (const char* s, std::streamsize n) override { if (told(file)) { LOG.push_back({ WRITE, file, at(), std::string(s, (size_t)n) }); } return to->sputn(s, n); }
  int_type overflow (int_type c) override { const char b = traits_type::to_char_type(c); return xsputn(&b, 1) == 1 ? c : traits_type::eof(); }
  pos_type seekoff (off_type o, std::ios_base::seekdir d, std::ios_base::openmode m) override { return to->pubseekoff(o, d, m); }
  pos_type seekpos (pos_type p, std::ios_base::openmode m) override { return to->pubseekpos(p, m); }
  std::streamsize xsgetn (char* s, std::streamsize n) override { return to->sgetn(s, n); }
  int_type underflow () override { return to->sgetc(); }
  int_type uflow () override { return to->sbumpc(); }
};
struct seenstream : public Zigurat::mapstream {
  Zigurat::storebuf* own; int file;
  seenstream (const std::string& path, std::ios_base::openmode mode, int f) : Zigurat::mapstream(path, mode), own(dynamic_cast<Zigurat::storebuf*>(rdbuf())), file(f) { rdbuf(new seenbuf(own, f)); }
  bool make_room (std::streamsize n) override { return own->make_room(n); }
  bool sync_to_disk () override { if (told(file)) { LOG.push_back({ SYNC, file, 0, "" }); } return true; }
  bool keeps_order () const override { return own->keeps_order(); }
};

typedef Zigurat::storejournal Journal;
static bool plain = false;                               // no journal: `before', and an older release
static const std::string MACHINES = "\xEF\xCD\xAB\x89\x67\x45\x23\x01", JOURNALS = "JOURNAL\n";
static std::string journal_of (const std::string& hex) { return beside(hex, "journal.bin"); }
static std::string mark_of (const std::string& hex) { return beside(hex, "byteorder.bin"); }
static int open_all (bool fresh) {
  const std::ios_base::openmode mode = std::ios::in | std::ios::out | (fresh ? std::ios::trunc : (std::ios_base::openmode)0);
  Zigurat::binarystream *h, *d;
  if (plain) { for (int f = 0; f < 2; f++) { errno = 0; seenstream* made = new seenstream(f ? DAT : HEX, mode, f); if (!made->own->is_open()) throw Zigurat::ZiguratException(1, std::string("a file of the store's cannot be mapped: ") + strerror(errno)); (f ? d : h) = made; } }
  else {
    const std::string files[2] = { HEX, DAT }; Journal::refusal no;
    if (!Journal::open(journal_of(HEX), files, mark_of(HEX), fresh ? Journal::emptied : Journal::kept, true, no)) throw Zigurat::ZiguratException(1, "the store's journal: " + (no.why.empty() ? std::string(strerror(no.error)) : no.why));
    h = new Zigurat::mapstream(HEX, mode); d = new Zigurat::mapstream(DAT, mode);
  }
  g_m = engine_memory_new(); memory_open(g_m, h, d, PAGE); memory_reader_paths(g_m, HEX.c_str(), DAT.c_str());
  begin_transaction(g_m);
  attach(&G, "G", KEYS[0], 640001, 0, 3, 1, nullptr); attach(&U, "U", KEYS[1], 640002, 1, 3, 1, nullptr);
  attach(&C, "C", KEYS[2], 640003, 0, 3, 2, KEYS[3]); attach(&W, "W", KEYS[4], 640004, 1, 65, 1, nullptr);
  commit_transaction(g_m);
  const int was = memory_cut(g_m);
  if (was) { if (table_cut(g_m, ROW_KEY)) rebuild_indexes(g_m, ROW_KEY, name_indexes, remap); memory_mended(g_m); }
  return was;
}
static bool close_all () { return plain || Journal::close(HEX); }

typedef std::tuple<int64_t, int64_t, int64_t> Key;       // uid, grp, val
typedef std::multiset<Key> Rows;
static bool rows_cb (void* u, Pointer* p) { Row r; r.pointer = *p; read_row(g_m, &r); ((Rows*)u)->insert(Key(r.uid, r.grp, r.val)); return true; }
static bool count_cb (void* u, Pointer*) { (*(long*)u)++; return true; }
static Rows table () { Rows r; engine_cursor(g_m, ROW_KEY, &r, rows_cb); return r; }
static long equal (BTreeIndex* x, int64_t k, int64_t k2 = 0) { long n = 0; int64_t ks[2] = { k, k2 }; bt_cursor_equal_multi(x, ks, &n, count_cb); return n; }
static void insert (int64_t grp, int64_t uid, int64_t val) { Row r; r.grp = grp; r.uid = uid; r.val = val; online_insert(g_m, ROW_KEY, &r); }
struct Found { Row r; int64_t uid; bool there; };
static bool find_cb (void* u, Pointer* p) { Found* f = (Found*)u; Row r; r.pointer = *p; read_row(g_m, &r); if (r.uid != f->uid) return true; f->r = r; f->there = true; return false; }
static bool find (int64_t uid, Row& r) { Found f; f.uid = uid; f.there = false; engine_cursor(g_m, ROW_KEY, &f, find_cb); r = f.r; return f.there; }
static void vacuum () { begin_transaction(g_m); truncate_table(g_m, ROW_KEY, name_indexes, remap); commit_transaction(g_m); }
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
template <typename F> static void apart (F f) { std::exception_ptr threw; std::thread t([&] { try { f(); } catch (...) { threw = std::current_exception(); } }); t.join(); if (threw) std::rethrow_exception(threw); }

static int failures = 0;
static void check (const std::string& what, long got, long want) {
  if (got == want) printf("ok   %-88s %ld\n", what.c_str(), got); else { printf("FAIL %-88s got %ld want %ld\n", what.c_str(), got, want); failures++; }
}
static std::string base () { static const std::string b = "/tmp/mvccs-journal-" + std::to_string(getpid()); return b; }
static void place (const std::string& tag) { HEX = base() + tag + "-hexmap.bin"; DAT = base() + tag + "-data.bin"; }
static std::vector<std::string> store () { return { HEX, DAT, journal_of(HEX), mark_of(HEX) }; }
static void sweep () { for (const std::string& f : store()) unlink(f.c_str()); }
static std::string contents (const std::string& path) { std::ifstream i(path, std::ios::binary); return std::string((std::istreambuf_iterator<char>(i)), std::istreambuf_iterator<char>()); }
static void put_there (const std::string& path, const std::string& is) { std::ofstream o(path, std::ios::binary | std::ios::trunc); o << is; }
static std::vector<std::string> kept () { std::vector<std::string> is; for (const std::string& f : store()) is.push_back(contents(f)); return is; }
static void put_back (const std::vector<std::string>& is) { const std::vector<std::string> at = store(); for (size_t f = 0; f < at.size(); f++) put_there(at[f], is[f]); }
static void watch () {
  WHOSE.clear(); for (const std::string& f : store()) { struct stat st; const int fd = open(f.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644); if (fd >= 0) close(fd); if (!stat(f.c_str(), &st)) WHOSE.push_back({ st.st_dev, st.st_ino }); }
}

// ---- 1. a run of transactions, and a stop at every call --------------------------------
// the table after a commit that had returned at that call; and with those the disk
// refused, any of which it may have all the same until it has synced something since
struct Done { size_t at; Rows rows; std::vector<Rows> also; };
static std::vector<Done> DONE;

// one transaction by the dice; false where it was taken back
static bool some_work (Dice& dice, Rows& is, int64_t& next) {
  begin_transaction(g_m); const Rows was = is; const int kind = (int)(dice() % 10);
  auto one = [&] { const auto it = std::next(is.begin(), (long)(dice() % is.size())); return *it; };
  const int adds = kind < 4 ? 1 + (int)(dice() % 6) : kind == 4 ? 60 : 0;
  for (int i = 0; i < adds; i++) { const Key k(next += 7, (int64_t)(dice() % 7), (int64_t)(dice() % 4)); insert(std::get<1>(k), std::get<0>(k), std::get<2>(k)); is.insert(k); }
  for (int i = 0; kind >= 3 && kind < 8 && i < 4 && !is.empty(); i++) {
    const Key k = one(); Row r; if (!find(std::get<0>(k), r)) throw std::runtime_error("a row is not there");
    is.erase(is.find(k)); if (dice() % 2) { online_delete(g_m, &r); continue; }
    Row n = r; n.pointer = pointer_null(); n.val += 1; if (dice() % 2) n.uid = next += 7; online_update(g_m, ROW_KEY, &r, &n); is.insert(Key(n.uid, n.grp, n.val));
  }
  if (kind == 8) { commit_transaction(g_m); vacuum(); return true; }
  if (kind == 9 || dice() % 12 == 0) { rollback_transaction(g_m); is = was; return false; }
  commit_transaction(g_m); return true;
}
static size_t FROM;                                      // no stop before this is anybody's to mend
static void has_now (const Rows& is, const Rows* refused = nullptr) {
  Done d = { LOG.size(), is, {} };
  if (!DONE.empty() && !DONE.back().also.empty()) { bool since = false; for (size_t i = DONE.back().at; i < LOG.size(); i++) since = since || (LOG[i].file == 2 && LOG[i].what == SYNC); if (!since) d.also = DONE.back().also; }
  if (refused) d.also.push_back(*refused);
  DONE.push_back(d);
}
enum Trouble { NO_TROUBLE, COPIED, FLAKY, FIRST_ONES, KILLED, KILLED_THEN };
static std::vector<Rows> UNDER_WAY;                      // what a killed one was at, refused or not
static void run_by (unsigned seed, int sessions, int each, Trouble trouble = NO_TROUBLE) {
  Dice dice(seed); Rows is; int64_t next = 0; LOG.clear(); DONE.clear(); sweep(); FROM = 0;
  for (std::string& b : BASE) b.clear();
  put_there(mark_of(HEX), BASE[3] = MACHINES); watch();
  const bool copied = trouble == COPIED || trouble == FIRST_ONES, first_ones = trouble == FIRST_ONES || trouble == KILLED_THEN, dies = trouble == KILLED || trouble == KILLED_THEN;
  if (copied) {
    // a store that was copied here, all of it in the kernel's hands: from the first
    // commit on it is a store all the same
    apart([&] { open_all(true); for (int i = 0; i < 12; i++) some_work(dice, is, next); close_all(); });
    for (int f = 0; f < 2; f++) { const std::string all = contents(store()[(size_t)f]); for (size_t at = 0; at < all.size(); at += 65536) LOG.push_back({ WRITE, f, (int64_t)at, all.substr(at, 65536) }); }
  }
  logging = true; has_now(is);
  for (int s = 0; s < sessions; s++) apart([&] {
    // one call in nine to the journal is refused, half of the cuts, and as many syncs of
    // the files; or the first sync of each file, and then none
    if (trouble == FLAKY) { refuse_with = EIO; refuse_cuts = true; refuse_dice = &dice; }
    // killed at one of its calls, in the middle of whatever that is, or right behind the
    // sync that was refused: what the kernel has of its files then is what the next one opens
    std::vector<std::string> at_the_kill; size_t before = 0; const size_t from = LOG.size(), life = 1 + dice() % 90;
    if (dies && s + 1 < sessions) before_each = [&] { if (trouble == KILLED ? LOG.size() - from < life : LOG.size() == from || LOG.back().what != LOST || LOG.back().file != 2) return; logging = false; at_the_kill = kept(); before = DONE.size(); };
    for (int i = 0; ; i++) try { open_all(s == 0 && !copied); break; } catch (const std::exception&) { if (trouble != FLAKY || i > 50) throw; }
    if (dies && s > 0) {
      // the table is as its last commit left it, or the one it died in
      begin_transaction(g_m); const Rows now = table(); commit_transaction(g_m);
      bool known = now == DONE.back().rows; for (const Rows& r : UNDER_WAY) known = known || now == r;
      if (!known) throw std::runtime_error("after a kill the table is neither"); is = now;
    }
    has_now(is);
    if (first_ones) { refuse_with = EIO; for (int& n : refuse_syncs) n = 1; }
    const int turns = trouble == FLAKY && s % 5 == 3 ? 0 : each;   // one that only reads
    for (int i = 0; i < turns; i++) {
      const Rows was = is;
      try { const bool done = some_work(dice, is, next); has_now(is); if (copied && done && FROM == 0) for (const Op& o : LOG) if (o.file == 2 && o.what == SYNC) FROM = LOG.size(); }
      catch (const std::exception& e) { if ((trouble != FLAKY && !first_ones) || !strstr(e.what(), "could not be put on the disk")) throw; const Rows asked = is; rollback_transaction(g_m); is = was; has_now(is, &asked); }
    }
    if (dies && s + 1 < sessions) {
      logging = false; before_each = nullptr; refuse_with = 0;
      if (at_the_kill.empty()) { at_the_kill = kept(); before = DONE.size(); }
      const Done& then = DONE[std::min(before, DONE.size() - 1)]; UNDER_WAY = then.also; UNDER_WAY.push_back(then.rows); DONE.resize(before);
      DONE.push_back({ LOG.size(), DONE.back().rows, UNDER_WAY });   // the disk may have it
      close_all(); put_back(at_the_kill); logging = true; return;
    }
    // every other one ends without a word, and the next finds the journal
    if (s % 2 == 0) close_all(); else if (!plain) { logging = false; refuse_with = 0; const std::vector<std::string> left = kept(); close_all(); put_back(left); logging = true; }
    refuse_with = 0; refuse_cuts = false; refuse_dice = nullptr;
    has_now(is);
  });
  logging = false; close_all();
}

// WHAT THE NEXT PROCESS MAKES OF THE STORE at HEX: "" for the table of one of
// DONE's from A to B, all else in order; and the table it leaves
static Rows LEFT;
static std::string restart (size_t a, size_t b) {
  try {
    std::string said;
    apart([&] {
      open_all(false); begin_transaction(g_m); Rows now = table(); bool known = false;
      for (size_t i = a; i <= b && !known; i++) { known = DONE[i].rows == now; for (const Rows& r : DONE[i].also) known = known || r == now; }
      if (!known) said += "the table is neither (" + std::to_string(now.size()) + " rows, " + std::to_string(DONE[a].rows.size()) + " promised); ";
      said += wrong(now); commit_transaction(g_m);
      begin_transaction(g_m); for (int i = 0; i < 12; i++) insert(i % 4, 1000001 + i * 3, i); if (!now.empty()) { Row r; if (find(std::get<0>(*now.begin()), r)) online_delete(g_m, &r); } commit_transaction(g_m);
      begin_transaction(g_m); now = table(); std::string w = wrong(now); commit_transaction(g_m); if (w != "") said += "after the next writer: " + w;
      vacuum(); begin_transaction(g_m); if (table() != now || wrong(now) != "") said += "after a vacuum: " + wrong(now); commit_transaction(g_m); LEFT = now;
      if (!close_all()) said += "it would not close; ";
      if (!plain) apart([&] { open_all(false); begin_transaction(g_m); if (table() != now || wrong(now) != "") said += "opened again: " + wrong(now); commit_transaction(g_m); close_all(); });
    });
    return said;
  } catch (const std::exception& e) { return std::string("it threw: ") + e.what(); }
}

// JOURNAL_SAY=1: each call there was; JOURNAL_HOW, _CALL and _DICE, one stop alone (its seed)
static long asked (const char* name, long otherwise) { const char* s = getenv(name); return s ? atol(s) : otherwise; }
static void say_log (size_t from) {
  static const char* const WHAT[] = { "written", "its length", "synced", "a sync REFUSED", "let go of" }, *const FILE[] = { "hexmap", "data", "journal", "mark" };
  for (size_t i = from; asked("JOURNAL_SAY", 0) && i < LOG.size(); i++) printf("     %zu: %s %s, %zu at %lld\n", i, FILE[LOG[i].file], WHAT[LOG[i].what], LOG[i].bytes.size(), (long long)LOG[i].at);
}
// a stop at the log's K-th call, by SEED: the disk, a restart -- one in four of them
// stopped as well -- and what is wrong, said on stdout. In a process of its own
static int stopped_at (size_t k, unsigned long seed) {
  Dice dice(seed); const std::string tag = "-" + std::to_string(k) + "-" + std::to_string(seed); const size_t grain = plain ? 4096 : 512;
  const int how = (int)(dice() % 8); const bool again = how < 2, killed = how == 2 && !plain;
  std::vector<std::string> is; for (int f = 0; f < FILES; f++) is.push_back(killed ? as_written(f, k) : on_disk(f, k, dice, grain));
  size_t a = 0; while (a + 1 < DONE.size() && DONE[a + 1].at <= k) a++;
  size_t b = a; while (b + 1 < DONE.size() && DONE[b].at <= k) b++;
  place(tag); put_back(is);
  if (again || killed) {
    // stopped, or killed with its last writes in the kernel's hands; and the machine
    // stops as the next one opens it
    const size_t at = dice() % 40, from = killed ? k : 0; fflush(stdout); pid_t p = fork();
    if (p == 0) {
      if (killed) LOG.resize(k); else { LOG.clear(); for (int f = 0; f < FILES; f++) BASE[f] = is[f]; }
      watch(); logging = true;
      before_each = [&] { if (LOG.size() - from < at) return; logging = false; say_log(from); fflush(stdout); std::vector<std::string> then; for (int f = 0; f < FILES; f++) then.push_back(on_disk(f, LOG.size(), dice, grain)); sweep(); put_back(then); _exit(0); };
      try { apart([] { open_all(false); }); } catch (const std::exception&) { }
      _exit(0);
    }
    int st; waitpid(p, &st, 0);
  }
  // and where the mark says that the files are whole, they are, to one who reads no
  // more and writes them; and no journal is poured over what that one wrote
  const bool older = !plain && contents(mark_of(HEX)) == MACHINES && dice() % 3 == 0;
  if (older) plain = true;
  std::string w = restart(a, b);
  if (older && w == "") { plain = false; try { apart([&] { open_all(false); begin_transaction(g_m); const Rows now = table(); if (now != LEFT) w += "what the older release wrote is not there; "; w += wrong(now); commit_transaction(g_m); close_all(); }); } catch (const std::exception& e) { w += std::string("after the older release it threw: ") + e.what(); } }
  sweep();
  if (w != "") printf("     call %zu, seed %lu%s%s: %s\n", k, seed, again ? ", stopped again as it opened" : killed ? ", killed, and stopped as the next one opened" : "", older ? ", opened by an older release" : "", w.substr(0, 300).c_str());
  fflush(stdout); return w != "";
}
static long stops (int times, size_t every, unsigned long seed, long& made) {
  std::set<pid_t> out; long bad = 0; made = 0; fflush(stdout);
  auto one_in = [&] { int st; const pid_t p = wait(&st); out.erase(p); bad += !WIFEXITED(st) || WEXITSTATUS(st) != 0; if (!WIFEXITED(st)) printf("     a restart died of signal %d\n", WTERMSIG(st)); };
  size_t among = 0;
  for (size_t k = FROM; k <= LOG.size(); k += every) {
    // between two writes to one of the files the journal is whole and synced: one in
    // twenty of those says it
    if (k > 0 && k < LOG.size() && LOG[k].what == WRITE && LOG[k].file < 2 && LOG[k - 1].what == WRITE && LOG[k - 1].file == LOG[k].file && among++ % 20) continue;
    // while a group is on its way out more often, and a new epoch's first most
    int more = times; bool header = false, group = false;
    for (size_t i = k; i-- > 0 && !(LOG[i].file == 2 && LOG[i].what == SYNC); ) if (LOG[i].file == 2 && LOG[i].what == WRITE) (LOG[i].at ? group : header) = true;
    if (group) more *= header ? 12 : 3;
    for (int t = 0; t < more; t++) {
      if (out.size() >= 4) one_in();
      const pid_t p = fork(); if (p == 0) { alarm((unsigned)asked("JOURNAL_ALARM", 20)); _exit(stopped_at(k, seed + (unsigned long)t * 1000003UL + k)); }
      out.insert(p); made++;
    }
  }
  while (!out.empty()) one_in();
  return bad;
}
static void stops_everywhere () {
  // a checkpoint every sixteen blocks, in the middle of a transaction as often as
  // not; one every few groups; and one at a close alone, of a few sessions and of many
  const struct { const char* limit; const char* name; int sessions, each; size_t every; int times; Trouble trouble; } HOW[] = {
    { "65536", "a checkpoint every 64 KB", 4, 22, 3, 1, NO_TROUBLE }, { "262144", "a checkpoint every 256 KB", 4, 22, 1, 1, NO_TROUBLE },
    { "67108864", "none but at a close", 4, 22, 1, 2, NO_TROUBLE }, { "67108864", "a close every four transactions", 24, 4, 1, 1, NO_TROUBLE },
    { "67108864", "over a store copied there", 2, 12, 1, 2, COPIED }, { "131072", "a disk that refuses now and then", 6, 22, 1, 1, FLAKY },
    { "67108864", "one that refuses each file's first sync", 3, 8, 1, 2, FIRST_ONES },
    { "67108864", "and nothing after it, the store closed", 14, 3, 1, 3, FIRST_ONES }, { "67108864", "or its process killed there", 24, 4, 1, 3, KILLED_THEN }, { "131072", "each process killed at one of its calls", 40, 8, 1, 1, KILLED } };
  long nth = 0;
  for (const auto& how : HOW) {
    if (const long one = asked("JOURNAL_HOW", 0)) if (++nth != one) continue;
    setenv("ZIGURATIP_JOURNAL_LIMIT", how.limit, 1); place(""); long made, groups = 0;
    run_by((unsigned)asked("JOURNAL_SEED", 11), how.sessions, how.each, how.trouble); for (const Op& o : LOG) groups += o.what == SYNC && o.file == 2;
    say_log(0);
    if (const long one = asked("JOURNAL_CALL", 0)) { stopped_at((size_t)one, (unsigned long)asked("JOURNAL_DICE", 0)); sweep(); continue; }
    const long bad = stops((int)asked("JOURNAL_TIMES", 1) * how.times, how.every * (size_t)asked("JOURNAL_EVERY", 1), 99, made);
    printf("     %zu calls, %ld of them syncs of the journal, %zu transactions\n", LOG.size(), groups, DONE.size());
    check(std::string("1. stops at every call, ") + how.name + ": of " + std::to_string(made) + " wrong", bad, 0); sweep();
  }
  unsetenv("ZIGURATIP_JOURNAL_LIMIT");
}

// ---- 2. a disk that refuses ------------------------------------------------------------
// the journal's N-th call is refused, for every N of a commit's and the next one's. A
// commit that was refused is none for ever: not after the next one, nor where there is no
// next one, the process killed or its store closed
static void refusals () {
  const struct { int with; const char* name; long many; bool cuts; } HOW[] = { { ENOSPC, "a full disk", 2, false }, { EIO, "a sync that fails", 1, false }, { EIO, "a sync and the cut after it", 2, true }, { EIO, "one that fails six times", 6, false } };
  static const char* const THEN[] = { "another commit, and killed", "killed there", "closed there" };
  for (const auto& how : HOW) {
    long wrong_ones = 0, refused_ones = 0, met = 0;
    for (long n = 1; n <= 8; n++) for (int then = 0; then < 3; then++) {
      fflush(stdout); pid_t p = fork();
      if (p == 0) {
        setenv("ZIGURATIP_JOURNAL_LIMIT", n % 2 ? "65536" : "67108864", 1); place("-r" + std::to_string(n)); sweep(); put_there(mark_of(HEX), MACHINES); watch(); std::string said; long times = 0;
        apart([&] {
          open_all(true); Rows is; int64_t next = 0; Dice dice(5); for (int i = 0; i < 6; i++) some_work(dice, is, next);
          refuse_with = how.with; refuse_cuts = how.cuts; refuse_from = n; refuse_many = how.many; calls = 0;
          for (int i = 0; i < 6 && (then == 0 || times == 0); i++) {
            const Rows was = is;
            try { some_work(dice, is, next); } catch (const std::exception& e) { times++; if (!strstr(e.what(), "could not be put on the disk")) said += std::string("it says ") + e.what() + "; "; rollback_transaction(g_m); is = was; }
            begin_transaction(g_m); if (table() != is) said += "a refused commit left something; "; said += wrong(is); commit_transaction(g_m);
          }
          refuse_with = 0; refuse_cuts = false;
          if (then == 0) { begin_transaction(g_m); insert(1, 5000000, 1); commit_transaction(g_m); is.insert(Key(5000000, 1, 1)); }
          if (then == 2 && !close_all()) said += "it would not close; ";
          // and now it stops, or has ended: what the disk took is there
          const std::vector<std::string> left = kept(); place("-R" + std::to_string(n)); put_back(left);
          DONE.clear(); LOG.clear(); has_now(is); said += restart(0, 0); sweep();
        });
        if (said != "") printf("     %s at the journal's call %ld, %s: %s\n", how.name, n, THEN[then], said.substr(0, 300).c_str());
        place("-r" + std::to_string(n)); sweep(); fflush(stdout); _exit((said != "" ? 1 : 0) | (times ? 2 : 0));
      }
      int st; waitpid(p, &st, 0); met++; if (!WIFEXITED(st)) { wrong_ones++; printf("     died of signal %d\n", WTERMSIG(st)); } else { wrong_ones += WEXITSTATUS(st) & 1; refused_ones += (WEXITSTATUS(st) & 2) != 0; }
    }
    check(std::string("2. ") + how.name + ", at each of the journal's first 8 calls, " + std::to_string(met) + " runs: wrong", wrong_ones, 0);
    check("     and a commit was refused in some", refused_ones > 0, 1);
  }
}
// a journal the disk cannot read is not one that ends there: the open is refused, and
// has lost nothing
static void left_by_a_killed_one (int rows) {
  sweep(); put_there(mark_of(HEX), MACHINES); fflush(stdout); pid_t p = fork();
  if (p == 0) { try { apart([&] { open_all(true); for (int i = 0; i < rows; i++) { begin_transaction(g_m); insert(i % 7, i, i % 4); commit_transaction(g_m); } }); } catch (...) { } _exit(0); }
  int st; waitpid(p, &st, 0);
}
// N more by the next one, killed as well
static void and_more (int first, int n) {
  fflush(stdout); pid_t p = fork();
  if (p == 0) { try { apart([&] { open_all(false); for (int i = 0; i < n; i++) { begin_transaction(g_m); insert(i % 7, first + i, i % 4); commit_transaction(g_m); } }); } catch (...) { _exit(1); } _exit(0); }
  int st; waitpid(p, &st, 0);
}
static long rows_there () { long n = -1; apart([&] { open_all(false); begin_transaction(g_m); const Rows is = table(); n = wrong(is) == "" ? (long)is.size() : -2; commit_transaction(g_m); close_all(); }); return n; }
static std::string opening (Journal::beginning how, bool& got) {
  const std::string files[2] = { HEX, DAT }; Journal::refusal no; got = Journal::open(journal_of(HEX), files, mark_of(HEX), how, true, no);
  return !no.why.empty() ? no.why : no.error ? strerror(no.error) : "";
}
static void unread () {
  place("-u"); left_by_a_killed_one(50); const std::vector<std::string> left = kept(); bool got; std::string wrongs;
  for (long n = 1; n < 40; n++) {
    put_back(left); watch(); unread_from = n; unread_many = 1; reads = 0; const std::string why = opening(Journal::kept, got); const bool met = reads >= n; unread_many = 0; if (got) close_all();
    if (!met) { check("5. (the journal is read more than once)", n > 2, 1); break; }
    if (got || why.find(strerror(EIO)) == std::string::npos) wrongs += "read " + std::to_string(n) + ": " + (got ? "opened" : why) + "; ";
    if (rows_there() != 50) wrongs += "read " + std::to_string(n) + ": and then its rows are not there; ";
  }
  if (wrongs != "") printf("     %s\n", wrongs.substr(0, 400).c_str());
  check("5. a journal the disk will not read refuses the store, which is whole after", wrongs == "", 1); sweep();
}

// ---- 3. what a process does not keep, and what it leaves behind ---------------------------
// the memory of its own that the image of the data file stands in, in KB: what lies over
// the file, and the rest of a piece, which begins where that ends and is no longer than
// 16 MB in all. -1 where nothing says
static long image_memory () {
  std::ifstream i("/proc/self/smaps"); std::string l, end; bool its = false; long sum = i ? 0 : -1; unsigned long long piece = 0;
  while (std::getline(i, l)) {
    const size_t dash = l.find('-'), space = l.find(' ');
    if (dash != std::string::npos && space != std::string::npos && dash < space && l.find(':') > space) {
      const unsigned long long from = strtoull(l.c_str(), nullptr, 16); const bool file = l.find(DAT) != std::string::npos;
      its = file || (its && l.compare(0, dash, end) == 0 && from < piece + (1 << 24)); if (file) piece = from; end = l.substr(dash + 1, space - dash - 1); }
    else if (its && l.compare(0, 10, "Anonymous:") == 0) sum += atol(l.c_str() + 10);
  }
  return sum;
}
static void leavings () {
  place("-l"); sweep(); setenv("ZIGURATIP_JOURNAL_LIMIT", "1048576", 1);
  apart([] {
    open_all(true); Rows is; long most = 0;
    for (int t = 0; t < 30; t++) { begin_transaction(g_m); for (int i = 0; i < 400; i++) insert(i % 7, t * 1000 + i, i % 4); commit_transaction(g_m); most = std::max(most, image_memory()); }
    const long store = (long)((contents(DAT).size() + contents(HEX).size()) / 1024);
    printf("     a store of %ld KB, %ld KB of it in memory at most\n", store, most);
    check("3. an image does not come to hold the store", most < 0 || (store > 6000 && most > 0 && most < 2500), 1);
    check("3. closed, the files are whole and the journal is empty", close_all() && contents(journal_of(HEX)).size() <= 4096, 1);
  });
  const std::string h = contents(HEX), d = contents(DAT);
  apart([] { open_all(false); begin_transaction(g_m); table(); commit_transaction(g_m); close_all(); });
  check("3. a process that only reads changes neither file", h == contents(HEX) && d == contents(DAT), 1);
  // a second opener is refused; the first is this process
  apart([] { open_all(false); fflush(stdout); pid_t p = fork(); if (p == 0) { bool got; const std::string why = opening(Journal::kept, got); _exit(got ? 1 : why.find("open in another process") == std::string::npos ? 2 : 0); }
    int st; waitpid(p, &st, 0); check("3. a second process is refused, by name", WIFEXITED(st) ? WEXITSTATUS(st) : -1, 0); close_all(); });
  // files gone, or not this journal's
  left_by_a_killed_one(50); const std::vector<std::string> left = kept(), files = store(); struct stat sb; bool got;
  auto refused_as = [&] (const char* what, const char* says, Journal::beginning how) {
    const std::string why = opening(how, got); if (got) close_all(); if (got || why.find(says) == std::string::npos) printf("     %s: %s\n", what, got ? "opened" : why.c_str()); return !got && why.find(says) != std::string::npos; };
  bool all = true;
  for (int gone = 1; gone < 4; gone++) for (Journal::beginning how : { Journal::kept, Journal::begun }) {
    put_back(left); for (int f = 0; f < 2; f++) if (gone >> f & 1) unlink(files[(size_t)f].c_str());
    all = refused_as("a file gone", "is gone", how) && left[2] == contents(files[2]) && left[3] == contents(files[3]) && all;
    for (int f = 0; f < 2; f++) all = (stat(files[(size_t)f].c_str(), &sb) != 0) == (gone >> f & 1) && all;
  }
  check("3. a file gone, or both, and the journal is not poured over an empty one", all, 1);
  put_back(left); check("     put back, it is all there", rows_there(), 50);
  put_back(left); unlink(files[2].c_str()); all = refused_as("its journal gone", "is gone, and with it", Journal::kept) && stat(files[2].c_str(), &sb) != 0 && contents(files[0]) == left[0] && contents(files[1]) == left[1];
  check("3. its journal gone, the store is refused and nothing made", all, 1);
  put_there(files[2], left[2]); check("     put back, it is all there", rows_there(), 50);
  put_back(left); unlink(files[2].c_str()); setenv("ZIGURATIP_JOURNAL", "0", 1); all = refused_as("its journal gone, and none wanted", "is gone, and with it", Journal::kept); unsetenv("ZIGURATIP_JOURNAL");
  check("     and to one that wants none", all, 1);
  put_back(left); unlink(files[2].c_str()); unlink(files[3].c_str()); opening(Journal::kept, got); check("     and without its mark it opens as it is", got, 1); close_all();
  // a backup's files, whole by their mark, over a killed store's
  put_back(left); check("(its rows)", rows_there(), 50); const std::vector<std::string> whole = kept();
  put_back(left); put_there(files[0], whole[0]); put_there(files[1], whole[1]); put_there(files[3], whole[3]);
  all = refused_as("a backup over it", "not of one store", Journal::kept) && contents(files[0]) == whole[0] && contents(files[1]) == whole[1];
  check("3. files put back from a backup beside a journal that has commits are refused", all, 1);
  unlink(files[2].c_str()); check("     and the journal removed, they open", rows_there(), 50);
  put_back(left); put_there(files[3], MACHINES); check("     or, their mark made anew, JOURNAL written into it", refused_as("a mark made anew", "write JOURNAL", Journal::kept) && (put_there(files[3], JOURNALS), rows_there()) == 50, 1);
  // the same of a store that nobody closes: its mark says JOURNAL there and in the backup
  put_back(left); and_more(1000, 20); const std::vector<std::string> backup = kept(); and_more(2000, 20); const std::vector<std::string> now = kept();
  auto put_two = [&] (const std::vector<std::string>& is) { put_there(files[0], is[0]); put_there(files[1], is[1]); };
  put_two(backup); all = refused_as("a backup's two files", "not of one moment", Journal::kept) && contents(files[0]) == backup[0] && contents(files[1]) == backup[1] && contents(files[2]) == now[2];
  put_there(files[3], backup[3]); check("3. and so are a killed store's, whose mark says nothing", all && refused_as("and its mark", "not of one moment", Journal::kept), 1);
  put_back(now); put_there(files[0], backup[0]); check("     and the hexmap alone", refused_as("a backup's hexmap", "not of one moment", Journal::kept), 1);
  put_back(now); and_more(3000, 600); and_more(4000, 1); const std::vector<std::string> longer = kept(); put_there(files[1], now[1]); check("     and the data file, where the store has grown since", now[1].size() < longer[1].size() && refused_as("a backup's data", "not of one moment", Journal::kept), 1);
  put_there(files[2], backup[2]); put_two(backup); check("     with the backup's own journal they open", rows_there(), 70);
  put_back(now); put_two(backup); unlink(files[2].c_str()); unlink(files[3].c_str()); check("     and with none, as they were", rows_there(), 50);
  put_back(now); check("     and what was there, put back", rows_there(), 90);
  // killed as its journal is written into its files: they are at no moment of theirs, and
  // the next one writes it all again
  { long cut = 0, bad = 0;
    for (size_t at = 1; at < 400; at += 1 + at / 12) {
      put_back(now); fflush(stdout); pid_t p = fork();
      if (p == 0) { watch(); LOG.clear(); logging = true; before_each = [&] { if (LOG.size() >= at) _exit(7); }; try { apart([] { open_all(false); close_all(); }); } catch (...) { } _exit(0); }
      int st; waitpid(p, &st, 0); if (!WIFEXITED(st) || WEXITSTATUS(st) != 7) break;
      cut++; bad += rows_there() != 90; }
    check("3. (killed at one call and another as it opens)", cut > 10, 1); check("     the next one has it all", bad, 0); }
  // opened on a disk that has no room: for the word that the files are being written, the
  // first of a process whose journal was copied here; or for what makes a file longer
  { setenv("ZIGURATIP_JOURNAL_LIMIT", "67108864", 1); left_by_a_killed_one(50); and_more(1000, 600); setenv("ZIGURATIP_JOURNAL_LIMIT", "1048576", 1); const std::vector<std::string> more = kept(); put_back(more); watch(); no_room = 2; std::string why = opening(Journal::kept, got); no_room = 0; if (got) close_all();
    check("3. no room to say that the files are written: refused, and they are not", !got && why.find(strerror(ENOSPC)) != std::string::npos && contents(files[0]) == more[0] && contents(files[1]) == more[1] && contents(files[2]) == more[2], 1); check("     and with room it is all there", rows_there(), 650);
    put_back(more); if (truncate(files[1].c_str(), (off_t)more[1].size() - 4096)) failures++; check("3. nor is a data file that was cut short one of its files", refused_as("a data file cut short", "not of one moment", Journal::kept), 1);
    left_by_a_killed_one(50); watch(); no_room = 1; why = opening(Journal::kept, got); no_room = 0; if (got) close_all();
    check("3. a killed one's journal has the room, its files have not: refused, being written", !got && why.find(strerror(ENOSPC)) != std::string::npos && contents(files[2]).size() > left[2].size(), 1); check("     and with room it is all there", rows_there(), 50); }
  // two moments of one store whose hexmaps are the same: the last commit's time tells them apart
  { sweep(); put_there(files[3], MACHINES); std::vector<std::string> first;
    for (int i = 0; i < 2; i++) { opening(Journal::kept, got); { Zigurat::mapstream h(HEX), d(DAT); if (!i) h.write("the rows and whether they live..", 32); d.write(i ? "the second time.................." : "the first time...................", 32); d.stamp(0); d.sync_to_disk(); } if (!i) first = kept(); }
    fflush(stdout); pid_t p = fork(); if (p == 0) { opening(Journal::kept, got); Zigurat::mapstream* h = new Zigurat::mapstream(HEX); Zigurat::mapstream* d = new Zigurat::mapstream(DAT); d->stamp(0); d->seekp(16); d->write("and killed", 10); d->sync_to_disk(); (void)h; _exit(0); }
    int st; waitpid(p, &st, 0); const std::vector<std::string> now = kept(); check("3. (two moments of one store, with one hexmap)", first[0] == now[0] && first[1].size() == now[1].size() && first[1] != now[1] && now[2].size() > 4096, 1);
    put_there(files[1], first[1]); check("3. the earlier one's files beside the later one's journal are refused", refused_as("of another moment", "not of one moment", Journal::kept), 1); put_back(now); opening(Journal::kept, got); close_all(); check("     and its own are not", got && contents(files[1]).substr(16, 10) == "and killed", 1); }
  // (and the engine says where that is)
  { left_by_a_killed_one(5); and_more(100, 2); const std::vector<std::string> is = kept(); int64_t at = -1, words[2] = { -1, 0 }; memcpy(&at, &is[2][56], 8); if (at >= 0 && (size_t)at + 16 <= is[1].size()) memcpy(words, &is[1][(size_t)at], 16); check("3. it is where the engine keeps it", at > 0 && words[1] > 1600000000000000, 1); }
  // one file without the other, and nothing in the journal
  all = true;
  for (int gone = 0; gone < 2; gone++) for (int none = 0; none < 2; none++) {
    put_back(whole); unlink(files[(size_t)gone].c_str()); if (none) { unlink(files[2].c_str()); setenv("ZIGURATIP_JOURNAL", "0", 1); }
    all = refused_as("one file gone", "is nothing without it", Journal::kept) && stat(files[(size_t)gone].c_str(), &sb) != 0 && contents(files[(size_t)(1 - gone)]) == whole[(size_t)(1 - gone)] && all; unsetenv("ZIGURATIP_JOURNAL");
  }
  check("3. a file gone and nothing in the journal, or none: refused, and none made", all, 1);
  // a journal that is gone, where no other can be made
  put_back(left); unlink(files[2].c_str());
  { const std::string two[2] = { HEX, DAT }, nowhere = base() + "-no-such-place/journal.bin"; Journal::refusal no;
    check("3. a journal gone, where none can be made: refused", !Journal::open(nowhere, two, mark_of(HEX), Journal::kept, true, no) && no.why.find("is gone, and with it") != std::string::npos, 1);
    put_back(whole); check("     and a store that lacks none opens without one", Journal::open(nowhere, two, mark_of(HEX), Journal::kept, true, no) && no.why.find("cannot be made") != std::string::npos, 1); }
  // a store emptied, or begun anew
  put_back(left); opening(Journal::emptied, got); check("3. emptied, whatever its journal holds", got, 1); close_all(); check("     it has no rows", rows_there(), 0);
  put_back(whole); unlink(files[1].c_str()); opening(Journal::begun, got); check("3. begun anew where its journal holds nothing", got && contents(files[0]).empty(), 1); close_all();
  // whose the journal is
  put_back(whole); unlink(files[2].c_str()); chmod(files[1].c_str(), 0640); const mode_t mask = umask(0); opening(Journal::kept, got); close_all(); umask(mask);
  stat(files[2].c_str(), &sb); check("3. a journal made beside a store has the store's mode", sb.st_mode & 0777, 0640);
  sweep(); unsetenv("ZIGURATIP_JOURNAL_LIMIT");
  // a killed process's journal, met by one that wants none
  place("-n"); sweep(); put_there(mark_of(HEX), MACHINES); fflush(stdout); pid_t p = fork();
  if (p == 0) { try { apart([] { open_all(true); begin_transaction(g_m); for (int i = 0; i < 50; i++) insert(i % 7, i, i % 4); commit_transaction(g_m); }); } catch (...) { } _exit(0); }
  int st; waitpid(p, &st, 0); check("3. (a killed process's rows are in its journal alone)", contents(DAT).empty() && contents(journal_of(HEX)).size() > 4096, 1);
  setenv("ZIGURATIP_JOURNAL", "0", 1);
  apart([] { open_all(false); begin_transaction(g_m); const Rows is = table(); check("3. with ZIGURATIP_JOURNAL=0 they are there", (long)is.size(), 50); check("     and in the files", contents(DAT).size() > 50 * 24 && wrong(is) == "", 1); insert(1, 777, 1); commit_transaction(g_m); });
  check("     and nothing is written to the journal", (long)contents(journal_of(HEX)).size(), 4096);
  unsetenv("ZIGURATIP_JOURNAL");
  apart([] { open_all(false); begin_transaction(g_m); check("     and the next process with one has it all", (long)table().size(), 51); commit_transaction(g_m); close_all(); });
  sweep();
}

// ---- 4. the mark an older release reads -----------------------------------------------------
static void marks () {
  place("-m"); sweep(); const std::string mark = mark_of(HEX); put_there(mark, MACHINES);
  auto hold = [&] { bool got; opening(Journal::kept, got); return got; };
  check("4. opened, the mark is the machine's", hold() && contents(mark) == MACHINES, 1);
  { Zigurat::mapstream h(HEX), d(DAT); d.write("something", 9); d.sync_to_disk(); check("4. it says JOURNAL while the journal holds what the files do not", contents(mark) == JOURNALS, 1); }
  check("4. and the machine's again after a clean close", contents(mark) == MACHINES, 1);
  fflush(stdout); pid_t p = fork(); if (p == 0) { hold(); Zigurat::mapstream* h = new Zigurat::mapstream(HEX); Zigurat::mapstream* d = new Zigurat::mapstream(DAT); d->write("killed", 6); d->sync_to_disk(); (void)h; _exit(0); }
  int st; waitpid(p, &st, 0); check("4. a killed process leaves it so", contents(mark) == JOURNALS, 1);
  { check("4. the next one opens the store", hold(), 1); Zigurat::mapstream h(HEX), d(DAT); char b[10] = { 0 }; d.read(b, 9); check("     with what it wrote", std::string(b) == "killeding", 1); }
  check("     and closes it, the mark the machine's", contents(mark) == MACHINES, 1);
  // a program that opened its store by a relative path, and went elsewhere
  sweep(); put_there(mark, MACHINES); fflush(stdout); p = fork();
  if (p == 0) { if (chdir("/tmp")) _exit(9); const std::string was = mark; HEX = HEX.substr(5); DAT = DAT.substr(5); if (!hold()) _exit(1); Zigurat::mapstream h(HEX), d(DAT); if (chdir("/")) _exit(9); d.write("elsewhere", 9); d.sync_to_disk(); _exit(contents(was) == JOURNALS ? 0 : 2); }
  waitpid(p, &st, 0); check("4. and says it from another directory", WIFEXITED(st) ? WEXITSTATUS(st) : -1, 0);
  sweep();
}

// ---- 6. a number that was drawn is not drawn again ----------------------------------------------
// though its transaction wrote no row, or was rolled back, and the process was killed; and
// a store closed and opened again by one process is read as it is, by a thread that has
// read it before
static uint8_t SEQ_KEY[20] = { 7,9,11,13,15,17,19,21,23,25,27,29,31,33,35,37,39,41,43,46 };
static Sequence numbers () { Sequence s; memset(&s, 0, sizeof s); s.m = g_m; s.name = "NUMBERS"; s.hash_key = intern_key(SEQ_KEY); s.from = 1; s.to = 1000000; s.step = 1; pthread_mutex_init(&s.guard, nullptr); return s; }
static int64_t in_a_process (const std::function<int64_t ()>& f) { fflush(stdout); pid_t p = fork(); if (p == 0) { int64_t n = 255; try { apart([&] { n = f(); }); } catch (const std::exception& e) { printf("     threw: %s\n", e.what()); fflush(stdout); } _exit((int)n); } int st; waitpid(p, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : -1; }
static void numbers_drawn () {
  place("-q"); sweep(); put_there(mark_of(HEX), MACHINES);
  const int64_t a = in_a_process([] { open_all(true); Sequence s = numbers(); begin_transaction(g_m); insert(1, 1, 1); seq_next(&s); commit_transaction(g_m); int64_t n = 0; for (int i = 0; i < 3; i++) { begin_transaction(g_m); n = seq_next(&s); commit_transaction(g_m); } return n; });
  const int64_t b = in_a_process([] { open_all(false); Sequence s = numbers(); begin_transaction(g_m); const int64_t n = seq_next(&s); rollback_transaction(g_m); return n; });
  const int64_t c = in_a_process([] { open_all(false); Sequence s = numbers(); begin_transaction(g_m); const int64_t n = seq_next(&s); commit_transaction(g_m); close_all(); return n; });
  check("6. numbers drawn and committed with no row, and the process killed: the next", b, a + 1);
  check("     drawn and rolled back, and killed: the next", c, a + 2);
  sweep();
  // the disk refuses the group a number is in
  put_there(mark_of(HEX), MACHINES);
  check("6. and is no refusal of the thread's next, who has drawn none", in_a_process([] { open_all(true); watch(); Sequence s = numbers(); begin_transaction(g_m); insert(1, 1, 1); seq_next(&s); commit_transaction(g_m); begin_transaction(g_m); seq_next(&s); refuse_with = EIO; refuse_from = 1; refuse_many = 1000; calls = 0; int64_t said = 0; try { commit_transaction(g_m); } catch (const std::exception& e) { said = 1; rollback_transaction(g_m); }
    try { begin_transaction(g_m); said += 10 * (int64_t)table().size(); commit_transaction(g_m); said += 100; } catch (const std::exception& e) { said += 50; rollback_transaction(g_m); } return said; }), 111);
  // drawn, and a body of its own inside it ended while the disk refused: the caller owes it still
  sweep(); put_there(mark_of(HEX), MACHINES);
  const int64_t mine = in_a_process([] { open_all(true); watch(); Sequence s = numbers(); begin_transaction(g_m); insert(1, 1, 1); seq_next(&s); commit_transaction(g_m); begin_transaction(g_m); const int64_t n = seq_next(&s); refuse_with = EIO; refuse_from = 1; refuse_many = 1000; calls = 0; engine_apart_end(g_m, engine_apart(g_m)); refuse_with = 0; commit_transaction(g_m); return n; });
  check("6. a body that ends while the disk refuses pays nothing of its caller's: the next number", in_a_process([] { open_all(false); Sequence s = numbers(); begin_transaction(g_m); const int64_t n = seq_next(&s); commit_transaction(g_m); close_all(); return n; }), mine + 1);
  sweep(); put_there(mark_of(HEX), MACHINES);
  const int64_t his = in_a_process([] { open_all(true); watch(); Sequence s = numbers(); begin_transaction(g_m); insert(1, 1, 1); seq_next(&s); commit_transaction(g_m); begin_transaction(g_m); void* in = engine_apart(g_m); const int64_t n = seq_next(&s); refuse_with = EIO; refuse_from = 1; refuse_many = 1000; calls = 0; engine_apart_end(g_m, in); refuse_with = 0; commit_transaction(g_m); return n; });
  check("     nor of what its caller was handed by it", in_a_process([] { open_all(false); Sequence s = numbers(); begin_transaction(g_m); const int64_t n = seq_next(&s); commit_transaction(g_m); close_all(); return n; }), his + 1);
  sweep(); put_there(mark_of(HEX), MACHINES);
  check("6. a commit whose number the disk refuses says so", in_a_process([] { open_all(true); watch(); Sequence s = numbers(); begin_transaction(g_m); seq_next(&s); commit_transaction(g_m); begin_transaction(g_m); seq_next(&s); refuse_with = EIO; refuse_from = 1; refuse_many = 1; calls = 0; int64_t said = 0; try { commit_transaction(g_m); } catch (const std::exception& e) { said = strstr(e.what(), "could not be put on the disk") ? 1 : 2; rollback_transaction(g_m); } return said; }), 1);
  sweep();
}
static void reopened () {
  put_there(mark_of(HEX), MACHINES); std::string said;
  apart([&] {
    for (int64_t i = 1; i <= 4; i++) {
      if (i == 3) { HEX += "2-hexmap.bin"; DAT = beside(HEX, "data.bin"); put_there(mark_of(HEX), MACHINES); }
      const int64_t want = i < 3 ? i : i - 2; open_all(want == 1); begin_transaction(g_m); insert(1, i, 1); commit_transaction(g_m);
      begin_transaction(g_m); const int64_t n = (int64_t)table().size(); if (n != want || equal(&G, 1) != want) said += "open " + std::to_string(i) + ": " + std::to_string(n) + " rows, not " + std::to_string(want) + "; "; commit_transaction(g_m);
      if (!close_all()) said += "it would not close; ";
      if (i == 2) sweep(); }
    sweep(); });
  if (said != "") printf("     %s\n", said.c_str());
  check("6. one thread, a store opened twice and another twice: read as they are", said == "", 1);
}
static void again () { numbers_drawn(); reopened(); }

// ---- 7. a full disk, and no journal ------------------------------------------------------------
// the files are written in place then, through a mapping, where a write with no block under it
// is no refusal and is the end of the process: a store is opened with all of its own, or not
static bool holed (const std::string& f) { struct stat st; return !stat(f.c_str(), &st) && (off_t)st.st_blocks * 512 < st.st_size; }
static std::string tried (std::function<void ()> f) { try { f(); return ""; } catch (const std::exception& e) { return e.what(); } }
static void roomless () {
  plain = true; place("-f"); sweep(); const auto fill = [] (int from, int n) { begin_transaction(g_m); for (int i = 0; i < n; i++) insert(i % 7, from + i, i % 4); };
  const auto says = [] (const std::string& why) { const bool so = why.find(strerror(ENOSPC)) != std::string::npos; if (!so) printf("     said: %s\n", why == "" ? "nothing" : why.c_str()); return so ? 0 : 1; };
  in_a_process([=] { open_all(true); fill(0, 5); commit_transaction(g_m); fill(1000, 3000); return 0; });
  check("7. (a process killed as it wrote, its files longer than what the disk has of them)", holed(DAT) && holed(HEX), 1);
  for (int i = 0; i < 2; i++) check("7. on a full disk the next one is refused, by name", in_a_process([=] { watch(); no_room = 1; return says(tried([] { open_all(false); })); }), 0);
  check("     and with room it is all there", rows_there(), 5);
  // a copy that has no blocks for its empty stretches, of a store that is whole
  in_a_process([=] { open_all(false); fill(5, 15); commit_transaction(g_m); return 0; });
  if (system(("for f in " + HEX + " " + DAT + "; do cp --sparse=always $f $f.s && mv $f.s $f; done").c_str())) failures++;
  check("7. (a sparse copy)", holed(DAT), 1);
  check("7. on a full disk it is refused, by name", in_a_process([=] { watch(); no_room = 1; return says(tried([] { open_all(false); })); }), 0);
  check("     and with room it is as it was", rows_there(), 20);
  check("     and takes what is written", in_a_process([=] { open_all(false); fill(100, 40); commit_transaction(g_m); return 0; }) == 0 && rows_there() == 60, 1);
  // and a store that has all its blocks, and wants more
  check("7. a new page on a full disk is refused for the disk, not for the address space", in_a_process([=] { open_all(false); watch(); no_room = 1; const int e = says(tried([=] { fill(1000, 5000); })); if (e == 0) rollback_transaction(g_m); no_room = 0; fill(1000, 40); commit_transaction(g_m); return e; }), 0);
  check("     and the disk with room again, one is made", rows_there(), 100);
  // one whose last page was cut in the making: it is made whole at the open, or the open is refused
  { std::ofstream o(DAT, std::ios::binary | std::ios::app); o << std::string(100, 'x'); }
  check("7. a page cut in the making, on a full disk: refused, by name", in_a_process([=] { watch(); no_room = 1; return says(tried([] { open_all(false); })); }), 0);
  check("     and with room it is as it was", rows_there(), 100);
  plain = false; sweep();
}

// ---- 8. a sequence that one thread reads and another draws from -----------------------------------
static Sequence* drawn_from;
static void remap_and_draw (void* mm, Pointer* p) { seq_next(drawn_from); remap(mm, p); }
static void drawn_beside () {
  place("-d"); sweep(); put_there(mark_of(HEX), MACHINES);
  check("8. numbers drawn with the store in hand, beside a thread that asks what the last was", in_a_process([] {
    alarm(20); open_all(true); Sequence s = numbers(); drawn_from = &s; begin_transaction(g_m); for (int i = 0; i < 300; i++) insert(i % 7, i, i % 4); commit_transaction(g_m);
    std::atomic<bool> done{ false }; std::atomic<long> asked{ 0 }; std::thread t([&] { begin_transaction(g_m); while (!done) { seq_current(&s); asked++; } commit_transaction(g_m); });
    while (asked == 0) usleep(200); begin_transaction(g_m); for (int i = 0; i < 60; i++) { rebuild_indexes(g_m, ROW_KEY, name_indexes, remap_and_draw); usleep(500); } const int64_t n = seq_current(&s); commit_transaction(g_m); done = true; t.join();
    if (n != 60 * 300 + 1 || asked == 0) printf("     drawn to %ld, asked %ld times\n", (long)n, asked.load()); return n == 60 * 300 + 1 && asked > 0 ? 0 : 1; }), 0);
  sweep();
}

static void before () {
  plain = true; place(""); long made;
  run_by(11, 4, 22); const long bad = stops((int)asked("JOURNAL_TIMES", 1), (size_t)asked("JOURNAL_EVERY", 1), 99, made);
  printf("     mapped shared, no journal: of %ld stops %ld leave the store wrong\n", made, bad); sweep();
}

static const struct { const char* name; void (*run) (); } SECTIONS[] = { { "stops", stops_everywhere }, { "refusals", refusals }, { "leavings", leavings }, { "marks", marks }, { "unread", unread }, { "again", again }, { "roomless", roomless }, { "drawn", drawn_beside } };
int main (int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  if (argc > 1 && !strcmp(argv[1], "before")) { before(); return 0; }
  int ran = 0;
  for (const auto& s : SECTIONS) { bool mine = argc < 2; for (int i = 1; i < argc; i++) mine = mine || !strcmp(argv[i], s.name); if (!mine) continue; ran++; printf("-- %s\n", s.name); try { s.run(); } catch (const std::exception& e) { printf("FAIL %s threw: %s\n", s.name, e.what()); failures++; } }
  if (!ran) { printf("no such section\n"); return 2; }
  printf("%s: %d failure(s)\n", failures ? "a machine that stops: RED" : "a machine that stops: all green", failures);
  return failures != 0;
}
