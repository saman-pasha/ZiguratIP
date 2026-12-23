
#ifndef __FILESTREAM_HPP__
#define __FILESTREAM_HPP__

#include "hbostream.hpp"
#include <fstream>

namespace Zigurat
{

  // A file read and written by system calls: what a store stands on where it is
  // not mapped (/MEMORY/STORE_IO: FILE), and the engine's own tests.
  //
  // A WRITE GOES WHERE IT WAS MEANT TO, AND ONE THAT IS REFUSED IS NEVER
  // FORGOTTEN (1.2.1). Through 1.2.0 the buffer was std::basic_filebuf, which
  // keeps the bytes a full disk refused and writes them again when it is next
  // asked for anything -- from wherever the refused write had got to, so that
  // they land beside their place -- and which passes over every write in
  // between. Neither the engine nor its commit could tell: a seek clears the
  // stream's state. The buffer is this file's own now (placebuf, in
  // filestream.cpp): each piece is written at its own offset; and from a piece
  // that is refused on nothing is written any more, to this file or to the one
  // it is beside (binarystream::beside), and every sync says no. Whoever opens
  // the two again finds what a process killed at that write leaves, with all
  // that a sync has promised.
  class filestream : public hbostream
  {
  private:
    // the file's; what the stream reads and writes through may be put before it
    // (rdbuf), as a test that counts does
    std::basic_streambuf<char>* _own = nullptr;

  public:
    using hbostream::hbostream;

    filestream();
    explicit filestream(std::basic_string<char>, std::ios_base::openmode = std::ios_base::in | std::ios_base::out);

    filestream& operator=(const filestream&) = delete;
    filestream& operator=(filestream&&);

    void open(std::basic_string<char>, std::ios_base::openmode = std::ios_base::in | std::ios_base::out);
    bool is_open() const;
    void close();

    // fsync. False if the file is not open, if the kernel refuses, or if a write
    // or a sync was refused since the file was opened, errno saying why it was --
    // the caller is committing, so it wants to know rather than to be told
    // everything went fine.
    bool sync_to_disk() override;

    // the disk's blocks for a file of LENGTH, taken before they are written, so
    // that no write up to there finds the disk full: false, and nothing changed,
    // where they are not to be had. A filesystem that cannot say is believed
    bool make_room(std::streamsize) override;

    void beside(binarystream& other) override;

    void swap(filestream&);

    virtual ~filestream();
  };

}

#endif // __FILESTREAM_HPP__
