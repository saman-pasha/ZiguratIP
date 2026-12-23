#include "filestream.hpp"
#include "mapbuf.hpp"
#include <cerrno>
#include <cstring>
#include <memory>
#include <streambuf>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>


namespace Zigurat
{

  namespace
  {

    // One buffer, either what was read ahead or what is still to be written, and
    // the offset in the file of its first byte.
    class placebuf : public std::streambuf
    {
    private:
      static constexpr std::size_t ROOM = 8192;

      char _bytes[ROOM];
      int _fd = -1;
      bool _in = false;
      bool _out = false;
      bool _append = false;
      off_t _at = 0;         // of _bytes[0]; of the next byte where the buffer is empty
      off_t _room = 0;       // blocks are there up to here (make_room)
      // errno of the first write or sync refused, for good; one with the file's it is beside
      std::shared_ptr<int> _refused = std::make_shared<int>(0);

      off_t where() const
      {
        if (this->pbase() != nullptr) return this->_at + (this->pptr() - this->pbase());
        if (this->eback() != nullptr) return this->_at + (this->gptr() - this->eback());
        return this->_at;
      }

      bool say_refused(int why)
      {
        if (*this->_refused == 0) *this->_refused = (why != 0) ? why : EIO;
        errno = *this->_refused;
        return false;
      }

      bool put_at(const char* s, std::size_t n, off_t at)
      {
        if (*this->_refused != 0) return this->say_refused(0);
        while (n > 0) {
          const ssize_t w = this->_append ? ::write(this->_fd, s, n) : ::pwrite(this->_fd, s, n, at);
          if (w < 0 && errno == EINTR) continue;
          if (w <= 0) return this->say_refused((w < 0) ? errno : EIO);
          s += w; at += w; n -= (std::size_t)w;
        }
        return true;
      }

      // the buffer empty and the position kept; what was to be written is in the
      // file, or is refused and gone
      bool settle()
      {
        const off_t now = this->where();
        bool ok = true;
        if (this->pbase() != nullptr) {
          const std::size_t n = (std::size_t)(this->pptr() - this->pbase());
          if (n > 0) ok = this->put_at(this->_bytes, n, this->_at);
          this->setp(nullptr, nullptr);
        }
        this->setg(nullptr, nullptr, nullptr);
        this->_at = now;
        return ok;
      }

    public:
      ~placebuf() override { this->close(); }

      bool is_open() const { return this->_fd > -1; }

      bool open(const std::string& name, std::ios_base::openmode mode)
      {
        this->close();
        const std::ios_base::openmode asked =
          mode & (std::ios_base::in | std::ios_base::out | std::ios_base::trunc | std::ios_base::app);
        int flags = 0;
        if (asked == std::ios_base::in) flags = O_RDONLY;
        else if (asked == (std::ios_base::in | std::ios_base::out)) flags = O_RDWR;
        else if (asked == (std::ios_base::in | std::ios_base::out | std::ios_base::trunc)) flags = O_RDWR | O_CREAT | O_TRUNC;
        else if (asked == std::ios_base::out || asked == (std::ios_base::out | std::ios_base::trunc)) flags = O_WRONLY | O_CREAT | O_TRUNC;
        else if (asked == std::ios_base::app || asked == (std::ios_base::out | std::ios_base::app)) flags = O_WRONLY | O_CREAT | O_APPEND;
        else if (asked == (std::ios_base::in | std::ios_base::app) ||
                 asked == (std::ios_base::in | std::ios_base::out | std::ios_base::app)) flags = O_RDWR | O_CREAT | O_APPEND;
        else return false;
        do this->_fd = ::open(name.c_str(), flags | O_CLOEXEC, 0666); while (this->_fd < 0 && errno == EINTR);
        if (this->_fd < 0) return false;
        this->_in = (flags & O_ACCMODE) != O_WRONLY;
        this->_out = (flags & O_ACCMODE) != O_RDONLY;
        this->_append = (flags & O_APPEND) != 0;
        this->_at = 0;
        this->_room = 0;
        this->_refused = std::make_shared<int>(0);
        if ((mode & std::ios_base::ate) && this->seekoff(0, std::ios_base::end, mode) == pos_type(off_type(-1))) {
          this->close();
          return false;
        }
        return true;
      }

      bool close()
      {
        if (this->_fd < 0) return false;
        const bool ok = this->settle();
        const bool shut = (::close(this->_fd) == 0);
        this->_fd = -1;
        return ok && shut;
      }

      bool sync_to_disk()
      {
        if (this->_fd < 0) return false;
        this->settle();
        // A SYNC REFUSED IS A REFUSAL FOR GOOD TOO: the kernel forgets which bytes
        // it could not write, and says yes to the next one, which are not there
        if (*this->_refused == 0 && ::fsync(this->_fd) != 0) return this->say_refused(errno);
        return *this->_refused == 0 || this->say_refused(0);
      }

      void beside(placebuf& other) { other._refused = this->_refused; }

      bool make_room(std::streamsize length)
      {
        if (this->_fd < 0 || !this->_out || length < 0) return false;
        if (*this->_refused != 0) return this->say_refused(0);
        if ((off_t)length <= this->_room) return true;
        this->settle();
        struct stat st;
        if (::fstat(this->_fd, &st) != 0) return false;
        if (this->_room < st.st_size) this->_room = st.st_size;
        if ((off_t)length <= this->_room) return true;
        if (!mapbuf::take_blocks(this->_fd, this->_room, length)) return false;
        this->_room = (off_t)length;
        return true;
      }

    protected:
      int_type underflow() override
      {
        if (this->_fd < 0 || !this->_in) return traits_type::eof();
        if (this->gptr() != nullptr && this->gptr() < this->egptr()) return traits_type::to_int_type(*this->gptr());
        this->settle();
        ssize_t got;
        do got = ::pread(this->_fd, this->_bytes, ROOM, this->_at); while (got < 0 && errno == EINTR);
        if (got <= 0) return traits_type::eof();
        this->setg(this->_bytes, this->_bytes, this->_bytes + got);
        return traits_type::to_int_type(*this->gptr());
      }

      int_type overflow(int_type c) override
      {
        if (this->_fd < 0 || !this->_out) return traits_type::eof();
        const bool ok = this->settle();
        if (!traits_type::eq_int_type(c, traits_type::eof())) {
          this->setp(this->_bytes, this->_bytes + ROOM);
          *this->pptr() = traits_type::to_char_type(c);
          this->pbump(1);
        }
        return ok ? traits_type::not_eof(c) : traits_type::eof();
      }

      std::streamsize xsputn(const char* s, std::streamsize n) override
      {
        if (this->_fd < 0 || !this->_out || n <= 0) return 0;
        if (this->pbase() != nullptr && n <= this->epptr() - this->pptr()) {
          std::memcpy(this->pptr(), s, (std::size_t)n);
          this->pbump((int)n);
          return n;
        }
        bool ok = this->settle();
        if ((std::size_t)n < ROOM) {
          this->setp(this->_bytes, this->_bytes + ROOM);
          std::memcpy(this->pptr(), s, (std::size_t)n);
          this->pbump((int)n);
        } else {
          ok = this->put_at(s, (std::size_t)n, this->_at) && ok;
          this->_at += (off_t)n;
        }
        return ok ? n : 0;
      }

      int sync() override
      {
        if (this->_fd < 0) return -1;
        this->settle();
        return (*this->_refused == 0) ? 0 : -1;
      }

      pos_type seekoff(off_type off, std::ios_base::seekdir dir, std::ios_base::openmode) override
      {
        if (this->_fd < 0) return pos_type(off_type(-1));
        if (off == 0 && dir == std::ios_base::cur) return pos_type(off_type(this->where()));
        this->settle();
        off_t base = 0;
        if (dir == std::ios_base::cur) base = this->_at;
        else if (dir == std::ios_base::end) {
          struct stat st;
          if (::fstat(this->_fd, &st) != 0) return pos_type(off_type(-1));
          base = st.st_size;
        }
        if (base + (off_t)off < 0) return pos_type(off_type(-1));
        this->_at = base + (off_t)off;
        return pos_type(off_type(this->_at));
      }

      pos_type seekpos(pos_type pos, std::ios_base::openmode which) override
      {
        return this->seekoff(off_type(pos), std::ios_base::beg, which);
      }
    };

    placebuf* file(std::basic_streambuf<char>* own) { return static_cast<placebuf*>(own); }

  }

  bool filestream::sync_to_disk()
  {
    placebuf* buffer = file(this->_own);
    return buffer != nullptr && buffer->sync_to_disk();
  }

  bool filestream::make_room(std::streamsize length)
  {
    placebuf* buffer = file(this->_own);
    return buffer != nullptr && buffer->make_room(length);
  }

  void filestream::beside(binarystream& other)
  {
    filestream* its = dynamic_cast<filestream*>(&other);
    if (its != nullptr && its->_own != nullptr && this->_own != nullptr) file(this->_own)->beside(*file(its->_own));
  }

  filestream::filestream()
    : hbostream(nullptr), _own(new placebuf())
  {
    this->rdbuf(this->_own);
  }

  filestream::filestream(std::basic_string<char> filename, std::ios_base::openmode mode)
    : filestream()
  {
    if (!file(this->_own)->open(filename, mode)) this->setstate(std::ios_base::failbit);
  }

  filestream& filestream::operator=(filestream&& other)
  {
    if (this == &other) return *this;
    delete this->_own;
    this->_own = other._own;
    other._own = nullptr;
    this->rdbuf(this->_own);
    other.rdbuf(nullptr);

    return *this;
  }

  // std::fstream::open sets failbit when the buffer cannot be opened; going
  // straight to the buffer skipped that, so good() kept reporting success on a
  // file that was never opened and callers checking it were none the wiser.
  void filestream::open(std::basic_string<char> filename, std::ios_base::openmode mode)
  {
    placebuf* buffer = file(this->_own);
    if (buffer == nullptr || !buffer->open(filename, mode)) this->setstate(std::ios_base::failbit);
    else this->clear();
  }

  bool filestream::is_open() const
  {
    placebuf* buffer = file(this->_own);
    return buffer != nullptr && buffer->is_open();
  }

  void filestream::close()
  {
    placebuf* buffer = file(this->_own);
    if (buffer == nullptr || !buffer->close()) this->setstate(std::ios_base::failbit);
  }

  void filestream::swap(filestream& other)
  {
    std::swap(this->_own, other._own);
    this->rdbuf(this->_own);
    other.rdbuf(other._own);
  }

  filestream::~filestream()
  {
    delete this->_own;
  }

}
