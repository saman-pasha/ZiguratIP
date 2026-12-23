#ifndef __STOREBUF_HPP__
#define __STOREBUF_HPP__

#include <ios>
#include <streambuf>

namespace Zigurat
{

  // What a mapstream stands on: a mapping of the file itself (mapbuf), or the
  // image a store's journal keeps of it (imagebuf).
  class storebuf : public std::streambuf
  {
  public:
    virtual ~storebuf() { }
    virtual bool is_open() const = 0;
    virtual storebuf* close() = 0;
    // what was written is on the disk; false where it is not
    virtual bool sync_to_disk() = 0;
    // a write up to LENGTH will not be refused for want of address space
    virtual bool make_room(std::streamsize length) = 0;
    // whether what is written later is on the disk no earlier, sync or none
    virtual bool keeps_order() const { return false; }
    // what was written is worth a sync at the close, promised or not
    virtual void keep() { }
    // the 16 bytes at AT are the last commit's (binarystream::stamp)
    virtual void stamp(std::streamoff) { }
  };

}

#endif // __STOREBUF_HPP__
