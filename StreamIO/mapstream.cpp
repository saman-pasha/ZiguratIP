#include "mapstream.hpp"

namespace Zigurat
{

  static mapbuf* buffer_of(std::basic_streambuf<char>* buf)
  {
    return dynamic_cast<mapbuf*>(buf);
  }

  mapstream::mapstream()
    : hbostream(new mapbuf())
  {
  }

  mapstream::mapstream(std::basic_string<char> filename, std::ios_base::openmode mode)
    : hbostream(new mapbuf())
  {
    if (buffer_of(this->rdbuf())->open(filename, mode) == nullptr)
      this->setstate(std::ios_base::failbit);
  }

  void mapstream::open(std::basic_string<char> filename, std::ios_base::openmode mode)
  {
    mapbuf* buffer = buffer_of(this->rdbuf());
    if (buffer == nullptr) {
      this->setstate(std::ios_base::failbit);
      return;
    }
    buffer->close();
    if (buffer->open(filename, mode) == nullptr)
      this->setstate(std::ios_base::failbit);
    else
      this->clear();
  }

  bool mapstream::is_open() const
  {
    mapbuf* buffer = buffer_of(this->rdbuf());
    return buffer != nullptr && buffer->is_open();
  }

  void mapstream::close()
  {
    mapbuf* buffer = buffer_of(this->rdbuf());
    if (buffer != nullptr) buffer->close();
  }

  std::basic_ostream<mapstream::char_type>& mapstream::fill_n(size_t n, char_type val)
  {
    if (n == 0) return *this;
    // bounded scratch ON THE STACK (1.0.3): a fill of any size is a few
    // block writes from one buffer, and never an allocation. Through 1.0.2
    // each fill made a vector of up to 64 KB, and under an address-space
    // limit (ulimit -v) its refusal was a std::bad_alloc out of a rollback's
    // free_pointer, which nothing above it catches: the process aborted. A
    // write into the mapping is a memcpy, so 16 KB at a time is four writes
    // to a page of 64 KB.
    char_type scratch[16384];
    const size_t block = n < sizeof scratch ? n : sizeof scratch;
    for (size_t i = 0; i < block; i++) scratch[i] = val;
    while (n > 0) {
      const size_t take = n < block ? n : block;
      this->write(scratch, (std::streamsize)take);
      if (!this->good()) break;
      n -= take;
    }
    return *this;
  }

  bool mapstream::sync_to_disk()
  {
    mapbuf* buffer = buffer_of(this->rdbuf());
    return buffer != nullptr && buffer->sync_to_disk();
  }

  bool mapstream::make_room(std::streamsize length)
  {
    mapbuf* buffer = buffer_of(this->rdbuf());
    return buffer != nullptr && buffer->make_room(length);
  }

  mapstream::~mapstream()
  {
    if (this->rdbuf() != nullptr) delete this->rdbuf();
  }

}
