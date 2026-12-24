#ifndef __STOREJOURNAL_HPP__
#define __STOREJOURNAL_HPP__

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ios>
#include <memory>
#include <string>
#include <sys/types.h>

namespace Zigurat
{

  class storejournal;

  // A STORE'S TWO FILES, AND WHAT A MACHINE THAT STOPS LEAVES OF THEM (1.1.0)
  //
  // The engine writes a store in place: a row's flags in one file, its fields in
  // the other, a node of a tree over the node that was there. A process that is
  // killed leaves every write it made and none after, and the engine's open
  // mends what stands half made (MVCCS-cicili/README.md, 1.0.6). A machine that
  // stops -- its power gone, its kernel dead -- leaves nothing of the kind. The
  // files were mapped MAP_SHARED, and the kernel wrote any page of them whenever
  // it liked: after a stop each block of 4 KB is as it was at some moment since
  // the last sync, whatever its neighbours are. Half a commit; a row that is
  // there by one file and not by the other; an index in pieces, with nothing to
  // say so. No order of syncs in a commit mends that, because the kernel does not
  // wait for one to write.
  //
  // SO THE KERNEL IS GIVEN NOTHING TO WRITE. The files are mapped MAP_PRIVATE,
  // one image of each for the whole process (storeimage), and the engine's writes
  // stay in its memory. Which lines of 64 bytes changed is kept as they are
  // written. A commit gathers them from both files into one GROUP, appends it to a
  // journal beside the store and syncs that one file; the group holds a sum of
  // everything in it. When enough has gathered the files themselves are written
  // from the image and synced, and the journal begins again: a CHECKPOINT.
  //
  // What a stop leaves is then the files as the last checkpoint left them, some
  // of the next one's blocks among them, and the journal. The open writes every
  // whole group over the files again, in order, and has the store exactly as it
  // was IN THE IMAGE AT THE LAST GROUP: a state the engine's memory was in
  // between two of its writes, which is what a killed process leaves, and what
  // the engine's open has been able to mend since 1.0.6. A group that did not
  // arrive whole is not there, and no commit in it had returned.
  //
  // THE RULES IT STANDS ON
  //
  // * A group is synced before any block of the files is written from an image
  //   that has it. A checkpoint therefore flushes first, always.
  // * And over what is synced: a group is the lines that changed, so the files
  //   are synced once before a process's first (another may have written them
  //   without a journal), and a journal's groups before an open writes them into
  //   the files.
  // * A sync that was refused is not asked again as it stands. Linux lets go of
  //   the pages it could not write as if they were on the disk, and the next sync
  //   says yes: what was in them is written again first, the header, a group, a
  //   checkpoint's blocks, or a whole file.
  // * And an open reads the disk: a journal that may have groups is synced, and what
  //   the kernel holds of it let go, before a word of it is believed. What another
  //   process was refused is not to be poured into the files from the kernel's memory.
  // * The files are synced before the journal's groups are given up. The new
  //   epoch has a salt of its own, every sum is seeded with it, and its header is
  //   synced before the first group is written over an old one: a journal whose
  //   first groups are of the last epoch and whose later ones are gone would
  //   write old lines over new.
  // * Lines count as said only once their group is synced. A group that was
  //   refused -- a full disk, a failed sync -- is taken out of the journal, and
  //   what it said is said by the next one, with what has changed since.
  // * The header says beside which files the epoch began: by a sum of the hexmap and by
  //   the time of the last commit, which stands at one place in the data file and is
  //   never the same twice. Groups are poured into no others, but where a checkpoint has
  //   written them since: a group with nothing in it says so, and is on the disk before
  //   the first block is written, by an open too. Its room is taken with the group
  //   before it, so that a disk that has filled since does not stand in its way.
  // * A group begins on a block of its own, so that writing it touches no block
  //   an earlier commit's end is in.
  // * All of it happens under the engine's exclusive guard, between two of its
  //   writes. A checkpoint may fall in the middle of a transaction (an image may
  //   not grow with the store), since a killed process may as well.
  //
  // READERS. Each thread reads through a stream of its own. One opened by path
  // over a file that has an image reads the image (mapbuf.hpp's readers map the
  // file); an image's pieces are mapped once and never move, so a reader holds an
  // address for as long as it lives.
  //
  // WHAT IT DOES NOT COVER. A disk that says a sync is done when it is not. A
  // block the disk itself loses. A store through /MEMORY/STORE_IO: FILE. On macOS
  // the sync is a barrier, which keeps the order and may lose the last commits:
  // the store is whole, as it was some moments before.
  //
  // POSIX only, as mapbuf is.

  // One of the two files, as the engine has made it: a mapping in SEGMENTS, so
  // that growing moves nothing, and which lines were written since the last group
  // and which blocks since the last checkpoint.
  class storeimage
  {
  public:
    ~storeimage();
    storeimage(const storeimage&) = delete;
    storeimage& operator=(const storeimage&) = delete;

    // what has been written: the length the engine is promised
    std::streamsize size() const { return this->_size.load(std::memory_order_acquire); }

    // N bytes at AT into S, less where the file ends before; how many
    std::streamsize get(std::streamsize at, char* s, std::streamsize n) const
    {
      const std::streamsize end = this->size();
      if (at < 0 || at >= end || n <= 0) return 0;
      if (n > end - at) n = end - at;
      const std::size_t o = (std::size_t)at & this->_mask;
      if (o + (std::size_t)n > this->_mask + 1) return this->get_across(at, s, n);
      __builtin_memcpy(s, this->_bases[(std::size_t)at >> this->_shift].load(std::memory_order_acquire) + o, (std::size_t)n);
      return n;
    }

    // N bytes from S at AT, all of them or, where there is no memory for them,
    // none. The engine's one writer at a time, under its guard
    std::streamsize put(std::streamsize at, const char* s, std::streamsize n);

    // a write up to LENGTH will not be refused for want of memory
    bool room(std::streamsize length);

    // everything written to either file is on the disk; false where it is not
    bool sync();

    // null once the store is closed
    storejournal* journal() const { return this->_journal; }

  private:
    friend class storejournal;

    static const std::size_t BLOCK = 4096;
    static const std::size_t LINE = 64;

    struct segment
    {
      std::uint64_t* lines;            // of each block, the lines written since the last group
      std::uint64_t* fresh;            // the blocks that have any
      std::uint64_t* stale;            // the blocks written since the last checkpoint
      std::size_t fresh_blocks;
      std::size_t stale_blocks;
      std::size_t filed;               // its bytes that lie over the file; what follows is memory
      segment* next;                   // among those with fresh blocks
      std::size_t number;
      std::size_t tables;              // the bytes of this and what it points to
    };

    storeimage();
    bool open(int fd, std::streamsize length, storejournal* journal);
    bool map_segment(std::size_t number);
    std::streamsize get_across(std::streamsize, char*, std::streamsize) const;
    void copy_in(std::streamsize, const char*, std::streamsize);
    void mark(segment&, std::size_t, std::size_t);
    bool write_stale();                // the stale blocks into the file, and its length
    void forget_stale(bool);           // and the memory they stood in given back

    int _fd;
    dev_t _dev;
    ino_t _ino;
    unsigned _shift;
    std::size_t _mask;
    std::size_t _slots;
    std::atomic<char*>* _bases;
    segment** _segments;
    std::size_t _mapped;               // segments there are
    std::atomic<std::streamsize> _size;
    std::streamsize _file;             // the file's own
    segment* _fresh;
    storejournal* _journal;            // null once the store is closed
    int _writers;
  };

  class storejournal
  {
  public:
    // what stands in the way of an open
    struct refusal
    {
      int error;                       // an errno; EWOULDBLOCK another process's; 0 where WHY says it all
      int file;                        // the store's file it was met at, or -1: the journal
      std::string why;
    };

    // what is to become of the files: kept as they are, made where neither is there;
    // begun, a new store's, emptied but not where the journal holds a commit of theirs;
    // emptied, whatever is there
    enum beginning { kept, begun, emptied };

    // THE STORE'S FILES, MADE WHOLE AND TAKEN IN HAND. FILES are the two, JOURNAL
    // the file beside them, MARK the store's byte order mark or "" (below). What
    // an earlier process's journal still holds is written into the files first,
    // whatever became of that process. False, and REFUSED says why: nothing is open
    // then, and the files are as they were or whole.
    //
    // From here on a mapstream opened over either path reads and writes the image,
    // in any thread of this process, until the last one that may write is closed.
    // The journal is locked (flock) for as long: a second process that opened the
    // store would take this one's journal for a dead one's.
    //
    // With ZIGURATIP_JOURNAL=0 in the environment, or WANTED false, the files are
    // made whole and left: mapped shared, as through 1.0.12. So they are where a
    // journal cannot be made, or there is no memory for the images: true all the
    // same, with why in REFUSED.
    //
    // THE MARK KEEPS AN OLDER RELEASE OUT while the journal holds what the files
    // do not have yet. One that knows no journal would read the store as it was at
    // the last checkpoint, and write; and the next open would write the journal's
    // lines over that. Every release reads the byte order mark before a byte of
    // the store and refuses one it does not know, so it says JOURNAL from the
    // first group to a clean close. AND IT TELLS WHOSE A JOURNAL IS: one that holds
    // commits beside files whose mark is plain is another store's, and files whose
    // mark says JOURNAL without one have lost theirs. Both are refused; and so are
    // files that are not the ones the header knows, whatever their mark says, and one
    // file without the other.
    static bool open(const std::string& journal, const std::string (&files)[2], const std::string& mark,
		     beginning begin, bool wanted, refusal& refused);

    // the image of the file at PATH, null where it has none; for a stream that may
    // WRITE as well, which counts among those the store is open for
    static std::shared_ptr<storeimage> attach(const std::string& path, bool write);
    static void detach(const std::shared_ptr<storeimage>&, bool write);

    // THE STORE CLOSED: what is not in the files yet is written there and synced,
    // and the journal emptied. False where that was refused; the journal has it
    // all then, and the next open writes it. By the path of either file or of the
    // journal, for an owner that keeps its streams; else the last writing stream's
    // end does it.
    static bool close(const std::string& path);

    // everything written so far is on the disk, as one group. False where it could
    // not be put there, with why() saying what refused it: nothing is lost by it,
    // and the next call says it again
    bool flush(bool then_the_files = false);

    // an engine that promised nobody anything may be let go without a sync; what
    // was written is worth one (a sequence that was drawn from)
    void keep() { this->_worth = true; }

    // where in the data file the time of the last commit stands (binarystream::stamp)
    void stamp(std::int64_t at) { this->_stamp = at; }

    // what refused the last flush, for a message
    const std::string& why() const { return this->_why; }

  private:
    friend class storeimage;

    static const std::size_t HEAD = 4096;

    storejournal();
    ~storejournal();
    bool take(const std::string&, const std::string (&)[2], const std::string&, beginning, bool, refusal&);
    bool replay(const int (&)[2], refusal&, bool&, const bool (&)[2]);
    bool begin_epoch(bool synced, int map, int data);
    bool say_writing(off_t at, std::uint64_t seq, const std::int64_t (&size)[2]);
    bool settle(int file, int fd);
    bool checkpoint(bool closing);
    bool finish();
    void relieve();
    bool due() const { return this->_dirty >= this->_most || this->_tail >= (off_t)(this->_most * storeimage::BLOCK); }
    void say_mark(bool journal);
    void take_ahead(off_t);
    bool put(const void*, std::size_t);
    bool spill();
    bool refuse(const char*);
    bool take_back(const char*);

    int _fd;
    std::string _path;
    std::string _files[2];
    int _mark_fd;
    bool _marked;                      // the mark says JOURNAL
    bool _told;                        // and is on the disk
    bool _plain;                       // it said the machine's order at the open
    std::shared_ptr<storeimage> _images[2];
    std::uint64_t _salt;
    std::uint64_t _seq;
    off_t _tail;                       // where the next group goes
    off_t _ahead;                      // the journal has its blocks up to here
    std::int64_t _stamp;               // where the last commit's time is, or -1
    std::size_t _dirty;                // blocks written since the last checkpoint
    std::size_t _most;                 // how many before the next
    std::size_t _step;
    std::size_t _page;                 // the blocks of a page of memory
    bool _groups;                      // there may be some behind the header, this epoch's or not
    bool _worth;
    bool _headed;                      // this epoch's header is on the disk
    bool _writing;                     // and a group that says the files are being written
    bool _lost[2];                     // a sync of the file was refused, and its pages may be gone
    char* _buffer;                     // a group on its way out
    std::size_t _room;
    std::size_t _held;
    off_t _at;
    std::uint64_t _sum;
    std::string _why;
    std::string _unjournalled;         // why there is none after all
  };

}

#endif // __STOREJOURNAL_HPP__
