#include "storejournal.hpp"
#include "mapbuf.hpp"
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <new>
#include <unistd.h>
#include <vector>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

namespace Zigurat
{

  namespace
  {

    // ---- the journal on the disk ------------------------------------------------
    //
    // Its first block is a header, which one sector holds. The groups follow, each
    // on a block of its own: a head, the changed runs of both files, and an end with
    // the sum of all of it. A sum is seeded with the epoch's salt and the group's
    // number, so a group of another epoch, or one that stands where another was,
    // sums to nothing.
    const char MAGIC[8] = { 'Z', 'G', 'J', 'O', 'U', 'R', 'N', '1' };
    const std::uint64_t ORDER = 0x0123456789ABCDEFull;

    struct header
    {
      char magic[8];
      std::uint64_t order;             // the byte order of everything here and in the files
      std::uint64_t salt;
      std::uint64_t files;
      std::uint64_t marked;            // the store's mark said JOURNAL, synced, before this was
      std::uint64_t sum;
    };

    const std::uint32_t GROUP = 0x50555247, END = 0x444E4547;
    const std::uint32_t NOTHING = 0x100;   // a run of zero bytes, which are not written out

    struct group_head
    {
      std::uint32_t magic;
      std::uint32_t files;
      std::uint64_t seq;
      std::int64_t size[2];
    };

    struct run_head
    {
      std::uint32_t what;              // the file, NOTHING with it for zeros; END the group's
      std::uint32_t length;            // in bytes, whole lines; of END, how many runs there were
      std::uint64_t at;                // where in the file; of END, the sum
    };

    inline std::uint64_t mixed(std::uint64_t sum, std::uint64_t word)
    {
      sum = (sum ^ word) * 0x9E3779B97F4A7C15ull;
      return sum ^ (sum >> 32);
    }

    std::uint64_t summed(std::uint64_t sum, const void* bytes, std::size_t n)
    {
      const char* at = (const char*)bytes;
      for (; n >= 8; at += 8, n -= 8) {
	std::uint64_t word;
	std::memcpy(&word, at, 8);
	sum = mixed(sum, word);
      }
      return sum;
    }

    std::uint64_t seeded(std::uint64_t salt, std::uint64_t seq)
    {
      return mixed(mixed(0x5A494755524154ull, salt), seq);
    }

    std::uint64_t new_salt(std::uint64_t old)
    {
      std::uint64_t salt = 0;
      const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
      if (fd >= 0) {
	if (::read(fd, &salt, sizeof salt) != (ssize_t)sizeof salt) salt = 0;
	::close(fd);
      }
      if (salt == 0) {
	struct timeval now;
	::gettimeofday(&now, nullptr);
	salt = mixed(mixed((std::uint64_t)now.tv_sec, (std::uint64_t)now.tv_usec), (std::uint64_t)::getpid());
      }
      return salt == old || salt == 0 ? old + 1 : salt;
    }

    std::size_t page_up(std::size_t n)
    {
      static const std::size_t page = (std::size_t)::sysconf(_SC_PAGESIZE);
      return (n + page - 1) / page * page;
    }

    bool all_zero(const char* s, std::size_t n)
    {
      std::uint64_t any = 0;
      for (std::size_t i = 0; i < n && any == 0; i += 64) {
	std::uint64_t w[8];
	std::memcpy(w, s + i, 64);
	any = w[0] | w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7];
      }
      return any == 0;
    }

    // WHAT WAS WRITTEN IS ON THE DISK, and nothing written after this is there
    // before it. macOS's fsync hands the drive what it has and does not wait; its
    // barrier keeps the order, which is what a store is whole by.
    bool durable(int fd)
    {
      int r;
#if defined(__APPLE__) && defined(F_BARRIERFSYNC)
      do r = ::fcntl(fd, F_BARRIERFSYNC); while (r != 0 && errno == EINTR);
      if (r == 0) return true;
#endif
#if defined(__linux__)
      do r = ::fdatasync(fd); while (r != 0 && errno == EINTR);
#else
      do r = ::fsync(fd); while (r != 0 && errno == EINTR);
#endif
      return r == 0;
    }

    bool write_at(int fd, const char* s, std::size_t n, off_t at)
    {
      while (n > 0) {
	const ssize_t put = ::pwrite(fd, s, n, at);
	if (put < 0 && errno == EINTR) continue;
	if (put <= 0) {
	  if (put == 0) errno = ENOSPC;
	  return false;
	}
	s += put; n -= (std::size_t)put; at += put;
      }
      return true;
    }

    // 1 all of it, 0 the file ends before, -1 it could not be read
    int read_at(int fd, char* s, std::size_t n, off_t at)
    {
      while (n > 0) {
	const ssize_t got = ::pread(fd, s, n, at);
	if (got < 0 && errno == EINTR) continue;
	if (got < 0) return -1;
	if (got == 0) return 0;
	s += got; n -= (std::size_t)got; at += got;
      }
      return 1;
    }

    // a name that was made is a name after a stop once its directory is synced
    void sync_directory_of(const std::string& path)
    {
      const std::string::size_type slash = path.rfind('/');
      const std::string dir = slash == std::string::npos ? "." : slash == 0 ? "/" : path.substr(0, slash);
      const int fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) return;
      ::fsync(fd);
      ::close(fd);
    }

    // the stores this process has open. Never given back: a stream of static
    // storage closes after this file's own statics are gone
    std::mutex& stores_access()
    {
      static std::mutex* access = new std::mutex();
      return *access;
    }

    std::vector<storejournal*>& stores()
    {
      static std::vector<storejournal*>* all = new std::vector<storejournal*>();
      return *all;
    }

    const char JOURNAL_MARK[8] = { 'J', 'O', 'U', 'R', 'N', 'A', 'L', '\n' };

    bool says_journal(const std::string& mark)
    {
      char bytes[8];
      const int fd = mark.empty() ? -1 : ::open(mark.c_str(), O_RDONLY | O_CLOEXEC);
      if (fd < 0) return false;
      const bool so = read_at(fd, bytes, 8, 0) == 1 && std::memcmp(bytes, JOURNAL_MARK, 8) == 0;
      ::close(fd);
      return so;
    }

  }

  // ==============================================================================
  // One file's image
  // ==============================================================================

  storeimage::storeimage()
    : _fd(-1), _dev(0), _ino(0), _shift(0), _mask(0), _slots(0), _bases(nullptr), _segments(nullptr), _mapped(0),
      _size(0), _file(0), _fresh(nullptr), _journal(nullptr), _writers(0)
  {
  }

  storeimage::~storeimage()
  {
    for (std::size_t i = 0; i < this->_mapped; i++) {
      ::munmap(this->_bases[i].load(std::memory_order_relaxed), this->_mask + 1);
      ::munmap(this->_segments[i], this->_segments[i]->tables);
    }
    std::free((void*)this->_bases);
    std::free(this->_segments);
    if (this->_fd >= 0) ::close(this->_fd);
  }

  // SEGMENTS OF 16 MB, which is address space and no memory; of one where the
  // address space has a limit (`ulimit -v'), which counts it, or of what lets the
  // slots cover that limit. A store may grow to the slots there are, and the
  // segments of a large one are larger, so that no store of today asks for more
  // mappings than a process may have.
  bool storeimage::open(int fd, std::streamsize length, storejournal* journal)
  {
    this->_fd = fd;
    this->_journal = journal;
    const std::size_t limit = mapbuf::address_space_limit();
    this->_shift = limit != 0 ? 20 : 24;
    this->_slots = limit != 0 ? 16384 : 65536;
    while ((limit >> this->_shift) >= this->_slots) this->_shift++;
    while (((std::size_t)length >> this->_shift) >= this->_slots / 16) this->_shift++;
    this->_mask = ((std::size_t)1 << this->_shift) - 1;
    this->_bases = (std::atomic<char*>*)std::calloc(this->_slots, sizeof(std::atomic<char*>));
    this->_segments = (segment**)std::calloc(this->_slots, sizeof(segment*));
    if (this->_bases == nullptr || this->_segments == nullptr) {
      errno = ENOMEM;
      return false;
    }
    this->_file = length;
    if (!this->room(length)) return false;
    this->_size.store(length, std::memory_order_release);
    return true;
  }

  // The part of it that the file has lies over the file, and reads as the file
  // does until it is written; the rest is memory of its own, since a mapping may
  // not be touched past its file's end and the file is not grown before a
  // checkpoint.
  bool storeimage::map_segment(std::size_t number)
  {
    if (number >= this->_slots) {
      errno = EFBIG;
      return false;
    }
    const std::size_t length = this->_mask + 1, blocks = length / BLOCK, words = blocks / 64 ? blocks / 64 : 1;
    // its tables from the kernel: a page of them that no write has touched is
    // none, and a store of 50 GB would hold a hundred megabytes of zeros
    const std::size_t tables = page_up(sizeof(segment) + (blocks + 2 * words) * sizeof(std::uint64_t));
    segment* made = (segment*)::mmap(nullptr, tables, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (made == (segment*)MAP_FAILED) return false;
    made->tables = tables;
    made->lines = (std::uint64_t*)(made + 1);
    made->fresh = made->lines + blocks;
    made->stale = made->fresh + words;
    made->number = number;

    char* base = (char*)::mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (base == (char*)MAP_FAILED) {
      const int e = errno;
      ::munmap(made, tables);
      errno = e;
      return false;
    }
#if defined(__linux__) && defined(MADV_NOHUGEPAGE)
    // a store of a few pages is not to be a huge one
    ::madvise(base, length, MADV_NOHUGEPAGE);
#endif
    const std::size_t from = number << this->_shift, end = page_up((std::size_t)this->_file);
    if (end > from) {
      made->filed = end - from < length ? end - from : length;
      if (::mmap(base, made->filed, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_NORESERVE, this->_fd, (off_t)from) == MAP_FAILED) {
	const int e = errno;
	::munmap(base, length);
	::munmap(made, tables);
	errno = e;
	return false;
      }
    }
    this->_segments[number] = made;
    this->_bases[number].store(base, std::memory_order_release);
    this->_mapped = number + 1;
    return true;
  }

  bool storeimage::room(std::streamsize length)
  {
    if (length < 0) return false;
    const std::size_t want = ((std::size_t)length + this->_mask) >> this->_shift;
    while (this->_mapped < want)
      if (!this->map_segment(this->_mapped)) return false;
    return true;
  }

  std::streamsize storeimage::get_across(std::streamsize at, char* s, std::streamsize n) const
  {
    std::size_t left = (std::size_t)n, from = (std::size_t)at;
    while (left > 0) {
      const std::size_t o = from & this->_mask, take = left < this->_mask + 1 - o ? left : this->_mask + 1 - o;
      std::memcpy(s, this->_bases[from >> this->_shift].load(std::memory_order_acquire) + o, take);
      s += take; from += take; left -= take;
    }
    return n;
  }

  // the lines of [O, O + N) of a segment, written since the last group
  inline void storeimage::mark(segment& of, std::size_t o, std::size_t n)
  {
    std::size_t line = o / LINE;
    const std::size_t last = (o + n - 1) / LINE;
    while (true) {
      const std::size_t block = line / 64, first = line % 64, end = last / 64 == block ? last % 64 : 63;
      std::uint64_t& lines = of.lines[block];
      if (lines == 0) {
	if (of.fresh_blocks++ == 0) {
	  of.next = this->_fresh;
	  this->_fresh = &of;
	}
	const std::uint64_t bit = (std::uint64_t)1 << (block % 64);
	of.fresh[block / 64] |= bit;
	if ((of.stale[block / 64] & bit) == 0) {
	  // the memory it takes: its page's, where no other block of that has any yet
	  const std::size_t page = this->_journal->_page;
	  if (page == 1) this->_journal->_dirty++;
	  else {
	    const std::uint64_t its = (((std::uint64_t)1 << page) - 1) << (block % 64 / page * page);
	    if (((of.fresh[block / 64] | of.stale[block / 64]) & its & ~bit) == 0) this->_journal->_dirty += page;
	  }
	}
      }
      lines |= (~(std::uint64_t)0 << first) & (~(std::uint64_t)0 >> (63 - end));
      if (last / 64 == block) return;
      line = (block + 1) * 64;
    }
  }

  // there is room for it
  void storeimage::copy_in(std::streamsize at, const char* s, std::streamsize n)
  {
    std::size_t left = (std::size_t)n, to = (std::size_t)at;
    while (left > 0) {
      const std::size_t o = to & this->_mask, take = left < this->_mask + 1 - o ? left : this->_mask + 1 - o, number = to >> this->_shift;
      std::memcpy(this->_bases[number].load(std::memory_order_relaxed) + o, s, take);
      this->mark(*this->_segments[number], o, take);
      s += take; to += take; left -= take;
    }
  }

  std::streamsize storeimage::put(std::streamsize at, const char* s, std::streamsize n)
  {
    if (this->_journal == nullptr || at < 0 || n <= 0) return 0;
    // between two of the engine's writes, as good a moment as any
    if (this->_journal->due()) this->_journal->relieve();
    const std::streamsize end = at + n;
    if (end > this->size()) {
      if (!this->room(end)) return 0;
      this->copy_in(at, s, n);
      this->_size.store(end, std::memory_order_release);
      return n;
    }
    const std::size_t o = (std::size_t)at & this->_mask;
    if (o + (std::size_t)n <= this->_mask + 1) {
      const std::size_t number = (std::size_t)at >> this->_shift;
      std::memcpy(this->_bases[number].load(std::memory_order_relaxed) + o, s, (std::size_t)n);
      this->mark(*this->_segments[number], o, (std::size_t)n);
    } else {
      this->copy_in(at, s, n);
    }
    return n;
  }

  bool storeimage::sync()
  {
    storejournal* journal = this->_journal;
    if (journal == nullptr || !journal->flush()) return false;
    if (journal->due()) journal->relieve();
    return true;
  }

  // THE FILE FROM THE IMAGE: every block written since the last checkpoint, in
  // the file's order, and its length. Every one of them is in a synced group.
  bool storeimage::write_stale()
  {
    const std::streamsize size = this->size();
    for (std::size_t i = 0; i < this->_mapped; i++) {
      const segment& of = *this->_segments[i];
      if (of.stale_blocks == 0) continue;
      const char* base = this->_bases[i].load(std::memory_order_relaxed);
      const std::size_t blocks = (this->_mask + 1) / BLOCK;
      std::size_t b = 0;
      while (b < blocks) {
	const std::uint64_t word = of.stale[b / 64] >> (b % 64);
	if (word == 0) {
	  b = (b / 64 + 1) * 64;
	  continue;
	}
	b += (std::size_t)__builtin_ctzll(word);
	std::size_t e = b + 1;
	while (e < blocks && (of.stale[e / 64] >> (e % 64) & 1)) e++;
	const std::streamsize at = (std::streamsize)((i << this->_shift) + b * BLOCK);
	std::streamsize n = (std::streamsize)((e - b) * BLOCK);
	if (at + n > size) n = size - at;
	if (n > 0 && !write_at(this->_fd, base + b * BLOCK, (std::size_t)n, (off_t)at)) return false;
	b = e;
      }
    }
    if (this->_file != size) {
      if (::ftruncate(this->_fd, (off_t)size) != 0) return false;
      this->_file = size;
    }
    return true;
  }

  // The files have it all, synced. AND THE MEMORY IT STOOD IN GOES BACK, or a
  // process would come to hold the store: the pages over the file are let go and
  // read from it when they are asked for; those that were memory of their own are
  // laid over the file, which has grown to hold them. A reader in the middle of
  // one reads the same bytes by either road.
  void storeimage::forget_stale(bool give_back)
  {
    const std::size_t end = page_up((std::size_t)this->_file);
    for (std::size_t i = 0; i < this->_mapped; i++) {
      segment& of = *this->_segments[i];
      if (of.stale_blocks == 0) continue;
      if (give_back) {
	char* base = this->_bases[i].load(std::memory_order_relaxed);
	const std::size_t from = i << this->_shift, length = this->_mask + 1;
	const std::size_t files = end > from ? (end - from < length ? end - from : length) : 0;
	const std::size_t had = of.filed;
	if (files > had) {
	  const std::size_t n = files - had;
#if defined(__linux__)
	  // Made elsewhere and moved here in one step, so that a refusal leaves
	  // what is here -- all but one: where the kernel counts every page
	  // (vm.overcommit_memory 2) a move may be refused after its target is gone.
	  // The file has what stood there, and is mapped in its place; refused that
	  // too, the process ends here, its store whole, and not at the next read
	  void* over = ::mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_NORESERVE, this->_fd, (off_t)(from + had));
	  if (over != MAP_FAILED) {
	    if (::mremap(over, n, n, MREMAP_MAYMOVE | MREMAP_FIXED, base + had) == MAP_FAILED) {
	      ::munmap(over, n);
	      if (::mmap(base + had, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_NORESERVE, this->_fd, (off_t)(from + had)) == MAP_FAILED) {
		static const char said[] = "the store's memory was refused by the system after a checkpoint; its files are whole\n";
		(void)!::write(2, said, sizeof said - 1);
		std::abort();
	      }
	    }
	    of.filed = files;
	  }
#else
	  if (::mmap(base + had, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_NORESERVE, this->_fd, (off_t)(from + had)) != MAP_FAILED)
	    of.filed = files;
#endif
	}
	std::size_t first = 0, last = (length / BLOCK - 1) / 64;
	while (first < last && of.stale[first] == 0) first++;
	while (last > first && of.stale[last] == 0) last--;
	const std::size_t start = first * 64 * BLOCK;
	std::size_t stop = (last + 1) * 64 * BLOCK;
	if (stop > had) stop = had;
	if (stop > start) {
#if defined(__linux__)
	  ::madvise(base + start, stop - start, MADV_DONTNEED);
#else
	  (void)::mmap(base + start, stop - start, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_NORESERVE, this->_fd, (off_t)(from + start));
#endif
	}
      }
      std::memset(of.stale, 0, ((this->_mask + 1) / BLOCK / 64 ? (this->_mask + 1) / BLOCK / 64 : 1) * sizeof(std::uint64_t));
      of.stale_blocks = 0;
    }
  }

  // ==============================================================================
  // The journal
  // ==============================================================================

  storejournal::storejournal()
    : _fd(-1), _mark_fd(-1), _marked(false), _told(false), _plain(false), _salt(0), _seq(0), _tail(0), _dirty(0), _most(0), _step(0), _page(1), _groups(false), _worth(false),
      _buffer(nullptr), _room(0), _held(0), _at(0), _sum(0)
  {
    std::size_t limit = (std::size_t)64 << 20;
    if (const char* said = std::getenv("ZIGURATIP_JOURNAL_LIMIT")) {
      const unsigned long long asked = std::strtoull(said, nullptr, 10);
      if (asked >= 65536) limit = (std::size_t)asked;
    }
    this->_step = this->_most = limit / storeimage::BLOCK;
    // a write in a block takes the page it is in, 16 KB or 64 on some machines
    this->_page = page_up(1) > storeimage::BLOCK ? page_up(1) / storeimage::BLOCK : 1;
  }

  storejournal::~storejournal()
  {
    for (auto& image : this->_images)
      if (image) image->_journal = nullptr;
    std::free(this->_buffer);
    if (this->_mark_fd >= 0) ::close(this->_mark_fd);
    if (this->_fd >= 0) ::close(this->_fd);
  }

  bool storejournal::refuse(const char* what)
  {
    const int e = errno;
    this->_why = std::string(what) + " '" + this->_path + "': " + std::strerror(e);
    errno = e;
    return false;
  }

  // A GROUP THAT WAS REFUSED IS NOT THERE. Its bytes may all be, in the kernel's hands
  // or on the disk, and the commit it was for is told that it is none: cut off, or no
  // group by its first word. What cannot be done either is undone by the next group, or
  // at the close, which is owed one then
  bool storejournal::take_back(const char* what)
  {
    this->refuse(what);
    const int e = errno;
    static const char nothing[512] = { 0 };
    if (::ftruncate(this->_fd, this->_tail) != 0 && !write_at(this->_fd, nothing, sizeof nothing, this->_tail)) this->_groups = true;
    errno = e;
    return false;
  }

  bool storejournal::spill()
  {
    if (this->_held == 0) return true;
    if (!write_at(this->_fd, this->_buffer, this->_held, this->_at)) return false;
    this->_at += (off_t)this->_held;
    this->_held = 0;
    return true;
  }

  // N bytes of a group, a whole number of words
  bool storejournal::put(const void* bytes, std::size_t n)
  {
    this->_sum = summed(this->_sum, bytes, n);
    const char* s = (const char*)bytes;
    while (n > 0) {
      if (this->_held == this->_room && !this->spill()) return false;
      const std::size_t take = n < this->_room - this->_held ? n : this->_room - this->_held;
      std::memcpy(this->_buffer + this->_held, s, take);
      this->_held += take; s += take; n -= take;
    }
    return true;
  }

  // THE NEXT GROUPS ARE NOT THE LAST ONES'. The files hold all of those, synced.
  // SYNCED is this header on the disk before a group is written over an old one: a
  // journal under the old header, its first groups there still and its later ones
  // written over, would put the lines of the first over the files that have the
  // last's. Without it no group may be behind it that is whole.
  bool storejournal::begin_epoch(bool synced)
  {
    char sector[512];
    std::memset(sector, 0, sizeof sector);
    header h;
    std::memcpy(h.magic, MAGIC, sizeof h.magic);
    h.order = ORDER;
    h.salt = new_salt(this->_salt);
    h.files = 2;
    h.marked = this->_told ? 1 : 0;
    h.sum = summed(0, &h, offsetof(header, sum));
    std::memcpy(sector, &h, sizeof h);
    this->_salt = h.salt;
    this->_seq = 0;
    this->_tail = 0;                   // until the header is there, no group is
    if (!write_at(this->_fd, sector, sizeof sector, 0)) return false;
    if (synced && !durable(this->_fd)) return false;
    this->_tail = HEAD;
    return true;
  }

  // WHAT CHANGED SINCE THE LAST GROUP, AS ONE. Nothing is taken for said before
  // the sync: refused at any step, the lines stay as they are, and the next flush
  // writes them again, at this same place.
  bool storejournal::flush()
  {
    bool any = false;
    for (const auto& image : this->_images)
      if (image->_fresh != nullptr) any = true;
    if (!any) return true;

    if (this->_tail == 0) {
      // THIS PROCESS'S FIRST GROUP, or the first after a checkpoint that could not begin
      // the next epoch. A group is the lines that changed, and what they changed is on
      // the disk first: the store may have been copied here a moment ago, or left by a
      // process that had no journal, all of it in the kernel's hands. Then the mark,
      // and then the header: synced where this process's groups are behind it, and
      // with the group where the open has left none
      for (const auto& image : this->_images)
	if (!durable(image->_fd)) return this->refuse("cannot sync the store beside");
      if (!this->_told) this->say_mark(true);
      if (!this->begin_epoch(this->_groups)) return this->refuse("cannot write the store's journal");
    }

    this->_at = this->_tail;
    this->_held = 0;
    this->_sum = seeded(this->_salt, this->_seq);
    group_head head = { GROUP, 2, this->_seq, { (std::int64_t)this->_images[0]->size(), (std::int64_t)this->_images[1]->size() } };
    bool ok = this->put(&head, sizeof head);
    std::uint32_t runs = 0;

    for (std::uint32_t file = 0; ok && file < 2; file++) {
      storeimage& image = *this->_images[file];
      for (const storeimage::segment* of = image._fresh; ok && of != nullptr; of = of->next) {
	const char* base = image._bases[of->number].load(std::memory_order_relaxed);
	const std::size_t blocks = (image._mask + 1) / storeimage::BLOCK;
	// the run in hand: where it begins and ends, and whether it is zeros
	std::size_t from = 0, to = 0;
	bool zeros = false;
	const auto out = [&] () -> bool {
	  while (from < to) {
	    const std::size_t n = to - from < ((std::size_t)1 << 30) ? to - from : (std::size_t)1 << 30;
	    const run_head r = { zeros ? file | NOTHING : file, (std::uint32_t)n, (std::uint64_t)((of->number << image._shift) + from) };
	    runs++;
	    if (!this->put(&r, sizeof r)) return false;
	    if (!zeros && !this->put(base + from, n)) return false;
	    from += n;
	  }
	  return true;
	};
	for (std::size_t w = 0; ok && w * 64 < blocks; w++)
	  for (std::uint64_t left = of->fresh[w]; ok && left != 0; left &= left - 1) {
	    const std::size_t block = w * 64 + (std::size_t)__builtin_ctzll(left);
	    std::uint64_t lines = of->lines[block];
	    std::size_t line = 0;
	    while (ok && lines != 0) {
	      const std::size_t skip = (std::size_t)__builtin_ctzll(lines);
	      lines >>= skip; line += skip;
	      const std::size_t count = ~lines == 0 ? 64 : (std::size_t)__builtin_ctzll(~lines);
	      const std::size_t start = block * storeimage::BLOCK + line * storeimage::LINE, n = count * storeimage::LINE;
	      const bool nothing = n >= 256 && all_zero(base + start, n);
	      if (to != start || nothing != zeros) {
		ok = out();
		from = start;
		zeros = nothing;
	      }
	      to = start + n;
	      lines = count == 64 ? 0 : lines >> count;
	      line += count;
	    }
	  }
	ok = ok && out();
      }
    }

    run_head end = { END, runs, 0 };
    ok = ok && this->put(&end, offsetof(run_head, at));
    end.at = this->_sum;
    ok = ok && this->put(&end.at, sizeof end.at) && this->spill();
    if (!ok) return this->take_back("cannot write the store's journal");
    if (!durable(this->_fd)) return this->take_back("cannot sync the store's journal");

    this->_groups = true;
    this->_seq++;
    this->_tail = (off_t)(((std::size_t)this->_at + storeimage::BLOCK - 1) / storeimage::BLOCK * storeimage::BLOCK);
    for (const auto& image : this->_images) {
      for (storeimage::segment* of = image->_fresh; of != nullptr; of = of->next) {
	const std::size_t blocks = (image->_mask + 1) / storeimage::BLOCK;
	for (std::size_t w = 0; w * 64 < blocks; w++) {
	  for (std::uint64_t left = of->fresh[w]; left != 0; left &= left - 1)
	    of->lines[w * 64 + (std::size_t)__builtin_ctzll(left)] = 0;
	  of->stale_blocks += (std::size_t)__builtin_popcountll(of->fresh[w] & ~of->stale[w]);
	  of->stale[w] |= of->fresh[w];
	  of->fresh[w] = 0;
	}
	of->fresh_blocks = 0;
      }
      image->_fresh = nullptr;
    }
    return true;
  }

  // THE FILES BROUGHT UP TO THE JOURNAL, and the journal begun again. Every line
  // the files are given is in a synced group (flush, before this), so a stop in
  // the middle of it costs nothing: the open writes them all again.
  bool storejournal::checkpoint(bool closing)
  {
    for (const auto& image : this->_images)
      if (!image->write_stale()) return this->refuse("cannot write the store beside");
    for (const auto& image : this->_images)
      if (!durable(image->_fd)) return this->refuse("cannot sync the store beside");
    bool begun = true;
    if (closing) {
      // synced, before the mark says the files are whole: whoever writes them next may
      // know no journal, and would leave this one's groups to be written over his
      this->_told = false;
      begun = this->begin_epoch(false) && ::ftruncate(this->_fd, (off_t)HEAD) == 0 && durable(this->_fd);
    } else {
      // refused, it is the next flush's to do (_tail is 0 until it is done)
      begun = this->begin_epoch(true);
    }
    // at a close too: a thread that has read the store may hold the image for its life
    for (const auto& image : this->_images) image->forget_stale(true);
    this->_dirty = 0;
    for (const auto& image : this->_images)
      for (storeimage::segment* of = image->_fresh; of != nullptr; of = of->next) this->_dirty += of->fresh_blocks;
    return begun || !closing;
  }

  // enough has gathered. What refuses it now is asked again after as much more
  void storejournal::relieve()
  {
    if (this->flush() && this->checkpoint(false)) this->_most = this->_step;
    else this->_most += this->_step;
  }

  bool storejournal::finish()
  {
    bool ok = true;
    // a process that promised nothing leaves nothing: what it wrote is an open
    // transaction's, and the open's own notes
    if (this->_groups || this->_worth) ok = this->flush() && this->checkpoint(true);
    if (ok && this->_marked) this->say_mark(false);
    return ok;
  }

  // In place and in one write: a mark a stop had emptied would refuse the store. By a
  // descriptor of its own, since a program may leave the directory its path is from.
  // JOURNAL is on the disk before the first group is, and _told says so; the other way
  // about, a stop leaves JOURNAL over an empty journal, and every release that writes
  // it reads it
  void storejournal::say_mark(bool journal)
  {
    this->_marked = journal;
    this->_told = false;
    if (this->_mark_fd < 0) return;
    char bytes[8];
    if (journal) std::memcpy(bytes, JOURNAL_MARK, 8);
    else std::memcpy(bytes, &ORDER, 8);
    this->_told = write_at(this->_mark_fd, bytes, 8, 0) && journal && durable(this->_mark_fd);
  }

  // ---- the open -------------------------------------------------------------------

  namespace
  {
    // a journal read from one end to the other, through a buffer
    struct reader
    {
      int fd;
      char* buffer;
      std::size_t room;
      off_t at;                        // of the byte that is read next
      off_t from;                      // what of the file the buffer holds
      std::size_t held;
      int error;                       // the disk's, which is not the journal's end

      bool take(void* into, std::size_t n)
      {
	char* s = (char*)into;
	std::size_t left = n;
	while (left > 0) {
	  if (this->at < this->from || this->at >= this->from + (off_t)this->held) {
	    ssize_t got;
	    do got = ::pread(this->fd, this->buffer, this->room, this->at); while (got < 0 && errno == EINTR);
	    if (got < 0) this->error = errno;
	    if (got <= 0) return false;
	    this->from = this->at;
	    this->held = (std::size_t)got;
	  }
	  const std::size_t o = (std::size_t)(this->at - this->from), take = left < this->held - o ? left : this->held - o;
	  std::memcpy(s, this->buffer + o, take);
	  s += take; left -= take; this->at += (off_t)take;
	}
	return true;
      }
    };
  }

  // THE WHOLE GROUPS OF THE LAST EPOCH, IN ORDER, INTO THE FILES. Each is read
  // through before a line of it is used. No image is there yet: a journal is written
  // out whatever memory there is
  bool storejournal::replay(const int (&fds)[2], refusal& refused, bool& any, const bool (&gone)[2])
  {
    any = false;
    header h;
    std::memset(&h, 0, sizeof h);
    const int had = read_at(this->_fd, (char*)&h, sizeof h, 0);
    if (had < 0) {
      refused = { errno, -1, "" };
      return false;
    }
    if (had == 0) return true;
    if (std::memcmp(h.magic, MAGIC, sizeof h.magic) != 0) return true;
    if (h.order == __builtin_bswap64(ORDER)) {
      refused = { 0, -1, "the store was written on a machine of the OTHER byte order, and its journal '" + this->_path + "' holds what its files do not" };
      return false;
    }
    if (h.order != ORDER || h.files != 2 || h.sum != summed(0, &h, offsetof(header, sum))) return true;
    this->_salt = h.salt;

    off_t start = HEAD;
    char lines[4096], zeros[4096];
    std::memset(zeros, 0, sizeof zeros);
    for (std::uint64_t seq = 0; ; seq++) {
      off_t end = 0;
      for (int pass = 0; pass < 2; pass++) {
	reader r = { this->_fd, this->_buffer, this->_room, start, 0, 0, 0 };
	// A READ THE DISK REFUSED IS NOT THE JOURNAL'S END: taken for it, the open would
	// go on without the commits behind it, and the next one write over them
	const auto unread = [&] () -> bool {
	  if (r.error == 0) return false;
	  refused = { r.error, -1, "" };
	  return true;
	};
	group_head head;
	std::uint64_t sum = seeded(this->_salt, seq);
	if (!r.take(&head, sizeof head)) {
	  if (unread()) return false;
	  break;
	}
	if (head.magic != GROUP || head.files != 2 || head.seq != seq || head.size[0] < 0 || head.size[1] < 0) break;
	sum = summed(sum, &head, sizeof head);
	if (pass == 1 && !any) {
	  // what a checkpoint wrote there is in no group: the file itself is lost
	  for (int f = 0; f < 2; f++)
	    if (gone[f]) {
	      refused = { 0, f, "a file of the store is gone, '" + this->_files[f] + "', and its journal '" + this->_path +
		"' has only what was written since the last checkpoint. Put the file back; or, to begin without what the journal holds, remove it and the store's byteorder.bin" };
	      return false;
	    }
	  // THE FILES ARE NOT THIS JOURNAL'S. The mark says JOURNAL from before the first
	  // group until the journal is empty, both synced: over a plain one it is the
	  // journal of a store that was here, and the files were put in their place
	  if (h.marked != 0 && this->_plain) {
	    refused = { 0, -1, "the store's files say they are whole, and its journal '" + this->_path +
	      "' holds commits that are not in them: they are not of one store. If the files were put back from a backup, remove the journal; if byteorder.bin was made anew, write JOURNAL and a newline into it" };
	    return false;
	  }
	  // and it is on the disk before a block of the files is written from it: a
	  // killed process's last group may be in the kernel's hands alone
	  if (!durable(this->_fd)) {
	    refused = { errno, -1, "" };
	    return false;
	  }
	}
	bool whole = false;
	std::uint32_t runs = 0;
	while (true) {
	  run_head run;
	  if (!r.take(&run, sizeof run)) break;
	  if (run.what == END) {
	    sum = summed(sum, &run, offsetof(run_head, at));
	    whole = run.length == runs && run.at == sum;
	    break;
	  }
	  sum = summed(sum, &run, sizeof run);
	  runs++;
	  const std::uint32_t file = run.what & ~NOTHING;
	  if (file > 1 || run.length == 0 || run.length % storeimage::LINE != 0 || run.at % storeimage::LINE != 0 ||
	      run.at >= (std::uint64_t)head.size[file] ||
	      run.length > ((std::uint64_t)head.size[file] - run.at + storeimage::LINE - 1) / storeimage::LINE * storeimage::LINE) break;
	  const bool nothing = (run.what & NOTHING) != 0;
	  std::size_t left = run.length;
	  std::uint64_t at = run.at;
	  while (left > 0) {
	    std::size_t n = left < sizeof lines ? left : sizeof lines;
	    if (!nothing) {
	      if (!r.take(lines, n)) break;
	      sum = summed(sum, lines, n);
	    }
	    // the last line of a file may be longer than the file
	    const std::size_t is = at + n > (std::uint64_t)head.size[file] ? (std::size_t)((std::uint64_t)head.size[file] - at) : n;
	    if (pass == 1 && !write_at(fds[file], nothing ? zeros : lines, is, (off_t)at)) {
	      refused = { errno, (int)file, "" };
	      return false;
	    }
	    left -= n; at += n;
	  }
	  if (left > 0) break;
	}
	if (unread()) return false;
	if (!whole) {
	  if (pass == 0) break;
	  // read whole a moment ago, and part of it is in the files
	  refused = { 0, -1, "the store's journal '" + this->_path + "' does not read the same twice" };
	  return false;
	}
	end = r.at;
	if (pass == 1) {
	  any = true;
	  for (int f = 0; f < 2; f++)
	    if (::ftruncate(fds[f], (off_t)head.size[f]) != 0) {
	      refused = { errno, f, "" };
	      return false;
	    }
	}
      }
      if (end == 0) break;
      start = (off_t)(((std::size_t)end + storeimage::BLOCK - 1) / storeimage::BLOCK * storeimage::BLOCK);
    }
    return true;
  }

  bool storejournal::take(const std::string& journal, const std::string (&files)[2], const std::string& mark, beginning begin, bool wanted, refusal& refused)
  {
    this->_path = journal;
    this->_files[0] = files[0];
    this->_files[1] = files[1];
    struct stat st;
    // made by this call, or there: never both, whoever else is at it
    this->_fd = ::open(journal.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
    bool made = this->_fd >= 0;
    if (!made && errno == EEXIST) this->_fd = ::open(journal.c_str(), O_RDWR | O_CLOEXEC);
    if (this->_fd < 0) {
      refused = { errno, -1, "" };
      return false;
    }
    // A process that is killed gives its locks back one by one: whoever waited
    // for another of them is here a moment before this one is free
    for (int waited = 0; ::flock(this->_fd, LOCK_EX | LOCK_NB) != 0; ) {
      if (errno == EINTR) continue;
      if (errno != EWOULDBLOCK && errno != EAGAIN) break;   // no locks on this filesystem
      if (++waited > 200) {
	refused = { EWOULDBLOCK, -1, "the store is open in another process, which holds its journal '" + journal + "'" };
	return false;
      }
      ::usleep(10000);
    }

    // WHAT IS THERE IS ASKED UNDER THE LOCK: whoever held it may have made the store,
    // and written to the journal this call made
    if (made && (::fstat(this->_fd, &st) != 0 || st.st_size > 0)) made = false;
    const bool gone[2] = { ::stat(files[0].c_str(), &st) != 0, ::stat(files[1].c_str(), &st) != 0 };
    // a journal made beside a store is whose the store is
    if (made && ::stat(files[1].c_str(), &st) == 0) {
      (void)!::fchown(this->_fd, st.st_uid, st.st_gid);
      (void)!::fchmod(this->_fd, st.st_mode & 0777);
    }

    // a process that was killed left the mark as it stood
    if (!mark.empty()) this->_mark_fd = ::open(mark.c_str(), O_RDWR | O_CLOEXEC);
    if (this->_mark_fd >= 0) {
      char bytes[8];
      if (read_at(this->_mark_fd, bytes, 8, 0) == 1) {
	this->_plain = std::memcmp(bytes, &ORDER, 8) == 0;
	// or half of one written over the other
	this->_marked = !this->_plain;
	for (int i = 0; i < 8; i++)
	  if (bytes[i] != JOURNAL_MARK[i] && bytes[i] != ((const char*)&ORDER)[i]) this->_marked = false;
      }
    }
    // ITS JOURNAL IS GONE, and the mark says what was in it: the last commits, and the
    // rest of a checkpoint if one was under way. Opened, the store would be as it was
    // at some moment before, or at two of them, and nobody told
    if (made && this->_marked && begin != emptied) {
      refused = { 0, -1, "the store's journal '" + journal + "' is gone, and with it what was committed since the last checkpoint. Put it back; or, to go on with the files as they are, remove the store's byteorder.bin" };
      ::unlink(journal.c_str());
      return false;
    }

    // what is emptied is emptied after what would fill it again, each on the disk
    if (begin == emptied && (::ftruncate(this->_fd, 0) != 0 || !durable(this->_fd))) {
      refused = { errno, -1, "" };
      return false;
    }

    const std::size_t limit = mapbuf::address_space_limit();
    for (this->_room = limit != 0 ? (std::size_t)64 << 10 : (std::size_t)1 << 20; ; this->_room /= 2) {
      this->_buffer = (char*)std::malloc(this->_room);
      if (this->_buffer != nullptr || this->_room <= 16384) break;
    }
    if (this->_buffer == nullptr) {
      refused = { ENOMEM, -1, "" };
      return false;
    }

    int fds[2] = { -1, -1 };
    const auto shut = [&] () -> bool {
      const int e = errno;
      for (int f = 0; f < 2; f++) if (fds[f] >= 0) ::close(fds[f]);
      errno = e;
      return false;
    };
    for (int f = 0; f < 2; f++) {
      fds[f] = ::open(files[f].c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
      if (fds[f] < 0) {
	refused = { errno, f, "" };
	for (int g = 0; g < f; g++) if (gone[g]) ::unlink(files[g].c_str());
	return shut();
      }
    }
    if (made || gone[0] || gone[1]) sync_directory_of(journal);

    // a store that is begun -- a new one, which has a journal with commits in it only
    // where its files are out of sight, and then it is refused below
    bool any = false;
    const bool out[2] = { gone[0] || begin == begun, gone[1] || begin == begun };
    if (!this->replay(fds, refused, any, out)) {
      for (int f = 0; f < 2; f++) if (gone[f]) ::unlink(files[f].c_str());
      return shut();
    }
    if (begin != kept)
      for (int f = 0; f < 2; f++)
	if (::ftruncate(fds[f], 0) != 0 || !durable(fds[f])) {
	  refused = { errno, f, "" };
	  return shut();
	}
    // The files whole and synced, and then the journal empty and synced: a process
    // begins with neither owing the other anything. A journal without a group is left
    // as it is, and every one is the first group's to begin (_tail is 0): a process that
    // only reads writes nothing
    if (any)
      for (int f = 0; f < 2; f++)
	if (!durable(fds[f])) {
	  refused = { errno, f, "" };
	  return shut();
	}
    if (any && !(this->begin_epoch(false) && ::ftruncate(this->_fd, (off_t)HEAD) == 0 && durable(this->_fd))) {
      // met again, it writes the same lines over the same files, or is empty
      refused = { errno, -1, "" };
      return shut();
    }
    this->_tail = 0;

    // NOTHING BELOW IS OWED TO ANYBODY: the files are the store
    for (int f = 0; wanted && f < 2; f++) {
      storeimage* image = new (std::nothrow) storeimage();
      if (image == nullptr) {
	refused = { ENOMEM, f, "" };
	break;
      }
      this->_images[f] = std::shared_ptr<storeimage>(image);
      image->_fd = fds[f];
      fds[f] = -1;
      if (::fstat(image->_fd, &st) != 0) {
	refused = { errno, f, "" };
	break;
      }
      image->_dev = st.st_dev;
      image->_ino = st.st_ino;
      if (!image->open(image->_fd, (std::streamsize)st.st_size, this)) {
	refused = { errno ? errno : ENOMEM, f, "" };
	break;
      }
    }
    if (wanted && refused.error != 0) {
      this->_images[0] = this->_images[1] = nullptr;
      // NO MEMORY FOR ITS IMAGE, where 1.0.12 opened it: the kernel counts a page that
      // may be written against a process's limits (vm.overcommit_memory 2, ulimit -d)
      // and one of a shared file against none. It is opened as that release had it
      this->_unjournalled = "the store has no journal, there is no memory for the image of its " +
	std::string(refused.file == 0 ? "hexmap" : "data file") + ": " + std::strerror(refused.error) +
	". A machine that stops may leave it in pieces";
      refused = { 0, -1, "" };
    }
    if ((!wanted || !this->_unjournalled.empty()) && this->_marked) this->say_mark(false);
    shut();
    return true;
  }

  bool storejournal::open(const std::string& journal, const std::string (&files)[2], const std::string& mark,
			  beginning begin, bool wanted, refusal& refused)
  {
    refused = { 0, -1, "" };
    if (const char* said = std::getenv("ZIGURATIP_JOURNAL")) if (std::strcmp(said, "0") == 0) wanted = false;
    struct stat st;
    // no journal is asked for, and none is there to be written out, nor was
    if (!wanted && ::stat(journal.c_str(), &st) != 0 && !says_journal(mark)) return true;

    storejournal* made = new (std::nothrow) storejournal();
    if (made == nullptr) {
      refused = { ENOMEM, -1, "" };
      return false;
    }
    if (!made->take(journal, files, mark, begin, wanted, refused)) {
      const bool unmade = refused.file == -1 && refused.why.empty() && ::stat(journal.c_str(), &st) != 0;
      delete made;
      // A STORE THAT CAN HAVE NO JOURNAL IS OPENED WITHOUT ONE, saying so: its
      // directory may not be written, or the disk is full. It is what it was
      if (unmade) {
	refused.why = "the store has no journal, '" + journal + "' cannot be made: " + std::strerror(refused.error) +
	  ". A machine that stops may leave it in pieces";
	refused.error = 0;
	return true;
      }
      return false;
    }
    if (!wanted || !made->_unjournalled.empty()) {
      refused.why = made->_unjournalled;
      delete made;
      return true;
    }
    try {
      std::lock_guard<std::mutex> hold(stores_access());
      stores().push_back(made);
    } catch (const std::bad_alloc&) {
      delete made;
      refused = { ENOMEM, -1, "" };
      return false;
    }
    return true;
  }

  std::shared_ptr<storeimage> storejournal::attach(const std::string& path, bool write)
  {
    std::lock_guard<std::mutex> hold(stores_access());
    if (stores().empty()) return nullptr;
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return nullptr;
    for (storejournal* store : stores())
      for (const auto& image : store->_images)
	if (image->_dev == st.st_dev && image->_ino == st.st_ino) {
	  if (write) image->_writers++;
	  return image;
	}
    return nullptr;
  }

  void storejournal::detach(const std::shared_ptr<storeimage>& image, bool write)
  {
    if (!write) return;
    std::lock_guard<std::mutex> hold(stores_access());
    image->_writers--;
    std::vector<storejournal*>& all = stores();
    for (std::size_t i = 0; i < all.size(); i++)
      if (all[i]->_images[0] == image || all[i]->_images[1] == image) {
	if (all[i]->_images[0]->_writers > 0 || all[i]->_images[1]->_writers > 0) return;
	all[i]->finish();
	delete all[i];
	all.erase(all.begin() + (std::ptrdiff_t)i);
	return;
      }
  }

  bool storejournal::close(const std::string& path)
  {
    std::lock_guard<std::mutex> hold(stores_access());
    std::vector<storejournal*>& all = stores();
    if (all.empty()) return true;
    struct stat st;
    const bool there = ::stat(path.c_str(), &st) == 0;
    for (std::size_t i = 0; i < all.size(); i++) {
      bool its = all[i]->_path == path;
      for (const auto& image : all[i]->_images)
	if (there && image->_dev == st.st_dev && image->_ino == st.st_ino) its = true;
      if (!its) continue;
      const bool ok = all[i]->finish();
      delete all[i];
      all.erase(all.begin() + (std::ptrdiff_t)i);
      return ok;
    }
    return true;
  }

}
