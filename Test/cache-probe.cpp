// The client of Test/run-cache-e2e.sh: what a server answers, whatever its
// LIBRARY/CACHE_MODE. The objects it calls are Test/rpc/cache.parsi's.
//
//   cache-probe work PORT HPORT       every section below, and at the end the
//                                     two tables' counts on a line of their own
//   cache-probe ask PORT              those counts: what a server started again
//                                     must answer as well
//   cache-probe first PORT ROUNDS     a table's first callers, all at one moment
//   cache-probe reload PORT COMMAND   what cachetest::answer returns; COMMAND
//                                     run, which compiles it again; and what it
//                                     returns to this connection's next transaction
//   cache-probe refused PORT FILE HTTP-PORT
//                                     a call whose commit fails, where each call
//                                     is committed: FILE is there while it does
//                                     (Test/refuse-commit.cpp, in the server)
//   cache-probe up PORT SECONDS       whether anybody listens there, by then
//
// WHAT IS AT STAKE. A server set to NONE closes a compiled object when the
// transaction that called it has ended. Through ZiguratIP 1.0.7 it closed it as
// the call returned, and a transaction's index entries wait for its commit
// under the address their index has in that object: the first commit after an
// insert ended the server. And one that did not crash wrote one table's
// entries into another's index, once its object stood where the other's had.
//
// And a table's indexes are attached by its first caller. An insert did that
// with the engine's guard in hand, and a read by an index waited for the guard
// with the attach in hand: two of them at one moment, and the server stood
// still for good. In any mode that is a table's first use after a start; with
// NONE it is every first use after an unload.
#include "connector.hpp"
#include "zexception.hpp"
#include "types.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace Zigurat;

static std::string port, hport;
static int failures = 0;

static void check(const std::string& what, long got, long want)
{
  std::cout << (got == want ? "ok   " : "FAIL ") << what;
  if (got != want) {
    std::cout << ": got " << got;
    // an `ask' whose four counts differ says them in one number
    if (got < -40000L) {
      const long all = -got, base = 40000;
      std::cout << " (" << all / base / base / base << " by a scan, " << all / base / base % base << " by the unique index, "
		<< all / base % base << " by the plain one, " << all % base << " by the composite)";
    }
    std::cout << ", want " << want;
    failures++;
  }
  std::cout << std::endl;
}

// one connection; a call answers the Long its procedure returned
class Caller
{
public:
  Connector to;
  Caller() { this->to.open("127.0.0.1", port, true, 30); }
  ~Caller() { try { this->to.close(); } catch (...) {} }
  long call(const std::string& name) { this->to.call(name); return this->_answer(); }
  long call(const std::string& name, long argument)
  {
    this->to.call(name);
    this->to.write(Long(argument));
    return this->_answer();
  }
private:
  long _answer()
  {
    Long returned(0);
    for (ResultType r = this->to.result(); r != ResultType::SUCCESSFUL_DONE; r = this->to.result()) {
      if (r == ResultType::CURSOR_OPEN) this->to.columns();
      else if (r == ResultType::RETURN_VALUE) this->to.fetch(returned);
    }
    return returned.value();
  }
};

// a call that must be refused: 1 when it was, by the server and not by its end
static long refused(Caller& c, const std::string& name)
{
  try {
    c.call(name);
  } catch (const ZiguratException& e) {
    return e.message().find("unique key") != std::string::npos ? 1 : 0;
  } catch (...) {
  }
  return 0;
}

// at SNAPSHOT, where every SELECT of the procedure reads the same moment: at
// READ COMMITTED each has its own, and beside a writer their counts differ
static long ask(Caller& c, const std::string& name)
{
  c.to.isolate(IsolationLevel::SNAPSHOT);
  const long n = c.call(name);
  c.to.commit();
  return n;
}
static long ask(const std::string& name) { Caller c; return ask(c, name); }

// whether an `ask' holds: its scan and its three indexes said one number. Asked
// beside writers too: a range read through a tree is whole since 1.0.11
static bool agreed(long n) { return n >= 0; }

// whether ANSWER is whole: its headers, and as many bytes after them as they
// say. Zeytun keeps the connection open, so its end is no sign
static bool whole(const std::string& answer)
{
  const size_t body = answer.find("\r\n\r\n"), length = answer.find("Content-Length: ");
  if (body == std::string::npos) return false;
  if (length == std::string::npos || length > body) return true;
  return answer.size() - body - 4 >= (size_t)std::atol(answer.c_str() + length + 16);
}

// a socket connected to SERVICE of this machine, -1 when nobody listens there
static int dial(const std::string& service)
{
  const int s = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in at;
  std::memset(&at, 0, sizeof at);
  at.sin_family = AF_INET;
  at.sin_port = htons((uint16_t)std::atoi(service.c_str()));
  at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (s >= 0 && connect(s, (sockaddr*)&at, sizeof at) == 0) return s;
  if (s >= 0) close(s);
  return -1;
}

static bool listening(const std::string& service)
{
  const int s = dial(service);
  if (s >= 0) close(s);
  return s >= 0;
}

// a page's whole answer, or what came of it
static std::string page(const std::string& path)
{
  const int s = dial(hport);
  std::string all;
  if (s >= 0) {
    const std::string request = "GET " + path + " HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
    if (write(s, request.data(), request.size()) == (ssize_t)request.size()) {
      char some[4096];
      ssize_t n = 1;
      while (!whole(all) && (n = read(s, some, sizeof some)) > 0) all.append(some, (size_t)n);
    }
    close(s);
  }
  return all;
}

static int work()
{
  long first = 0, second = 0;

  { Caller c;
    c.call("cachetest::put_first", 10); c.to.commit(); first += 10;
    check("an insert, its commit, and the call after them", c.call("cachetest::ask_first"), first);
    c.to.commit(); }

  { Caller c;
    c.call("cachetest::put_first", 5); c.call("cachetest::put_second", 7); c.call("cachetest::put_first", 3);
    check("a transaction sees its own rows, their objects called before", c.call("cachetest::ask_first"), first + 8);
    c.to.commit(); first += 8; second += 7;
    check("three calls of two objects in one transaction", ask("cachetest::ask_first"), first);
    check("     and the other table's", ask("cachetest::ask_second"), second); }

  { Caller c;
    c.call("cachetest::put_first", 6); c.call("cachetest::put_second", 6); c.to.rollback();
    check("rolled back, neither table has them", c.call("cachetest::ask_first"), first);
    check("     nor the other", c.call("cachetest::ask_second"), second);
    c.to.commit(); }

  { Caller c;
    c.call("cachetest::put_first", 4);
    check("an exception of the object's own reaches the client", refused(c, "cachetest::twice"), 1); }
  check("     and what its connection had written is gone", ask("cachetest::ask_first"), first);

  { Caller c;
    c.call("cachetest::put_second", 9); }
  check("a connection that goes without a word leaves nothing", ask("cachetest::ask_second"), second);

  { Caller a, b;
    a.call("cachetest::put_first", 2);
    b.call("cachetest::put_first", 3); b.to.commit();
    a.call("cachetest::put_second", 4); a.to.commit(); first += 5; second += 4;
    check("two connections, one's commit in the middle of the other's work", ask("cachetest::ask_first"), first);
    check("     and the other table's", ask("cachetest::ask_second"), second); }

  // said once, it is the connection's until it says otherwise: the last call's
  // row is there though the connection goes without a word
  { Caller c;
    c.to.auto_commit(true);
    for (int i = 0; i < 5; i++) c.call("cachetest::put_first", 1);
    first += 5;
    check("a commit after each call, asked for once", ask("cachetest::ask_first"), first);
    c.to.rollback();
    check("     a rollback after them has nothing to undo", ask("cachetest::ask_first"), first);
    c.call("cachetest::put_first", 1); first++;
    check("     nor does it end the setting", ask("cachetest::ask_first"), first);
    check("     a call refused in the middle of them", refused(c, "cachetest::twice"), 1); }
  check("     leaves the ones before it", ask("cachetest::ask_first"), first);
  { Caller c;
    c.to.auto_commit(true); c.call("cachetest::put_first", 1); first++;
    c.to.auto_commit(false); c.call("cachetest::put_first", 1); c.to.rollback(); }
  check("     and turned off, the next call is not committed", ask("cachetest::ask_first"), first);
  // a client that went after a call's name: the procedure reads its parameter
  // from a stream that has ended, and runs with nothing for it
  { Caller c;
    c.to.auto_commit(true); c.to.call("cachetest::put_first"); }
  usleep(200000);
  check("a call its client went in the middle of is not committed", ask("cachetest::ask_first"), first);
  { std::vector<std::unique_ptr<Caller>> many;
    for (int i = 0; i < 8; i++) {
      { Caller c; c.to.auto_commit(true); c.call("cachetest::put_first", 1); first++; }
      many.emplace_back(new Caller); many.back()->call("cachetest::put_first", 1);
      if (many.size() > 2) many.erase(many.begin());
    } }
  check("     and no connection after it has another's setting", ask("cachetest::ask_first"), first);

  { Caller c;
    const long id = c.call("cachetest::put_first", 1); c.to.commit();
    check("a row deleted by its key", c.call("cachetest::drop_first", id), 1);
    c.to.commit();
    check("     is deleted once", c.call("cachetest::drop_first", id), 0);
    c.to.commit(); }
  check("     and is in no index", ask("cachetest::ask_first"), first);

  // the second time a transaction holds other objects, one of which would stand
  // where the model's had, had that been closed
  { Caller c;
    long wrong = 0;
    for (int i = 0; i < 4; i++) {
      if (c.call("cachetest::ask_model", 21) != 1042) wrong++;
      c.to.commit();
      c.call("cachetest::put_second", 1); c.call("cachetest::put_first", 1);
      if (c.call("cachetest::ask_model", 21) != 1042) wrong++;
      c.to.commit(); first++; second++;
    }
    check("a model in the pool outlives its object's call, and is built once", wrong, 0); }

  long said = 0;
  for (int i = 0; i < 5; i++) if (page("/cachetest/put_page.zt").find("put ") != std::string::npos) said++;
  first += said;
  check("five pages that write", said, 5);
  check("a page that writes and fails says so", page("/cachetest/bad_page.zt").find("put ") == std::string::npos ? 1 : 0, 1);
  check("the pages' rows, and none of the one that failed", ask("cachetest::ask_first"), first);

  // everybody at once, over both tables, a TRUNCATE among them
  std::atomic<long> put_first(0), put_second(0), lost(0), wrong(0), differ(0);
  std::vector<std::thread> crowd;
  for (int t = 0; t < 8; t++) crowd.emplace_back([&, t] {
      try {
	Caller c;
	for (int i = 0; i < 40; i++) {
	  long f = 0, s = 0;
	  switch ((t + i) % 6) {
	  case 0: c.call("cachetest::put_first", 3); f = 3; break;
	  case 1: c.call("cachetest::put_second", 2); s = 2; break;
	  case 2: c.call("cachetest::put_second", 1); c.call("cachetest::put_first", 1); f = 1; s = 1; break;
	  case 3: c.call("cachetest::put_first", 2); c.to.rollback(); break;
	  case 4: { const long n = ask(c, t % 2 ? "cachetest::ask_first" : "cachetest::ask_second"); if (!agreed(n)) { wrong++; differ = n; } break; }
	  default: {
	    const std::string said = page("/cachetest/put_page.zt");
	    if (said.find("put ") != std::string::npos) put_first++;
	    else { lost++; std::cout << "     a page answered " + std::to_string(said.size()) + " bytes: " + said + "\n"; }
	  }
	  }
	  c.to.commit();
	  put_first += f; put_second += s;
	}
      } catch (const std::exception& e) {
	std::cout << "     thread " << t << ": " << e.what() << std::endl; lost++;
      }
    });
  crowd.emplace_back([&] {
      try {
	Caller c;
	for (int i = 0; i < 6; i++) { c.call("cachetest::reclaim"); c.to.commit(); usleep(20000); }
      } catch (const std::exception& e) {
	std::cout << "     the reclaimer: " << e.what() << std::endl; lost++;
      }
    });
  for (std::thread& t : crowd) t.join();
  first += put_first; second += put_second;
  check("eight connections at once, forty transactions each, and a TRUNCATE: none lost", lost, 0);
  check("     no table answered two counts", wrong, 0);
  if (wrong) check("     the last of them", differ, 0);
  check("     and every row is in every index", ask("cachetest::ask_first"), first);
  check("     of both tables", ask("cachetest::ask_second"), second);

  { Caller c; c.call("cachetest::reclaim"); c.to.commit(); }
  check("a TRUNCATE keeps them", ask("cachetest::ask_first"), first);
  check("     in both", ask("cachetest::ask_second"), second);

  std::cout << "counts " << first << " " << second << std::endl;
  return failures ? 1 : 0;
}

// EIGHT CONNECTIONS, each open before any calls: an insert into each table and
// a read of it by its indexes, ROUNDS times over, all together every time. A
// server that stands still is told by the clock, so this ends either way.
static int first_callers(int rounds)
{
  const int CALLERS = 8;
  const char* const what[4] = { "cachetest::put_first", "cachetest::ask_first", "cachetest::put_second", "cachetest::ask_second" };
  std::vector<std::unique_ptr<Caller> > callers;
  for (int i = 0; i < CALLERS; i++) callers.emplace_back(new Caller);
  std::atomic<int> arrived(0), done(0);
  std::thread clock([&] {
      for (int i = 0; i < 200 && done < CALLERS; i++) usleep(100000);
      if (done < CALLERS) { std::cout << "FAIL the first callers of a table: the server stands still" << std::endl; std::_Exit(1); }
    });
  std::vector<std::thread> threads;
  for (int t = 0; t < CALLERS; t++) threads.emplace_back([&, t] {
      try {
	for (int r = 0; r < rounds; r++) {
	  arrived++;
	  while (arrived < CALLERS * (r + 1)) std::this_thread::yield();
	  if (t % 2 == 0) callers[t]->call(what[t % 4], 1); else callers[t]->call(what[t % 4]);
	  callers[t]->to.commit();
	}
      } catch (const std::exception& e) {
	std::cout << "FAIL a first caller: " << e.what() << std::endl; failures++; arrived += CALLERS * rounds;
      }
      done++;
    });
  for (std::thread& t : threads) t.join();
  clock.join();
  if (!failures) std::cout << "ok   " << rounds << " round(s) of a table's first callers at one moment" << std::endl;
  return failures ? 1 : 0;
}

// WHAT A CALL ANSWERS WHEN ITS COMMIT FAILS, under auto_commit(true): the
// failure. The procedure had ended its answer by then, with the byte that says
// all is well.
static int refused_commit(const char* file)
{
  const long before = ask("cachetest::ask_first");
  std::string said = "it answered";
  { Caller c;
    c.to.auto_commit(true);
    c.call("cachetest::put_first", 1);
    std::ofstream(file) << std::endl;
    try { c.call("cachetest::put_first", 1); } catch (const std::exception& e) { said = e.what(); }
    // the one before it is there, whatever this one said
    unlink(file); }
  if (said.find("refuses this commit") == std::string::npos) { std::cout << "FAIL a call whose commit failed: " << said << std::endl; failures++; }
  else std::cout << "ok   a call whose commit failed says so" << std::endl;
  check("     and its row is not there, the one before it is", ask("cachetest::ask_first"), before + 1);
  std::ofstream(file) << std::endl;
  said = page("/cachetest/put_page.zt");
  unlink(file);
  check("a page whose commit failed is a 500, and not the page", said.compare(0, 12, "HTTP/1.1 500") == 0 && said.find("put ") == std::string::npos ? 1 : 0, 1);
  check("     and its row is not there", ask("cachetest::ask_first"), before + 1);
  return failures ? 1 : 0;
}

int main(int argc, char** argv)
{
  if (argc < 3) return 2;
  const std::string verb = argv[1];
  port = argv[2];
  if (verb == "up" && argc > 3) {
    for (int i = 0; i <= std::atoi(argv[3]) * 20; i++) {
      if (i) usleep(50000);
      if (listening(port)) return 0;
    }
    return 1;
  }
  try {
    if (verb == "work" && argc > 3) { hport = argv[3]; return work(); }
    if (verb == "ask") {
      std::cout << "counts " << ask("cachetest::ask_first") << " " << ask("cachetest::ask_second") << std::endl;
      return 0;
    }
    if (verb == "first" && argc > 3) return first_callers(std::atoi(argv[3]));
    if (verb == "refused" && argc > 4) { hport = argv[4]; return refused_commit(argv[3]); }
    if (verb == "reload" && argc > 3) {
      Caller c;
      const long before = c.call("cachetest::answer");
      c.to.commit();
      if (std::system(argv[3]) != 0) { std::cout << "it would not compile again" << std::endl; return 1; }
      const long after = c.call("cachetest::answer");
      c.to.commit();
      std::cout << before << " then " << after << std::endl;
      return 0;
    }
  } catch (const std::exception& e) {
    std::cout << "FAIL " << verb << ": " << e.what() << std::endl;
    return 1;
  }
  return 2;
}
