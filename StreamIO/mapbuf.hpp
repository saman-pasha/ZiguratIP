
#ifndef __MAPBUF_HPP__
#define __MAPBUF_HPP__

#include "storebuf.hpp"
#include <streambuf>
#include <string>
#include <cstdint>

namespace Zigurat
{

  // A streambuf over a memory-mapped file: the store's alternative to
  // std::basic_filebuf.
  //
  // WHY. A filebuf drops its buffer at every seek, so a store that seeks
  // before every read and every write -- the MVCCS engine, which reads a
  // control block, a hexmap byte or a record with a seek in front of each
  // -- pays a syscall or two per access; a commit of 7000 rows flips 28000
  // control blocks that way. Mapped, a seek is an integer and a read is a
  // memcpy; the kernel's page cache is the buffer and every mapping of the
  // file shares it, so a writer's bytes are visible to a reader's mapping
  // the moment they are written, with no flush between them.
  //
  // EVERY BYTE OF CONTENT GOES THROUGH THE MAPPING, and only the FILE'S
  // LENGTH is moved by a system call. That division is load-bearing and was
  // learnt the expensive way; see "growing" below.
  //
  // THE FILE IS EXACTLY AS LONG AS WHAT WAS WRITTEN at every sync and at
  // close. The engine finds its end by seeking to it (page_count = length /
  // page_size), so a file left longer than its writes would grow phantom
  // pages. Address space is reserved ahead -- RESERVE bytes mapped beyond
  // the file's end, which is legal and costs nothing until touched -- and
  // a fill_n of a page is one write, not eight thousand: the stream above
  // overrides fill_n to write a block.
  //
  // GROWING IS A CHUNK AT A TIME, AND CUT BACK AT EVERY SYNC. A mapped page
  // may not be touched past the file's end, so an extending write has to
  // move the end first -- and moving it is a metadata transaction: 115 us a
  // call on APFS, 4 on ext4. A fresh store page is six extending writes
  // (four of its hexmap slice, two of the page), so at one call per write a
  // store grew at ~700 us a page on APFS and a process writing 128 000 rows
  // spent two thirds of itself inside ftruncate. The file is grown CHUNK
  // bytes ahead instead -- one call per megabyte, ~5 us a page on both
  // systems -- and `sync_to_disk' and `close' cut it back to what was
  // written, so every reader of its length sees the exact one and a clean
  // exit leaves an exact file.
  //
  // WHAT WAS TRIED IN BETWEEN, AND WHAT IT WAS WRONGLY BLAMED FOR: making
  // the extending write a pwrite (ZiguratIP c4a7e19). It was faster than
  // one ftruncate a write and kept the length exact at every instant, and
  // it was withdrawn because a store written that way came out
  // intermittently unreadable to the next process on Linux/ext4. THAT
  // CONCLUSION, WHICH THIS COMMENT USED TO STATE, WAS WRONG. The fault was
  // the version clock (saman-pasha/ZiguratIP#32, diagnosed downstream): a
  // flush fast enough stamps its rows with a time that has not happened
  // yet, and a reader in a fresh process cannot see rows born after its own
  // snapshot. It survived the withdrawal at the same rate, and the three
  // growth strategies only moved the lead -- -16.5 ms, +9.6, +26.3 at
  // 32 000 rows -- which is how a storage commit with no defect in it came
  // to look like a cause. The engine settles the clock at commit now; see
  // clock_settle in MVCCS-cicili/mvccs-lib.cicili.
  //
  // The chunked grow stays on its own merits: fastest of the three on both
  // filesystems, and one path writing the bytes is a rule worth keeping
  // whatever the bug turned out to be. It did not fix anything, and this
  // comment is not going to say it did.
  //
  // ONE POSITION, shared by reads and writes, as a filebuf has: the engine
  // was written against that and it stays true here.
  //
  // A READER SEES A WRITER'S GROWTH. A reader's mapbuf learns the file's
  // current length by fstat whenever a read or a seek reaches past the
  // length it knew -- the rare case -- and remaps only if the reservation
  // is outgrown. So per-thread read-only streams over a store another
  // stream is appending to keep answering.
  //
  // UNDER AN ADDRESS-SPACE LIMIT A MAPPING ASKS FOR WHAT IT NEEDS (1.0.3).
  // RESERVE is address space, and RLIMIT_AS (`ulimit -v') counts it though
  // nothing is committed: two mappings a store and two more for each thread
  // that reads it privately took 4 GiB of a 4 GB limit for a store of a
  // megabyte, and the fourth mapping was refused. Where getrlimit says the
  // address space is bounded, a mapping reserves twice what it needs (never
  // less than a CHUNK) and grows by doubling; with no limit it reserves
  // RESERVE, as before. Either way an ask the system refuses is made again
  // for what is needed and a sixteenth, and a remap keeps the old mapping
  // standing until a new one is made (mremap on Linux), so a refused remap
  // loses nothing: a writer's grow fails, as a full disk's would, and a
  // reader reads what lies past its mapping by pread.
  //
  // Durability is sync_to_disk: msync of the written range, then fsync.
  // POSIX only; the server opens a filestream elsewhere.
  class mapbuf : public storebuf
  {
  public:
    // bytes of address space mapped ahead of the file's end
    static const std::size_t RESERVE;
    // bytes the FILE is grown by when a write runs past its end
    static const std::size_t CHUNK;

    // the process's address-space limit in bytes (RLIMIT_AS), 0 for none:
    // what a mapping's reservation is held to, and what a refused open can
    // name as its cause
    static std::size_t address_space_limit();

    // the disk's blocks for what FD's file is to hold from FROM to TO, taken
    // before a byte of it is written, its length untouched: false, errno
    // saying why, where they are not to be had. A filesystem that cannot say
    // is believed (1.2.1)
    static bool take_blocks(int fd, std::streamsize from, std::streamsize to);

    mapbuf();
    virtual ~mapbuf();

    mapbuf(const mapbuf&) = delete;
    mapbuf& operator=(const mapbuf&) = delete;

    // in: read only. out: read and write, the file created if missing.
    // trunc: emptied first. Null when the file cannot be opened or mapped,
    // with errno saying why (ENOMEM where the address space was refused; ENOSPC
    // where a file to be written has holes and the disk no blocks for them,
    // 1.2.3).
    mapbuf* open(const std::string& path, std::ios_base::openmode mode);
    mapbuf* close() override;
    bool is_open() const override { return this->_fd >= 0; }
    bool writable() const { return this->_writable; }

    // the file's current length (a reader's view is refreshed first)
    std::streamsize size();
    // false for good once a write or a sync was refused (1.2.1): the kernel
    // forgets what it could not write, and says yes to the next one
    bool sync_to_disk() override;

    // A WRITER'S ROOM IS MADE BEFORE ITS WRITES (1.0.3): the mapping widened
    // to cover LENGTH, the file and its length untouched, so a write up to
    // LENGTH after a true answer cannot fail for want of address space, and
    // a false one changes nothing. False for a reader. Nor for want of disk
    // (1.2.1): the blocks are taken here, where through 1.2.0 the write itself
    // met the full disk, which for a mapping is the end of the process.
    bool make_room(std::streamsize) override;

  protected:
    pos_type seekoff(off_type, std::ios_base::seekdir,
                     std::ios_base::openmode = std::ios_base::in | std::ios_base::out) override;
    pos_type seekpos(pos_type,
                     std::ios_base::openmode = std::ios_base::in | std::ios_base::out) override;
    std::streamsize xsgetn(char*, std::streamsize) override;
    std::streamsize xsputn(const char*, std::streamsize) override;
    int_type underflow() override;
    int_type uflow() override;
    int_type overflow(int_type) override;
    int_type pbackfail(int_type) override;
    std::streamsize showmanyc() override;
    int sync() override { return 0; }

  private:
    bool refresh();                    // learn the length another stream may have given the file
    bool reserve(std::size_t);         // map at least this many bytes from offset 0
    bool map_to(std::size_t);          // map exactly this many, the old mapping standing on a refusal
    std::streamsize read_at(char*, std::streamsize, std::streamsize);  // past the mapping, by pread
    std::streamsize xsgetn_past(char*, std::streamsize);  // a read the mapping does not hold all of
    bool grow(std::streamsize);        // make the file long enough to write this far (a writer only)
    bool shrink();                     // and cut it back to what was written
    void unmap();

    int _fd;
    char* _base;
    std::size_t _capacity;             // bytes mapped
    std::streamsize _size;             // what has been WRITTEN: the length the engine is promised
    std::streamsize _file;             // what the file is on disk, which may be a chunk ahead
    std::streamsize _pos;              // the one position
    std::streamsize _blocks;           // the file has its blocks up to here (make_room)
    int _refused;                      // errno of the first write or sync refused, for good
    bool _writable;
  };

}

#endif // __MAPBUF_HPP__
