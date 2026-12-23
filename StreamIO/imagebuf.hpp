#ifndef __IMAGEBUF_HPP__
#define __IMAGEBUF_HPP__

#include "storebuf.hpp"
#include "storejournal.hpp"
#include <memory>

namespace Zigurat
{

  // A position in a store's image (storejournal.hpp): what a mapbuf is over the
  // file. One position, shared by reads and writes, as a filebuf has.
  class imagebuf : public storebuf
  {
  public:
    // over an image storejournal::attach gave, for WRITE or for reading alone
    imagebuf(const std::shared_ptr<storeimage>& image, bool write);
    virtual ~imagebuf();

    imagebuf(const imagebuf&) = delete;
    imagebuf& operator=(const imagebuf&) = delete;

    bool is_open() const override { return (bool)this->_image; }
    storebuf* close() override;
    bool sync_to_disk() override;
    bool make_room(std::streamsize length) override;
    bool keeps_order() const override { return true; }
    void keep() override;
    void stamp(std::streamoff at) override;

  protected:
    pos_type seekoff(off_type, std::ios_base::seekdir,
		     std::ios_base::openmode = std::ios_base::in | std::ios_base::out) override;
    pos_type seekpos(pos_type, std::ios_base::openmode = std::ios_base::in | std::ios_base::out) override;
    std::streamsize xsgetn(char*, std::streamsize) override;
    std::streamsize xsputn(const char*, std::streamsize) override;
    int_type underflow() override;
    int_type uflow() override;
    int_type overflow(int_type) override;
    int_type pbackfail(int_type) override;
    std::streamsize showmanyc() override;
    int sync() override { return 0; }

  private:
    std::shared_ptr<storeimage> _image;
    std::streamsize _pos;
    bool _writable;
  };

}

#endif // __IMAGEBUF_HPP__
