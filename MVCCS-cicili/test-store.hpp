// THE STORE A CHECK RUNS ON, by STORE_MAP in the environment: unset, two files
// through a filebuf; 1, the two mapped, as 1.0.12's server had them; 2, mapped and
// with a journal, as the server and cocolog have them (StreamIO/storejournal.hpp).
//
// The checks open their hexmap, *hexmap.bin, and then their data, *data.bin; a
// store's journal is opened with the first of the two and stands beside them. One
// opened again in the same process is closed first, as a process that ends does it.
#ifndef TEST_STORE_HPP
#define TEST_STORE_HPP
#include <cstdio>
#include <cstdlib>
#include <string>
#include "filestream.hpp"
#include "mapstream.hpp"
#include "storejournal.hpp"

static inline std::string beside (const std::string& path, const char* part) {
  const std::string::size_type h = path.rfind("hexmap.bin"), d = path.rfind("data.bin");
  return path.substr(0, h != std::string::npos ? h : d) + part;
}
static inline bool journalled () { const char* env = getenv("STORE_MAP"); return env && env[0] == '2'; }
static inline bool mapped_store () { const char* env = getenv("STORE_MAP"); return env && (env[0] == '1' || env[0] == '2'); }

static inline bool open_journal (const std::string& path, bool fresh) {
  const std::string files[2] = { beside(path, "hexmap.bin"), beside(path, "data.bin") };
  Zigurat::storejournal::refusal refused;
  Zigurat::storejournal::close(beside(path, "journal.bin"));
  const bool ok = Zigurat::storejournal::open(beside(path, "journal.bin"), files, "", fresh ? Zigurat::storejournal::emptied : Zigurat::storejournal::kept, true, refused);
  if (!refused.why.empty() || !ok) printf("FAIL the journal: %s (%d, file %d)\n", refused.why.c_str(), refused.error, refused.file);
  return ok;
}
static inline Zigurat::binarystream* test_stream (const std::string& path, std::ios_base::openmode mode) {
  if (journalled() && path.rfind("hexmap.bin") != std::string::npos && !open_journal(path, (mode & std::ios::trunc) != 0)) return nullptr;
  if (mapped_store()) return new Zigurat::mapstream(path, mode);
  return new Zigurat::filestream(path, mode);
}
#endif
