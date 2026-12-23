
#ifndef __LIBRARYPOOL_HPP__
#define __LIBRARYPOOL_HPP__

#include "libraryloader.hpp"
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Zigurat
{

  // The compiled objects a server has open.
  //
  // GLOBAL keeps each for the process and LOCAL for the thread that asked:
  // faster, and an object compiled again is ignored until the server restarts.
  //
  // NONE keeps an object no longer than the TRANSACTION that called it, so one
  // compiled again is what the next transaction gets. Not the call: what a
  // call leaves behind for its transaction's commit -- an index entry waiting
  // to be mapped, the exception it threw -- names memory and code of the
  // object. Through ZiguratIP 1.0.7 the server closed it as the call returned,
  // and the first commit after an insert read an object that was gone.
  class LibraryPool
  {
  public:
    enum CacheMode {
      NONE,
      GLOBAL,
      LOCAL
    };

    class HandlesMap : public std::map<std::string, LibraryLoader::handle_t>
    {
    public:
      using std::map<std::string, LibraryLoader::handle_t>::map;
      virtual ~HandlesMap();
    };

    typedef std::multimap<LibraryLoader::handle_t, std::pair<std::string, LibraryLoader::symbol_t> > SymbolsMap;

  private:
    CacheMode _cache_mode;
    // every worker thread asks GLOBAL's two maps, and the first to ask for an
    // object or a symbol writes it down
    std::mutex _global_access;
    HandlesMap _global_handles;
    SymbolsMap _global_symbols;
    static HandlesMap& _local_handles();
    static SymbolsMap& _local_symbols();
    // NONE: what the calling thread has open, each object once
    static std::vector<LibraryLoader::handle_t>& _open_handles();
  public:
    LibraryPool();
    void set_cache_mode(CacheMode);
    void load_path(std::string);
    LibraryLoader::handle_t handle(std::string);
    LibraryLoader::symbol_t symbol(LibraryLoader::handle_t, std::string);
    // The calling thread's transaction has ended, or holds nothing: NONE closes
    // what the thread has opened since it last said so. Nothing for the caches,
    // which keep what they opened.
    void release();
    virtual ~LibraryPool();
  };

}

#endif // __LIBRARYPOOL_HPP__
