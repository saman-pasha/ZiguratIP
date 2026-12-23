// A STORE THAT HAS EACH INDEX TWICE, and a sequence: what a server of a release
// before 1.2.1 made of one when the machine's clock had been set back (1.2.3,
// MVCCS-cicili/README.md). No release makes one now, so this makes it by hand, and
// is the client of Test/run-twice-e2e.sh as well.
//
//   twice-probe double DATA PAGE     the store in the directory DATA, its server stopped
//   twice-probe up PORT SECONDS      whether something answers there, in time
//   twice-probe put PORT FROM TO     rows, each in a transaction: how many stood
//   twice-probe look PORT FROM TO    how many are found by each key, and by none
//   twice-probe draw PORT N          the last of N numbers
//   twice-probe after PORT TAKEN NEW what a connection says once the row TAKEN was
//                                    refused down it, to the row NEW and a commit
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>
#include "connector.hpp"
#include "engine-compat.hpp"
#include "engine.hpp"
#include "mapstream.hpp"
#include "shahelper.hpp"
#include "storejournal.hpp"
#include "types.hpp"
#include "zexception.hpp"
using namespace Zigurat;

extern uint8_t INDICES_HASHKEY[20];
void records_walk (Memory*, const uint8_t*, void*, void (*) (void*, Pointer*, int, int));
void offline_insert (Memory*, const uint8_t*, BaseTable*);
void offline_update (Memory*, BaseTable*);
int64_t ptr_data (const Pointer*);

// a record of whole numbers, whatever they mean
struct Words : public BaseTable {
  std::vector<int64_t> is;
  int64_t pack_size () override { return (int64_t)is.size() * 8; }
  void pack (binarystream& io) override { for (int64_t w : is) io.write_std_long(w); }
  void unpack (binarystream& io) override { for (int64_t& w : is) io.read_std_long(w); }
};
static std::vector<Pointer> under (Memory* m, const uint8_t* key) {
  std::vector<Pointer> all;
  records_walk(m, key, &all, [] (void* v, Pointer* p, int, int offline) { if ((offline & 12) == 4) ((std::vector<Pointer>*)v)->push_back(*p); });
  return all;
}
// the first of each index's two catalogue rows names an empty tree, the second the one that
// was in use; and the first of the sequence's two rows is where it stood long ago
static int twice (const std::string& data, int64_t page) {
  const std::ios_base::openmode how = std::ios::in | std::ios::out | std::ios::binary;
  // (through its journal, which has what a server that was killed had not written)
  const std::string files[2] = { data + "/hexmap", data + "/data" };
  storejournal::refusal no;
  if (!storejournal::open(data + "/journal", files, data + "/byteorder.bin", storejournal::kept, true, no)) { std::cerr << no.why << std::endl; return 1; }
  Memory* m = engine_memory_new();
  mapstream* data_io = new mapstream(files[1], how);
  memory_open(m, new mapstream(files[0], how), data_io, page);
  long indexes = 0;
  for (const Pointer& p : under(m, INDICES_HASHKEY)) {
    Words w; w.is.resize(4); w.pointer = p; read_row(m, &w);
    Words other = w; other.pointer = pointer_null(); offline_insert(m, INDICES_HASHKEY, &other);
    w.is[3] = -1; offline_update(m, &w); indexes++;
  }
  uint8_t key[20];
  const std::string hex = SHA::checksum(SHA::SHA1, "TWICETEST::NUMBERS");
  for (size_t i = 0; i < 20; i++) key[i] = (uint8_t)std::stoi(hex.substr(2 * i, 2), nullptr, 16);
  for (const Pointer& p : under(m, intern_key(key))) {
    Words w; w.is.resize(1); w.pointer = p; read_row(m, &w);
    Words other = w; other.pointer = pointer_null(); other.is[0] += 1000; offline_insert(m, intern_key(key), &other);
    w.is[0] = 2; offline_update(m, &w);
  }
  commit_transaction(m);
  data_io->sync_to_disk();
  if (!storejournal::close(files[0])) { std::cerr << "the store would not close" << std::endl; return 1; }
  std::cout << indexes << std::endl;
  std::cout.flush();
  _exit(0);
}

static void give (Connector& c, long v) { c.write_long(Long(v)); }
static void give (Connector& c, const std::string& v) { c.write_string(String(v)); }
template <typename... A> static long call (Connector& c, const std::string& name, const A&... a) {
  Long r(0);
  c.call("twicetest::" + name);
  (give(c, a), ...);
  for (ResultType t = c.result(); t != ResultType::SUCCESSFUL_DONE; t = c.result()) {
    if (t == ResultType::CURSOR_OPEN) c.columns();
    else if (t == ResultType::RETURN_VALUE) c.fetch(r);
  }
  return r.value();
}
static std::string name_of (long i) { return "thing " + std::to_string(i); }

int main (int argc, char** argv) {
  const std::string what = argc > 1 ? argv[1] : "";
  if (what == "double" && argc == 4) return twice(argv[2], atol(argv[3]));
  if (argc < 4) { std::cerr << "twice-probe double DATA PAGE | up PORT SECONDS | put PORT FROM TO | look PORT FROM TO | draw PORT N" << std::endl; return 2; }
  const std::string port = argv[2];
  const long a = atol(argv[3]), b = argc > 4 ? atol(argv[4]) : 0;
  if (what == "up") {
    for (long i = 0; ; i++) {
      try { Connector c; c.open("127.0.0.1", port, true, 5); return 0; } catch (const std::exception&) { }
      if (i >= a * 10) return 1;
      usleep(100000);
    }
  }
  Connector c;
  c.open("127.0.0.1", port, true, 30);
  if (what == "put") {
    // (the server ends the connection of a call it has refused)
    long stood = 0;
    for (long i = a; i <= b; i++) {
      try { call(c, "put", i, name_of(i)); c.commit(); stood++; }
      catch (const std::exception&) { c.rollback(); c.close(); c.open("127.0.0.1", port, true, 30); }
    }
    std::cout << stood << " stood" << std::endl;
  } else if (what == "look") {
    long id = 0, name = 0;
    for (long i = a; i <= b; i++) { id += call(c, "by_id", i); name += call(c, "by_name", name_of(i)); }
    std::cout << id << " by id, " << name << " by name, " << call(c, "all_rows") << " in all" << std::endl;
  } else if (what == "draw") {
    long n = 0;
    for (long i = 0; i < a; i++) n = call(c, "draw");
    c.commit();
    std::cout << n << std::endl;
  } else if (what == "after") {
    const auto said = [] (const std::function<void ()>& f) { try { f(); return "done"; } catch (const std::exception&) { return "refused"; } };
    std::cout << said([&] { call(c, "put", a, name_of(a)); }) << ' ' << said([&] { call(c, "put", b, name_of(b)); }) << ' ' << said([&] { c.commit(); }) << ' ' << said([&] { c.rollback(); });
    c.close();
    c.open("127.0.0.1", port, true, 30);
    std::cout << ' ' << call(c, "by_id", b) << std::endl;
  } else return 2;
  return 0;
}
