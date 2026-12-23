
#ifndef __BINARYSTREAM_HPP__
#define __BINARYSTREAM_HPP__


#include <cstdint>
#include <iostream>

namespace Zigurat
{

  class binarystream : public std::basic_iostream<char>
  {
  public:
    using std::basic_iostream<char>::basic_iostream;
    using std::basic_iostream<char>::read;
    using std::basic_iostream<char>::write;
    using std::basic_iostream<char>::getline;

    // A SEEK STATES THE INTENT TO REPOSITION, so a stale failure must not
    // veto it. A read at end-of-file sets eofbit|failbit, and std::seekg
    // refuses while failbit stands -- after which every write down the
    // same stream is a silent no-op. That is how a store lost the hexmap
    // bytes of a freshly allocated page while its data page was written:
    // an unguarded read had touched end-of-file pages earlier, and the
    // allocation's hexmap extension never reached the file. Clearing here
    // covers every caller of both engines at one seam; a site that wants
    // to see a read failure checks good() before it seeks, which is what
    // the guarded readers already do.
    std::basic_istream<char>& seekg(std::streampos pos)
    { this->clear(); return std::basic_iostream<char>::seekg(pos); }
    std::basic_istream<char>& seekg(std::streamoff off, std::ios_base::seekdir dir)
    { this->clear(); return std::basic_iostream<char>::seekg(off, dir); }
    std::basic_ostream<char>& seekp(std::streampos pos)
    { this->clear(); return std::basic_iostream<char>::seekp(pos); }
    std::basic_ostream<char>& seekp(std::streamoff off, std::ios_base::seekdir dir)
    { this->clear(); return std::basic_iostream<char>::seekp(off, dir); }
    
    virtual std::streamsize length();
    virtual char_type at(std::streampos);
    virtual std::basic_istream<char_type>& read(std::ostream&, std::streamsize);
    virtual std::basic_istream<char_type>& read(char_type*, std::streampos, std::streamsize);
    virtual std::basic_istream<char_type>& read(std::ostream&, std::streampos, std::streamsize);
    virtual std::basic_istream<char_type>& getline(std::ostream&, char_type = '\n');
    virtual std::basic_istream<char_type>& getline(std::ostream&, int, char_type = '\n');
    virtual std::basic_istream<char_type>& getline(std::ostream&, std::streamsize, char_type = '\n');
    virtual std::streamsize read_exact(char_type*, std::streamsize);
    virtual std::streamsize read_exact(std::ostream&, std::streamsize);
    virtual std::basic_ostream<char_type>& write(std::istream&, std::streamsize);
    virtual std::basic_ostream<char_type>& write(const char_type*, std::streamsize, std::streampos);
    virtual std::basic_ostream<char_type>& write(std::istream&, std::streamsize, std::streampos);
    virtual std::basic_ostream<char_type>& fill_n(size_t, char_type);

    // Push what has been written the rest of the way, to the disk itself.
    //
    // flush() only empties this process's buffers into the operating system,
    // which is enough for another process to read but not enough to survive the
    // machine losing power: the kernel is free to hold it in cache for as long
    // as it likes, and to write it out in whatever order suits it. Copy on write
    // only recovers correctly if the new record reaches the platter before the
    // control block that adopts it, and that ordering is exactly what a cache is
    // entitled to ignore.
    //
    // False when there is nowhere to push to, which is every stream that is not
    // a file.
    virtual bool sync_to_disk();

    // STD Types out
    virtual bool read_std_bool();
    virtual char read_std_char();
    virtual int8_t read_std_byte();
    virtual uint8_t read_std_ubyte();
    virtual int16_t read_std_short() = 0;
    virtual uint16_t read_std_ushort() = 0;
    virtual int32_t read_std_int() = 0;
    virtual uint32_t read_std_uint() = 0;
    virtual int64_t read_std_long() = 0;
    virtual uint64_t read_std_ulong() = 0;
    virtual float read_std_float() = 0;
    virtual double read_std_double() = 0;
    virtual long double read_std_real() = 0;
    virtual size_t read_std_size() = 0;
    virtual time_t read_std_time() = 0;
    virtual clock_t read_std_clock() = 0;
    virtual std::string read_std_string();
    virtual std::string read_std_text();

    // STD Types load
    virtual void read_std_bool(bool&);
    virtual void read_std_char(char&);
    virtual void read_std_byte(int8_t&);
    virtual void read_std_ubyte(uint8_t&);
    virtual void read_std_short(int16_t&) = 0;
    virtual void read_std_ushort(uint16_t&) = 0;
    virtual void read_std_int(int32_t&) = 0;
    virtual void read_std_uint(uint32_t&) = 0;
    virtual void read_std_long(int64_t&) = 0;
    virtual void read_std_ulong(uint64_t&) = 0;
    virtual void read_std_float(float&) = 0;
    virtual void read_std_double(double&) = 0;
    virtual void read_std_real(long double&) = 0;
    virtual void read_std_size(size_t&) = 0;
    virtual void read_std_time(time_t&) = 0;
    virtual void read_std_clock(clock_t&) = 0;
    virtual void read_std_string(std::string&);
    virtual void read_std_text(std::string&);

    // STD Types rvalue reference
    virtual void write_std_bool(bool&&);
    virtual void write_std_char(char&&);
    virtual void write_std_byte(int8_t&&);
    virtual void write_std_ubyte(uint8_t&&);
    virtual void write_std_short(int16_t&&) = 0;
    virtual void write_std_ushort(uint16_t&&) = 0;
    virtual void write_std_int(int32_t&&) = 0;
    virtual void write_std_uint(uint32_t&&) = 0;
    virtual void write_std_long(int64_t&&) = 0;
    virtual void write_std_ulong(uint64_t&&) = 0;
    virtual void write_std_float(float&&) = 0;
    virtual void write_std_double(double&&) = 0;
    virtual void write_std_real(long double&&) = 0;
    virtual void write_std_size(size_t&&) = 0;
    virtual void write_std_time(time_t&&) = 0;
    virtual void write_std_clock(clock_t&&) = 0;
    virtual void write_std_string(std::string&&);
    virtual void write_std_text(std::string&&);

    // STD Types lvalue reference
    virtual void write_std_bool(const bool&);
    virtual void write_std_char(const char&);
    virtual void write_std_byte(const int8_t&);
    virtual void write_std_ubyte(const uint8_t&);
    virtual void write_std_short(const int16_t&) = 0;
    virtual void write_std_ushort(const uint16_t&) = 0;
    virtual void write_std_int(const int32_t&) = 0;
    virtual void write_std_uint(const uint32_t&) = 0;
    virtual void write_std_long(const int64_t&) = 0;
    virtual void write_std_ulong(const uint64_t&) = 0;
    virtual void write_std_float(const float&) = 0;
    virtual void write_std_double(const double&) = 0;
    virtual void write_std_real(const long double&) = 0;
    virtual void write_std_size(const size_t&) = 0;
    virtual void write_std_time(const time_t&) = 0;
    virtual void write_std_clock(const clock_t&) = 0;
    virtual void write_std_string(const std::string&);
    virtual void write_std_text(const std::string&);

    // Room for writes up to LENGTH, made before they are written: true when
    // nothing written up to there can fail for want of room (1.0.3). Every
    // stream but a mapping's has it (a file grows as it is written); a
    // mapping widens itself to LENGTH and changes nothing in its file, so a
    // refusal leaves the stream exactly as it was. The engine asks it of
    // both its files before it writes a fresh page (mvccs-lib.cicili,
    // allocate_new_page). Declared after every virtual that was here before
    // it, and what follows after it: none that a compiled object calls by its
    // place has moved.
    virtual bool make_room(std::streamsize);

    // WHETHER THE DISK KEEPS THE ORDER THINGS ARE WRITTEN IN (1.1.0), sync or no
    // sync: a store with a journal is after a stop as it was at one moment, all of
    // it. What a sync is wanted for there is a promise -- a commit -- and never to
    // have one write follow another.
    virtual bool keeps_order() const;

    // what is written now is wanted after a clean close, though nobody commits:
    // a store that promised nothing is let go without a sync
    virtual void keep();

    // the 16 bytes at AT of this file are of the last commit there was, and of no
    // earlier one: what a journal knows its store's files by (1.2.1)
    virtual void stamp(std::streamoff at);

    // THIS AND OTHER ARE ONE STORE'S: where a write to either is refused for good,
    // neither is written any more, so that the two are left as a process that was
    // killed at that write leaves them (1.2.1)
    virtual void beside(binarystream& other);

    template <typename F> static int64_t pack_size(const F&);
    template <typename F, typename... Rs> static int64_t pack_size(const F&, const Rs&...);

    template <typename F> void pack(const F&);
    template <typename F, typename... Rs> void pack(const F&, const Rs&...);

    template <typename F> void unpack(F&);
    template <typename F, typename... Rs> void unpack(F&, Rs&...);
  };

  template <typename F> 
  int64_t binarystream::pack_size(const F& first)
  {
    return first.pack_size();
  }

  template <typename F, typename... Rs> 
  int64_t binarystream::pack_size(const F& first, const Rs&... rest)
  {
    return first.pack_size() + binarystream::pack_size(rest...);
  }

  template <typename F> 
  void binarystream::pack(const F& first)
  {
    *this << first;
  }

  template <typename F, typename... Rs> 
  void binarystream::pack(const F& first, const Rs&... rest)
  {
    *this << first;
    this->pack(rest...);
  }

  template <typename F> 
  void binarystream::unpack(F& first)
  {
    *this >> first;
  }

  template <typename F, typename... Rs> 
  void binarystream::unpack(F& first, Rs&... rest)
  {
    *this >> first;
    this->unpack(rest...);
  }

}

#endif // __BINARYSTREAM_HPP__
