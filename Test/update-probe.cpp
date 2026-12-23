// Two clients and one row, over the binary protocol: what Test/run-update-e2e.sh
// asks a server, by the procedures of Test/rpc/update.parsi.
//
//   update-probe up PORT SECONDS     whether something answers there, in time
//   update-probe work PORT           every check; 1 if one fails
//   update-probe turns PORT          those of a server whose level is SERIALIZABLE
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <functional>
#include <iostream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "connector.hpp"
#include "types.hpp"
#include "zexception.hpp"
using namespace Zigurat;

static std::string port; static int failures = 0;
static void check (const std::string& what, long got, long want) {
  std::cout << (got == want ? "ok   " : "FAIL ") << what; if (got != want) { std::cout << ": got " << got << ", want " << want; failures++; } std::cout << std::endl;
}
static void put (Connector& c, long v) { c.write_long(Long(v)); }
static void put (Connector& c, const std::string& v) { c.write_string(String(v)); }
template <typename R, typename... A> static auto answer (Connector& c, R r, const char* name, const A&... a) {
  c.call(name); (put(c, a), ...);
  for (ResultType t = c.result(); t != ResultType::SUCCESSFUL_DONE; t = c.result()) { if (t == ResultType::CURSOR_OPEN) c.columns(); else if (t == ResultType::RETURN_VALUE) c.fetch(r); }
  return r.value();
}
template <typename... A> static long call (Connector& c, const char* name, const A&... a) { return answer(c, Long(0), name, a...); }
static std::string next_job (Connector& c, int w) { return answer(c, String(""), "updatetest::next_job", "worker " + std::to_string(w)); }
template <typename... A> static long once (const char* name, const A&... a) { Connector c; c.open("127.0.0.1", port, true, 30); const long r = call(c, name, a...); c.commit(); return r; }
static std::string name_of (long i) { return "counter " + std::to_string(i); }
static void crowd (int n, const std::function<void (int)>& f) { std::vector<std::thread> ts; for (int w = 0; w < n; w++) ts.emplace_back(f, w); for (auto& t : ts) t.join(); }

// what Zeytun answers for PATH
static std::string page (const std::string& path) {
  const char* at = getenv("HPORT"); std::string got; const int s = socket(AF_INET, SOCK_STREAM, 0); struct sockaddr_in a; memset(&a, 0, sizeof a);
  a.sin_family = AF_INET; a.sin_port = htons((uint16_t)atoi(at ? at : "2190")); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(s, (struct sockaddr*)&a, sizeof a) == 0) { const std::string ask = "GET " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"; char b[4096]; ssize_t n = write(s, ask.data(), ask.size()); while (n > 0 && (n = read(s, b, sizeof b)) > 0) got.append(b, (size_t)n); }
  close(s); return got;
}

// a server whose configured level is SERIALIZABLE: one transaction at a time,
// and a client that has committed, or has not begun, is no transaction
static int turns () {
  once("updatetest::put", 1L, name_of(1), 1L); long want = 1000000;
  { Connector idle, a, b; idle.open("127.0.0.1", port, true, 30);   // here, and nothing asked of it
    a.open("127.0.0.1", port, true, 30); b.open("127.0.0.1", port, true, 30); long threw = 0; const auto t0 = std::chrono::steady_clock::now();
    try { for (int i = 0; i < 5; i++) { call(a, "updatetest::add", 1L, 0L, 1L, name_of(1), 1L); a.commit(); call(b, "updatetest::add", 1L, 0L, 1L, name_of(1), 1L); b.commit(); want += 2; } }
    catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; }
    check("two connections that stay, turn about, and one that says nothing: none refused", threw, 0);
    check("     nor kept waiting", std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t0).count() < 5, 1); }
  { Connector a; a.open("127.0.0.1", port, true, 30); long threw = 0; std::atomic<bool> through(false), early(false);
    try { call(a, "updatetest::add", 1L, 0L, 1L, name_of(1), 1L); } catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; }
    std::thread b([&] { try { once("updatetest::put", 2L, name_of(2), 2L); through = true; } catch (const std::exception& e) { std::cout << "     threw: " << e.what() << std::endl; } });
    usleep(400000); early = (bool)through; a.commit(); b.join(); want += 1;
    check("one is in the middle of its transaction: another's waits for it", threw * 10 + early, 0); check("     and then goes", through, 1); }
  { std::atomic<long> threw(0); crowd(6, [&] (int) { try { for (int k = 0; k < 2; k++) { Connector c; c.open("127.0.0.1", port, true, 60); for (int i = 0; i < 5; i++) { call(c, "updatetest::add", 1L, 0L, 1L, name_of(1), 1L); c.commit(); } } } catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; } });
    want += 60; check("six clients, twelve connections, sixty times: none refused", threw, 0);
    Connector c; c.open("127.0.0.1", port, true, 30); check("     and the rows are two, and add up", call(c, "updatetest::total"), want + 1000000); }
  return failures ? 1 : 0;
}

static int work () {
  static const char* const LEVEL[5] = { "READ UNCOMMITTED", "READ COMMITTED", "REPEATABLE READ", "SNAPSHOT", "SERIALIZABLE" };
  for (long i = 1; i <= 4; i++) once("updatetest::put", i, name_of(i), i);
  long want = 0;
  // one connection, a transaction after another: a server's connection begins
  // its first by itself and every later one with a statement's first row
  { Connector c; c.open("127.0.0.1", port, true, 30); long wrong = 0;
    for (int i = 0; i < 5; i++) { call(c, "updatetest::add", 1L, 3L, 0L, std::string(""), 1L); c.commit(); want += 4; if (call(c, "updatetest::total") != 4000000 + want) wrong++; c.commit(); }
    check("an UPDATE of the whole table adds once to each row, five transactions running", wrong, 0);
    wrong = 0; for (int i = 0; i < 4; i++) { if (call(c, "updatetest::level_of") != 44) wrong++; c.commit(); }
    check("a level a procedure asks for outlasts its first row, in each of them", wrong, 0); }

  // one holds the row, the other comes: at each level, by each road
  for (long level = 0; level < 5; level++) {
    long wrong = 0, refused = 0;
    for (long road = 0; road < 3; road++) {
      Connector a; a.open("127.0.0.1", port, true, 30); call(a, "updatetest::add", 1L, 1L, 1L, name_of(1), 1L); want += 1;
      std::thread b([&] {
          try { Connector c; c.open("127.0.0.1", port, true, 30); call(c, "updatetest::add", level, road, 1L, name_of(1), 10L); c.commit(); want += 10; }
          catch (const std::exception& e) { if (std::string(e.what()).find("row changed by another transaction") != std::string::npos) refused++; else { wrong++; std::cout << "     threw: " << e.what() << std::endl; } } });
      usleep(150000); a.commit(); b.join();
      if (once("updatetest::total") != 4000000 + want) wrong++;
    }
    check(std::string(LEVEL[level]) + (level < 2 ? ": the second adds to the new row, by three roads" : ": the second is refused, by three roads"), refused, level < 2 ? 0 : 3);
    check("     and the rows are four, and add up", wrong, 0);
  }

  // many at once, no two of them told anything but the truth
  { std::atomic<long> threw(0); crowd(8, [&] (int w) { try { Connector c; c.open("127.0.0.1", port, true, 60); for (long i = 0; i < 40; i++) { const long at = 1 + (w + i) % 4; call(c, "updatetest::add", 1L, i % 3, at, name_of(at), 1L); c.commit(); } } catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; } });
    want += 8 * 40; check("eight clients add 320 times at READ COMMITTED, and none is refused", threw, 0); check("     and every one of them counts", once("updatetest::total"), 4000000 + want); }
  for (long level = 2; level < 5; level++) {
    std::atomic<long> threw(0), tries(0); crowd(6, [&] (int w) { try { Connector c; c.open("127.0.0.1", port, true, 60); for (long i = 0; i < 10; i++) { tries += call(c, "updatetest::worked_out", level, 1 + (w + i) % 2, 1L); c.commit(); } } catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; } });
    want += 60; std::cout << "     " << LEVEL[level] << ": 60 done in " << tries << " tries" << std::endl;
    check(std::string("six clients read, work out and write at ") + LEVEL[level] + ", again when refused", threw, 0); check("     and every one of them counts", once("updatetest::total"), 4000000 + want);
  }

  // a job is somebody's, once
  { for (long i = 0; i < 40; i++) once("updatetest::job", i, "job " + std::to_string(i));
    std::atomic<long> claimed(0), threw(0); std::vector<std::atomic<long>> of(40); for (auto& o : of) o = 0;
    crowd(8, [&] (int w) { try { Connector c; c.open("127.0.0.1", port, true, 60); for (long i = 0; i < 40; i++) { if (call(c, "updatetest::claim", "job " + std::to_string(i), "worker " + std::to_string(w)) == 1) { claimed++; of[i]++; } c.commit(); } } catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; } });
    long wrong = 0; for (auto& o : of) wrong += o != 1;
    check("eight clients claim forty jobs: each is one's", wrong, 0); check("     and nobody is refused", threw, 0); }

  // a queue: eight have a job each and none has committed, so whoever waited for
  // a job in another's hands would wait for ever; one that is given back is had
  { for (long i = 0; i < 40; i++) once("updatetest::job", 100 + i, "queued " + std::to_string(i));
    std::vector<std::string> had; long twice = 0, threw = 0; { std::vector<Connector> held(8);
      for (int w = 0; w < 8; w++) { held[w].open("127.0.0.1", port, true, 30); try { had.push_back(next_job(held[w], w)); } catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; had.push_back(""); } }
      for (size_t i = 0; i < had.size(); i++) for (size_t j = 0; j < i; j++) twice += had[i] == had[j];
      check("eight clients take a job each while all eight are in hand", threw, 0); check("     and no two take one", twice, 0);
      held[3].rollback(); for (int w = 0; w < 8; w++) if (w != 3) held[w].commit(); }
    std::atomic<long> threw2(0); std::vector<std::vector<std::string>> took(8);
    crowd(8, [&] (int w) { try { Connector c; c.open("127.0.0.1", port, true, 60); for (;;) { const std::string j = next_job(c, w); if (j.empty()) { c.commit(); break; } usleep(2000); took[w].push_back(j); c.commit(); } } catch (const std::exception& e) { threw2++; std::cout << "     threw: " << e.what() << std::endl; } });
    long rest = 0, back = 0; for (auto& v : took) for (auto& j : v) { rest++; back += j == had[3]; }
    check("eight clients empty the queue: the rest is had, once", rest, 33); check("     and the one given back among it", back, 1); check("     and nothing threw", threw2, 0); }

  // a UNIQUE key two want at one moment, and a refusal the procedure caught
  { std::atomic<long> got(0), threw(0); crowd(8, [&] (int w) { try { Connector c; c.open("127.0.0.1", port, true, 60); for (long i = 0; i < 30; i++) { got += call(c, "updatetest::take_name", 1000L * (w + 1) + i, "wanted " + std::to_string(i)); c.commit(); } } catch (const std::exception& e) { threw++; std::cout << "     threw: " << e.what() << std::endl; } });
    long wrong = 0; for (long i = 0; i < 30; i++) wrong += once("updatetest::by_name", "wanted " + std::to_string(i)) != 1;
    check("eight clients want thirty names: thirty are had", got, 30); check("     and each is one row's", wrong, 0); check("     and nothing threw", threw, 0);
    check("     and a refused row, its refusal caught, is not in the table", once("updatetest::total"), 34000000 + want); }

  // a transaction inside a procedure's: committed whatever the
  // caller's comes to, or taken back; and what it throws is the caller's to hear
  { Connector c; c.open("127.0.0.1", port, true, 30); call(c, "updatetest::apart", 9001L, std::string("apart one"), 1L); c.rollback();
    check("TRANSACTION BEGIN: its row stands, the caller's transaction rolled back", once("updatetest::by_name", std::string("apart one")), 1);
    call(c, "updatetest::apart", 9002L, std::string("apart two"), 0L); c.commit();
    check("     one that does not commit leaves nothing", once("updatetest::by_name", std::string("apart two")), 0);
    once("updatetest::put", 9003L, std::string("apart two"), 88L); check("     nor keeps its key", once("updatetest::by_name", std::string("apart two")), 1);
    std::string said = "nothing"; try { call(c, "updatetest::apart", 9004L, std::string("apart one"), 1L); } catch (const std::exception& e) { said = e.what(); }
    check("     one that throws throws here", said.find("duplicate") != std::string::npos || said.find("unique") != std::string::npos || said.find("Unique") != std::string::npos, 1); if (said == "nothing") std::cout << "     it said " << said << std::endl; }

  // what is asked, answered and left inside it is the procedure's
  { Connector c; c.open("127.0.0.1", port, true, 30); check("TRANSACTION BEGIN: a SELECT in it, and the way past a RETURN", call(c, "updatetest::apart_unless", 9101L, std::string("unless one"), 0L), 9101);
    check("     a RETURN in it is the procedure's", call(c, "updatetest::apart_unless", 9102L, std::string("unless one"), 0L), 1001); c.commit();
    std::string said = "nothing"; const auto t0 = std::chrono::steady_clock::now(); try { call(c, "updatetest::apart_unless", 9103L, std::string("unless two"), 1L); } catch (const std::exception& e) { said = e.what(); }
    check("     it wants its caller's key: told so, and at once", said.find("its own caller's hands") != std::string::npos && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(3), 1); if (said.find("caller") == std::string::npos) std::cout << "     it said: " << said << std::endl; }
  { Connector c; c.open("127.0.0.1", port, true, 60); check("     two thousand of them in a loop, which a BREAK in the last ends", call(c, "updatetest::apart_often", 20000L, 2000L), 2000); c.rollback();
    check("     that one leaves nothing, the others stand", once("updatetest::by_name", std::string("often 2000")) * 10 + once("updatetest::by_name", std::string("often 1999")), 1); }
  { const std::string one = page("/updatetest_page.zt"), two = page("/updatetest_page.zt");
    check("     in a page, an ECHO in it is the page's", one.find("<p>before</p><p>inside</p><p>after</p>") != std::string::npos, 1); check("     and a RETURN ends the page", two.find("<p>before</p><p>again</p>") != std::string::npos && two.find("after") == std::string::npos, 1);
    if (one.find("inside") == std::string::npos) std::cout << "     it answered: " << one.substr(0, 300) << std::endl; }

  // a NULL is nothing to a TRUNCATE, and an empty text is not one
  check("a table that holds NULLs, truncated: five with one, five with an empty text", once("updatetest::nulls"), 505);

  // and a table that has been through all this has nothing an older release would have
  // left in it: truncated by one who asks for that to be settled, it is what it was
  { const long before = once("updatetest::total"); const long was = once("updatetest::settle"); check("a TRUNCATE that settles leaves a sound table as it is", once("updatetest::total"), before); check("     its word gone with its transaction", was * 10 + once("updatetest::settle"), 0); }
  return failures != 0;
}

int main (int argc, char** argv) {
  const std::string what = argc > 1 ? argv[1] : ""; port = argc > 2 ? argv[2] : "2160";
  if (what == "up") {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(argc > 3 ? atoi(argv[3]) : 0);
    do { try { Connector c; c.open("127.0.0.1", port, true, 2); return 0; } catch (...) {} usleep(50000); } while (std::chrono::steady_clock::now() < until);
    return 1;
  }
  if (what == "work" || what == "turns") { try { return what == "work" ? work() : turns(); } catch (const std::exception& e) { std::cout << "FAIL threw: " << e.what() << std::endl; return 1; } }
  std::cerr << "usage: update-probe up PORT SECONDS | work PORT | turns PORT" << std::endl; return 2;
}
