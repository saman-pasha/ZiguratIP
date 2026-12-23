#include "ziguratipexception.hpp"
#include "librarypool.hpp"
#include "configuration.hpp"
#include "utility.hpp"
#include "engine.hpp"
#include "shared.cpp"
#if !defined(_WIN32) && !defined(_WIN64)
#include <dirent.h>
#endif


using namespace Zigurat;

std::string            library_path;
LibraryPool::CacheMode library_cache_mode;
LibraryPool            library_pool;


// A STORE WHOSE LAST SERVER WAS KILLED IN THE MIDDLE OF A WRITE may have an
// index cut in the middle too (mvccs-lib.cicili, "A WRITER CUT IN THE MIDDLE
// OF A TREE"). The open says so and knows no table; the compiled objects are
// the tables, and each said it was here as it was loaded. So the indexes of
// those that were being written are rebuilt here, before anybody can ask. And
// every table's, where the open found the store to have an index twice (1.2.3).
//
// GLOBAL has every object loaded by now. The other two modes load one when it
// is wanted, which is too late, so all are loaded for this, and closed after
// it: the engine keeps nothing of a table's object once its index is rebuilt.
static void mend_store()
{
  if (!memory_cut(globals_memory())) return;
  std::vector<LibraryLoader::handle_t> opened;
#if !defined(_WIN32) && !defined(_WIN64)
  if (library_cache_mode != LibraryPool::GLOBAL) {
    if (DIR* dir = opendir(library_path.c_str())) {
      while (struct dirent* e = readdir(dir)) {
        const std::string name = e->d_name;
        if (name.size() > 6 && name.compare(0, 3, "lib") == 0 && name.compare(name.size() - 3, 3, ".so") == 0)
          opened.push_back(LibraryLoader::handle(library_path + "/" + name));
      }
      closedir(dir);
    }
  }
#endif
  const int64_t tables = tables_mend(globals_memory());
  const int64_t twice = memory_twice(globals_memory());
  std::cout << "Indexes rebuilt: " << tables << " table(s), ";
  if (twice > 0)
    std::cout << "the store having " << twice << " index(es) twice, which the machine's clock, set back under an earlier release, had made" << std::endl;
  else
    std::cout << "whose writer was killed" << std::endl;
  while (!opened.empty()) {
    LibraryLoader::close(opened.back());
    opened.pop_back();
  }
}

void load_library(const Configuration &config)
{
  std::string value = "";

  library_path = home_path + "ld";
  config.get("/LIBRARY_PATH", library_path);
  std::cout << "Library path: '" << library_path << "'" << std::endl;

  if (config.get("/LIBRARY/CACHE_MODE", value)) {
    value = Utility::to_upper(value);
    if (value == "NONE")
      library_cache_mode = LibraryPool::NONE;
    else if (value == "GLOBAL")
      library_cache_mode = LibraryPool::GLOBAL;
    else if (value == "LOCAL")
      library_cache_mode = LibraryPool::LOCAL;
    else
      throw ZiguratIPException("invalid value for '/LIBRARY/LOCAL_CACHE_MODE'");
  }
  std::cout << "Library cache mode: '" << (int)library_cache_mode << "'" << std::endl;

  library_pool.set_cache_mode(library_cache_mode);
  library_pool.load_path(library_path);
  mend_store();
}
