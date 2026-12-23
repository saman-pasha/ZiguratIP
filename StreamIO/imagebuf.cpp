#include "imagebuf.hpp"

namespace Zigurat
{

  imagebuf::imagebuf(const std::shared_ptr<storeimage>& image, bool write)
    : _image(image), _pos(0), _writable(write)
  {
  }

  imagebuf::~imagebuf()
  {
    this->close();
  }

  // the last that may write closes the store: its files whole, its journal empty
  storebuf* imagebuf::close()
  {
    if (this->_image) {
      const std::shared_ptr<storeimage> image = this->_image;
      this->_image.reset();
      storejournal::detach(image, this->_writable);
    }
    this->_pos = 0;
    return this;
  }

  bool imagebuf::sync_to_disk()
  {
    if (!this->_image) return false;
    if (!this->_writable) return true;
    return this->_image->sync();
  }

  bool imagebuf::make_room(std::streamsize length)
  {
    return this->_image && this->_writable && this->_image->room(length);
  }

  void imagebuf::keep()
  {
    if (this->_image && this->_writable && this->_image->journal() != nullptr) this->_image->journal()->keep();
  }

  void imagebuf::stamp(std::streamoff at)
  {
    if (this->_image && this->_writable && this->_image->journal() != nullptr) this->_image->journal()->stamp(at);
  }

  imagebuf::pos_type imagebuf::seekoff(off_type off, std::ios_base::seekdir dir, std::ios_base::openmode)
  {
    if (!this->_image) return pos_type(off_type(-1));
    std::streamsize base = 0;
    if (dir == std::ios_base::cur) base = this->_pos;
    else if (dir == std::ios_base::end) base = this->_image->size();
    const std::streamsize target = base + (std::streamsize)off;
    if (target < 0) return pos_type(off_type(-1));
    this->_pos = target;
    return pos_type(off_type(target));
  }

  imagebuf::pos_type imagebuf::seekpos(pos_type pos, std::ios_base::openmode which)
  {
    return this->seekoff(off_type(pos), std::ios_base::beg, which);
  }

  std::streamsize imagebuf::xsgetn(char* s, std::streamsize n)
  {
    if (!this->_image) return 0;
    const std::streamsize got = this->_image->get(this->_pos, s, n);
    this->_pos += got;
    return got;
  }

  std::streamsize imagebuf::xsputn(const char* s, std::streamsize n)
  {
    if (!this->_image || !this->_writable) return 0;
    const std::streamsize put = this->_image->put(this->_pos, s, n);
    this->_pos += put;
    return put;
  }

  imagebuf::int_type imagebuf::underflow()
  {
    char c = 0;
    if (!this->_image || this->_image->get(this->_pos, &c, 1) != 1) return traits_type::eof();
    return traits_type::to_int_type(c);
  }

  imagebuf::int_type imagebuf::uflow()
  {
    const int_type c = this->underflow();
    if (c != traits_type::eof()) this->_pos++;
    return c;
  }

  imagebuf::int_type imagebuf::overflow(int_type c)
  {
    if (traits_type::eq_int_type(c, traits_type::eof())) return traits_type::not_eof(c);
    const char byte = traits_type::to_char_type(c);
    return this->xsputn(&byte, 1) == 1 ? c : traits_type::eof();
  }

  imagebuf::int_type imagebuf::pbackfail(int_type c)
  {
    if (!this->_image || this->_pos <= 0) return traits_type::eof();
    char was = 0;
    if (this->_image->get(this->_pos - 1, &was, 1) != 1) return traits_type::eof();
    if (!traits_type::eq_int_type(c, traits_type::eof()) && !traits_type::eq(was, traits_type::to_char_type(c))) {
      const char byte = traits_type::to_char_type(c);
      if (!this->_writable || this->_image->put(this->_pos - 1, &byte, 1) != 1) return traits_type::eof();
    }
    this->_pos--;
    return traits_type::not_eof(c);
  }

  std::streamsize imagebuf::showmanyc()
  {
    if (!this->_image) return -1;
    return this->_image->size() - this->_pos;
  }

}
