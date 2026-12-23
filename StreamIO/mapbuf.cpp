#include "mapbuf.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>

namespace Zigurat
{

  // 1 GiB of address space per mapping: nothing is committed until touched,
  // and a store past it remaps once to twice the size. Not under an
  // address-space limit, which counts it (reserve, below).
  const std::size_t mapbuf::RESERVE = (std::size_t)1 << 30;

  // and a megabyte of FILE per ftruncate: one call where there were six a
  // page. A store page divides it at every size a store is opened with, so
  // a growth a kill leaves behind is a whole number of pages of zeros --
  // which is the shape the engine's own startup already knows what to do
  // with (pages the hexmap does not cover are refreed).
  const std::size_t mapbuf::CHUNK = (std::size_t)1 << 20;

  static std::size_t page_round(std::size_t n)
  {
    static const std::size_t page = (std::size_t)::sysconf(_SC_PAGESIZE);
    return (n + page - 1) / page * page;
  }

  // asked at every reservation, which is rare (an open, a growth past the
  // mapping), so a limit set while the process runs is the one obeyed
  std::size_t mapbuf::address_space_limit()
  {
    struct rlimit rl;
    if (::getrlimit(RLIMIT_AS, &rl) != 0) return 0;
    if (rl.rlim_cur == RLIM_INFINITY) return 0;
    return (std::size_t)rl.rlim_cur;
  }

  bool mapbuf::take_blocks(int fd, std::streamsize from, std::streamsize to)
  {
    if (from >= to) return true;
    struct rlimit most;
    if (::getrlimit(RLIMIT_FSIZE, &most) == 0 && most.rlim_cur != RLIM_INFINITY && (rlim_t)to > most.rlim_cur) {
      errno = EFBIG;
      return false;
    }
#if defined(__linux__)
    int e = 0;
    do {
      e = (::fallocate(fd, FALLOC_FL_KEEP_SIZE, (off_t)from, (off_t)(to - from)) == 0) ? 0 : errno;
    } while (e == EINTR);
    if (e == ENOSPC || e == EDQUOT || e == EFBIG || e == EIO) { errno = e; return false; }
#elif defined(__APPLE__)
    fstore_t f;
    std::memset(&f, 0, sizeof f);
    f.fst_flags = F_ALLOCATEALL;
    f.fst_posmode = F_PEOFPOSMODE;
    f.fst_length = (off_t)(to - from);
    if (::fcntl(fd, F_PREALLOCATE, &f) != 0 && errno == ENOSPC) return false;
#else
    (void)fd;
#endif
    return true;
  }

  mapbuf::mapbuf()
    : _fd(-1), _base(nullptr), _capacity(0), _size(0), _file(0), _pos(0), _blocks(0), _refused(0), _writable(false)
  {
  }

  mapbuf::~mapbuf()
  {
    this->close();
  }

  mapbuf* mapbuf::open(const std::string& path, std::ios_base::openmode mode)
  {
    this->close();

    const bool out = (mode & std::ios_base::out) != 0;
    int flags = out ? (O_RDWR | O_CREAT) : O_RDONLY;
    if (mode & std::ios_base::trunc) flags |= O_TRUNC;

    int fd = ::open(path.c_str(), flags, 0644);
    if (fd < 0) return nullptr;

    // a refusal's errno is the caller's to name (ENOMEM where the address
    // space was refused), so the close after it must not move it
    struct stat st;
    if (::fstat(fd, &st) != 0) {
      const int e = errno;
      ::close(fd);
      errno = e;
      return nullptr;
    }

#if defined(__linux__)
    // A LENGTH IS NO PROMISE OF BLOCKS (1.2.3): a writer that was killed has
    // grown its file up to a chunk past what it wrote, and a copy may have been
    // made sparse. A write into such a hole on a full disk is the end of the
    // process, and one refused in its place would leave a tree half written. So
    // a writer has the blocks of the whole file before it begins, or none begins
    if (out && (std::streamsize)st.st_blocks * 512 < (std::streamsize)st.st_size && !take_blocks(fd, 0, (std::streamsize)st.st_size)) {
      const int e = errno;
      ::close(fd);
      errno = e;
      return nullptr;
    }
#endif
    this->_fd = fd;
    this->_writable = out;
    this->_size = (std::streamsize)st.st_size;
    this->_file = this->_size;
    this->_pos = 0;
    this->_blocks = this->_size;
    this->_refused = 0;

    if (!this->reserve((std::size_t)this->_size)) {
      const int e = errno;
      ::close(fd);
      this->_fd = -1;
      this->_size = 0;
      this->_file = 0;
      this->_writable = false;
      errno = e;
      return nullptr;
    }
    return this;
  }

  mapbuf* mapbuf::close()
  {
    // The exact length is what a closed file owes every reader of it. A
    // close cannot report, so a shrink that fails here (EIO, a read-only
    // remount) leaves the growth behind -- whole pages of zeros, which the
    // engine's startup refrees and its coverage walk now trims past;
    // sync_to_disk is the path that returns the failure to a caller who
    // can do something with it.
    this->shrink();
    this->unmap();
    if (this->_fd >= 0) {
      ::close(this->_fd);
      this->_fd = -1;
    }
    this->_size = 0;
    this->_file = 0;
    this->_pos = 0;
    this->_writable = false;
    return this;
  }

  void mapbuf::unmap()
  {
    if (this->_base != nullptr) {
      ::munmap(this->_base, this->_capacity);
      this->_base = nullptr;
      this->_capacity = 0;
    }
  }

  // Maps [0, capacity) with capacity at least n, page rounded: RESERVE with
  // no address-space limit, twice n (and a CHUNK at least) under one.
  // Mapping past the file's end is allowed; touching past it is not, and
  // nothing here does: a write past the end goes through grow, which moves
  // the end first.
  //
  // A REFUSED ASK IS MADE AGAIN FOR WHAT IS NEEDED AND A SIXTEENTH, the
  // rule cocolog's own growths keep: under `ulimit -v 4000000' the fourth
  // gigabyte of a store's four mappings was refused while the megabyte the
  // file needed was there. And a refusal of both leaves the mapping it had
  // (map_to), so a reader keeps what it had mapped and a writer's grow fails.
  bool mapbuf::reserve(std::size_t n)
  {
    if (this->_base != nullptr && n <= this->_capacity) return true;
    const std::size_t need = page_round(n);
    std::size_t capacity;
    if (address_space_limit() != 0) {
      capacity = need * 2;
      if (capacity < CHUNK) capacity = CHUNK;
    } else {
      capacity = need > RESERVE ? need : RESERVE;
    }
    // a store past the reservation doubles it, so remaps stay rare
    if (this->_base != nullptr && capacity < this->_capacity * 2)
      capacity = this->_capacity * 2;
    capacity = page_round(capacity);
    if (this->map_to(capacity)) return true;
    std::size_t least = page_round(n + n / 16);
    if (least == 0) least = page_round(1);
    return least < capacity && this->map_to(least);
  }

  // THE OLD MAPPING STANDS UNTIL A NEW ONE IS MADE. Through 1.0.2 a remap
  // unmapped first, and a refused mmap left the stream with no mapping at
  // all and a length it no longer covered -- the next read a memcpy from a
  // null base. Linux's mremap grows the mapping in place or moves it, the
  // limit charged only what it adds; elsewhere the new range is mapped
  // beside the old before the old goes (macOS has no RLIMIT_AS to keep).
  // Nothing outside this file holds an address inside the mapping -- every
  // byte goes through xsgetn and xsputn -- so the mapping may move.
  bool mapbuf::map_to(std::size_t capacity)
  {
    const int prot = PROT_READ | (this->_writable ? PROT_WRITE : 0);
    void* base = MAP_FAILED;
    if (this->_base == nullptr) {
      base = ::mmap(nullptr, capacity, prot, MAP_SHARED, this->_fd, 0);
    } else {
#if defined(__linux__)
      base = ::mremap(this->_base, this->_capacity, capacity, MREMAP_MAYMOVE);
#else
      base = ::mmap(nullptr, capacity, prot, MAP_SHARED, this->_fd, 0);
      if (base != MAP_FAILED) ::munmap(this->_base, this->_capacity);
#endif
    }
    if (base == MAP_FAILED) return false;
    this->_base = (char*)base;
    this->_capacity = capacity;
    return true;
  }

  // WHAT LIES PAST A READER'S MAPPING IS READ BY PREAD. A reader's length
  // is the file's (refresh), and a file that grew past a reservation the
  // address space would not widen is longer than its mapping: read through
  // the mapping that part would be a fault, and stopped at the mapping it
  // would be a store shorter than it is, which the engine cannot tell from
  // one that holds less. The page cache is one: pread reads what the
  // mapping would have. A writer never gets here -- its grow fails first.
  std::streamsize mapbuf::read_at(char* s, std::streamsize n, std::streamsize at)
  {
    std::streamsize got = 0;
    while (got < n) {
      const ssize_t r = ::pread(this->_fd, s + got, (std::size_t)(n - got), (off_t)(at + got));
      if (r < 0 && errno == EINTR) continue;
      if (r <= 0) break;
      got += (std::streamsize)r;
    }
    return got;
  }

  // A READER'S LENGTH IS THE FILE'S, which between a writer's syncs may
  // include growth nothing has written into yet (grow() below). Nothing
  // reads there -- the engine only ever addresses records inside pages it
  // was given -- so the difference reaches no caller; but it is why `_size'
  // means "what was written" on the writing side only. A length the mapping
  // could not be widened to is kept all the same: what lies past the
  // mapping is read by pread (read_at).
  bool mapbuf::refresh()
  {
    if (this->_fd < 0) return false;
    struct stat st;
    if (::fstat(this->_fd, &st) != 0) return false;
    if ((std::streamsize)st.st_size != this->_size) {
      this->_size = (std::streamsize)st.st_size;
      this->_file = this->_size;
      if ((std::size_t)this->_size > this->_capacity)
        return this->reserve((std::size_t)this->_size);
    }
    return true;
  }

  // A WRITER'S ROOM IS MADE BEFORE ITS WRITES. Under an address-space limit
  // the mapping is twice the store and grows with it (reserve), so a grow
  // can be refused: xsputn then writes nothing and answers short, the
  // stream sets badbit, and the engine -- which clears a stream before each
  // write and checks none after -- went on. A fresh page refused in the
  // middle went into the engine's page list with nothing under it in the
  // file, every row put in it was lost, and the commit said nothing (the
  // next process: `the row at ordinal 18 does not read as a clause').
  // So the engine asks first, of both files, for the whole page: a true
  // answer is room the page's writes cannot be refused, and a false one has
  // changed nothing, the allocation failing before a byte is written
  // (mvccs-lib.cicili, allocate_new_page).
  bool mapbuf::make_room(std::streamsize length)
  {
    if (!this->_writable || this->_fd < 0 || length < 0) return false;
    if (!this->reserve((std::size_t)length)) return false;
    if (length <= this->_blocks) return true;
    if (!take_blocks(this->_fd, this->_blocks, length)) return false;
    this->_blocks = length;
    return true;
  }

  // THE FILE IS MADE LONG ENOUGH, A CHUNK AT A TIME, AND NOTHING ELSE HERE
  // WRITES A BYTE. _size is what has been written -- the length the engine
  // is promised and every seek to the end answers; _file is what the file
  // is on disk, which runs up to CHUNK ahead so that six extending writes
  // of a fresh store page cost one ftruncate between them instead of six.
  // shrink() below puts the two back together.
  bool mapbuf::grow(std::streamsize length)
  {
    if (!this->_writable || this->_fd < 0) return false;
    if (length <= this->_size) return true;
    if ((std::size_t)length > this->_capacity && !this->reserve((std::size_t)length)) return false;
    if (length > this->_file) {
      // a chunk, or as much as is needed where a chunk is more than the file may have
      std::streamsize want =
        (std::streamsize)((((std::size_t)length + CHUNK - 1) / CHUNK) * CHUNK);
      if (::ftruncate(this->_fd, (off_t)want) != 0) {
        want = length;
        if (::ftruncate(this->_fd, (off_t)want) != 0) return false;
      }
      this->_file = want;
    }
    this->_size = length;
    return true;
  }

  // The file cut back to what was written. Called at every sync and at
  // close, which is what makes "exactly as long as what was written" true
  // wherever anybody can observe it: a reader of the length, a next
  // process, a copy of the directory. The pages dropped here are the ones
  // grow() made and nothing wrote, so nothing is lost with them.
  bool mapbuf::shrink()
  {
    if (!this->_writable || this->_fd < 0) return true;
    if (this->_file <= this->_size) return true;
    if (::ftruncate(this->_fd, (off_t)this->_size) != 0) return false;
    this->_file = this->_size;
    // the blocks taken past it went with it
    if (this->_blocks > this->_size) this->_blocks = this->_size;
    return true;
  }

  std::streamsize mapbuf::size()
  {
    if (!this->_writable) this->refresh();
    return this->_size;
  }

  bool mapbuf::sync_to_disk()
  {
    if (this->_fd < 0) return false;
    if (!this->_writable) return true;
    // what is made durable is a file exactly as long as its writes
    if (this->_refused == 0 && !this->shrink()) this->_refused = errno;
    if (this->_refused == 0 && this->_base != nullptr && this->_size > 0
        && ::msync(this->_base, page_round((std::size_t)this->_size), MS_SYNC) != 0) this->_refused = errno;
    if (this->_refused == 0 && ::fsync(this->_fd) != 0) this->_refused = errno;
    if (this->_refused != 0) { errno = this->_refused; return false; }
    return true;
  }

  mapbuf::pos_type mapbuf::seekoff(off_type off, std::ios_base::seekdir dir, std::ios_base::openmode)
  {
    if (this->_fd < 0) return pos_type(off_type(-1));
    std::streamsize base = 0;
    if (dir == std::ios_base::cur) base = this->_pos;
    else if (dir == std::ios_base::end) { if (!this->_writable) this->refresh(); base = this->_size; }
    const std::streamsize target = base + (std::streamsize)off;
    if (target < 0) return pos_type(off_type(-1));
    this->_pos = target;
    return pos_type(off_type(target));
  }

  mapbuf::pos_type mapbuf::seekpos(pos_type pos, std::ios_base::openmode which)
  {
    return this->seekoff(off_type(pos), std::ios_base::beg, which);
  }

  // A READ IS A MEMCPY FROM THE MAPPING, and one that runs past it -- a
  // reader's, whose mapping an address-space limit kept short (map_to) --
  // is xsgetn_past's, out of line. With the pread loop inlined here, the
  // first cut of 1.0.3, every read, nearly all of which the mapping holds,
  // saved six registers where 1.0.2's saved three: 55 instructions a read
  // where 1.0.2's took 35, 23.6 million more in a query of 20 000 asserts.
  std::streamsize mapbuf::xsgetn(char* s, std::streamsize n)
  {
    if (this->_fd < 0 || n <= 0) return 0;
    if (this->_pos + n > this->_size && !this->_writable) this->refresh();
    std::streamsize avail = this->_size - this->_pos;
    if (avail <= 0) return 0;
    if (avail > n) avail = n;
    if ((std::size_t)(this->_pos + avail) > this->_capacity) return this->xsgetn_past(s, avail);
    std::memcpy(s, this->_base + this->_pos, (std::size_t)avail);
    this->_pos += avail;
    return avail;
  }

  // the part inside the mapping by memcpy, the rest by pread (read_at)
  __attribute__((noinline, cold))
  std::streamsize mapbuf::xsgetn_past(char* s, std::streamsize avail)
  {
    std::streamsize mapped = (std::streamsize)this->_capacity - this->_pos;
    if (mapped < 0) mapped = 0;
    if (mapped > 0) std::memcpy(s, this->_base + this->_pos, (std::size_t)mapped);
    std::streamsize got = mapped + this->read_at(s + mapped, avail - mapped, this->_pos + mapped);
    this->_pos += got;
    return got;
  }

  std::streamsize mapbuf::xsputn(const char* s, std::streamsize n)
  {
    if (this->_fd < 0 || !this->_writable || n <= 0) return 0;
    if (this->_pos + n > this->_size && !this->grow(this->_pos + n)) {
      if (this->_refused == 0) this->_refused = (errno != 0) ? errno : EIO;
      return 0;
    }
    std::memcpy(this->_base + this->_pos, s, (std::size_t)n);
    this->_pos += n;
    return n;
  }

  mapbuf::int_type mapbuf::underflow()
  {
    if (this->_fd < 0) return traits_type::eof();
    if (this->_pos >= this->_size && !this->_writable) this->refresh();
    if (this->_pos >= this->_size) return traits_type::eof();
    if ((std::size_t)this->_pos >= this->_capacity) {
      char c = 0;
      if (this->read_at(&c, 1, this->_pos) != 1) return traits_type::eof();
      return traits_type::to_int_type(c);
    }
    return traits_type::to_int_type(this->_base[this->_pos]);
  }

  mapbuf::int_type mapbuf::uflow()
  {
    int_type c = this->underflow();
    if (c != traits_type::eof()) this->_pos++;
    return c;
  }

  mapbuf::int_type mapbuf::overflow(int_type c)
  {
    if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
    if (this->_fd < 0 || !this->_writable) return traits_type::eof();
    if (this->_pos + 1 > this->_size && !this->grow(this->_pos + 1)) {
      if (this->_refused == 0) this->_refused = (errno != 0) ? errno : EIO;
      return traits_type::eof();
    }
    this->_base[this->_pos++] = traits_type::to_char_type(c);
    return c;
  }

  mapbuf::int_type mapbuf::pbackfail(int_type c)
  {
    if (this->_fd < 0 || this->_pos <= 0) return traits_type::eof();
    this->_pos--;
    if (!traits_type::eq_int_type(c, traits_type::eof())) {
      if (this->_writable) this->_base[this->_pos] = traits_type::to_char_type(c);
      else {
        char was = 0;
        if ((std::size_t)this->_pos < this->_capacity) was = this->_base[this->_pos];
        else if (this->read_at(&was, 1, this->_pos) != 1) { this->_pos++; return traits_type::eof(); }
        if (!traits_type::eq(was, traits_type::to_char_type(c)))
          { this->_pos++; return traits_type::eof(); }
      }
    }
    return traits_type::not_eof(c);
  }

  std::streamsize mapbuf::showmanyc()
  {
    if (this->_fd < 0) return -1;
    if (!this->_writable) this->refresh();
    return this->_size - this->_pos;
  }

}
