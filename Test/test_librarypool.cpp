#include "ztest.hpp"
#include "librarypool.hpp"
#include <atomic>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace Zigurat;

// What the three modes promise of a server's transactions is
// Test/run-cache-e2e.sh's to ask, with a server and a compiler. Here is the one
// thing a pool alone can be asked: whether GLOBAL's two tables stand being
// written by every worker at once.

namespace
{
  // objects that are there wherever the tests run, and names each of them
  // answers, its own dependencies searched as well
  const char* const objects[] = {
    "libCompiler.so", "libCompression.so", "libConfiguration.so", "libConnector.so", "libCore.so",
    "libCryptography.so", "libEncoding.so", "libHTTP.so", "libLibrary.so", "libSocketIO.so",
    "libStreamIO.so", "libThreading.so", "libType.so"
  };
  const char* const names[] = {
    "malloc", "free", "memcpy", "strlen", "strcmp", "printf", "fopen", "fclose", "getenv", "atoi", "qsort", "time"
  };
}

// EIGHT WORKERS ASK A NEW POOL FOR EVERYTHING AT ONE MOMENT: a server's first
// requests. Through 1.0.7 the two maps had no lock, and one worker's insert
// moved the tree another was walking.
ZTEST(LibraryPool, global_answers_every_worker_at_once)
{
  const char* const home = std::getenv("ZIGURATIP_HOME");
  if (home == nullptr) {
    std::cout << "          (skipped: ZIGURATIP_HOME says where the libraries are)" << std::endl;
    return;
  }
  const std::string lib = std::string(home) + "/lib/";
  const int WORKERS = 8, ROUNDS = 150;
  std::atomic<int> wrong(0);

  for (int round = 0; round < ROUNDS; round++) {
    LibraryPool pool;
    pool.set_cache_mode(LibraryPool::GLOBAL);
    std::atomic<int> arrived(0);
    std::vector<std::thread> workers;
    for (int w = 0; w < WORKERS; w++) workers.emplace_back([&, w] {
	arrived++;
	while (arrived < WORKERS) std::this_thread::yield();
	const size_t many = sizeof objects / sizeof objects[0];
	for (size_t i = 0; i < many; i++) {
	  const std::string path = lib + objects[(i * (w % 2 ? 1 : many - 1) + w) % many];
	  try {
	    const LibraryLoader::handle_t handle = pool.handle(path);
	    if (handle != pool.handle(path)) wrong++;
	    for (const char* name : names)
	      if (pool.symbol(handle, name) != LibraryLoader::symbol(handle, name)) wrong++;
	  } catch (const std::exception&) {
	    wrong++;
	  }
	}
      });
    for (std::thread& worker : workers) worker.join();
  }

  ZCHECK_EQ(wrong.load(), 0);
}
