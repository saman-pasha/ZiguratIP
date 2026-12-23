#include "mapstream.hpp"
#include "imagebuf.hpp"
#include <cerrno>
#include <memory>

namespace Zigurat
{

  static storebuf* buffer_of(std::basic_streambuf<char>* buf)
  {
    return dynamic_cast<storebuf*>(buf);
  }

  // PATH's buffer: over its image, where a journal keeps one, or over the file.
  // Null with errno where it cannot be opened. An image is not emptied: whoever
  // opened the store said whether it is fresh (storejournal::open)
  static storebuf* opened(const std::string& path, std::ios_base::openmode mode)
  {
    const bool write = (mode & std::ios_base::out) != 0;
    if (const std::shared_ptr<storeimage> image = storejournal::attach(path, write)) {
      if (!(mode & std::ios_base::trunc) || image->size() == 0) return new imagebuf(image, write);
      storejournal::detach(image, write);
      errno = EBUSY;
      return nullptr;
    }
    mapbuf* file = new mapbuf();
    if (file->open(path, mode) != nullptr) return file;
    const int e = errno;
    delete file;
    errno = e;
    return nullptr;
  }

  mapstream::mapstream()
    : hbostream(new mapbuf())
  {
  }

  mapstream::mapstream(std::basic_string<char> filename, std::ios_base::openmode mode)
    : hbostream(new mapbuf())
  {
    this->open(filename, mode);
  }

  void mapstream::open(std::basic_string<char> filename, std::ios_base::openmode mode)
  {
    if (storebuf* had = buffer_of(this->rdbuf())) had->close();
    storebuf* made = opened(filename, mode);
    if (made == nullptr) {
      this->setstate(std::ios_base::failbit);
      return;
    }
    delete this->rdbuf(made);          // which clears the state as well
  }

  bool mapstream::is_open() const
  {
    const storebuf* buffer = buffer_of(this->rdbuf());
    return buffer != nullptr && buffer->is_open();
  }

  void mapstream::close()
  {
    storebuf* buffer = buffer_of(this->rdbuf());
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
    storebuf* buffer = buffer_of(this->rdbuf());
    return buffer != nullptr && buffer->sync_to_disk();
  }

  bool mapstream::make_room(std::streamsize length)
  {
    storebuf* buffer = buffer_of(this->rdbuf());
    return buffer != nullptr && buffer->make_room(length);
  }

  bool mapstream::keeps_order() const
  {
    const storebuf* buffer = buffer_of(this->rdbuf());
    return buffer != nullptr && buffer->keeps_order();
  }

  void mapstream::keep()
  {
    storebuf* buffer = buffer_of(this->rdbuf());
    if (buffer != nullptr) buffer->keep();
  }

  void mapstream::stamp(std::streamoff at)
  {
    storebuf* buffer = buffer_of(this->rdbuf());
    if (buffer != nullptr) buffer->stamp(at);
  }

  mapstream::~mapstream()
  {
    if (this->rdbuf() != nullptr) delete this->rdbuf();
  }

}
