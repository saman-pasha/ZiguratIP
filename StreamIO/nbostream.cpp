#include "nbostream.hpp"
#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstring>


namespace Zigurat
{

  // Network byte order: most significant octet first, whatever this machine
  // prefers.
  //
  // Every method below used to be a straight copy of the object's own bytes --
  // byte for byte what hbostream does, so the two classes were the same class
  // under two names and "network byte order" was a label with nothing behind it.
  // Both ends of a ZiguratIP connection shared the assumption and therefore
  // agreed, which is why it went unnoticed until something else had to read the
  // wire: openssl took a two octet length of 00 02 for 512.
  //
  // The swap is on the whole object rather than through htons and friends so
  // that the floating point types and the ones whose width varies by platform
  // are handled by the same rule. A long double is reversed across its full
  // storage, padding included, which is consistent between two machines of the
  // same layout -- and that type was never portable across differing ones.
  namespace
  {
    bool host_is_big_endian()
    {
      const uint16_t probe = 0x0001;
      return *reinterpret_cast<const uint8_t*>(&probe) == 0x00;
    }

    template <typename T>
    T reorder(T object)
    {
      static const bool swapping = !host_is_big_endian();
      if (swapping) {
        uint8_t* octets = reinterpret_cast<uint8_t*>(&object);
        std::reverse(octets, octets + sizeof(T));
      }
      return object;
    }

    // AN 80-BIT NUMBER IS SWAPPED WHERE IT LIES (1.0.12). It is ten bytes in a
    // place of sixteen, and swapped they stand at the other end of it: returned
    // as a number, which goes through a register of ten, six of them were lost.
    // 1.1 came over as 1.09999, and the six were whatever the register had.
    struct octets_of_real
    {
      char octets[sizeof(long double)];
      octets_of_real() : octets() { }
      explicit octets_of_real(const long double& object) : octets()
      {
	std::memcpy(this->octets, &object, sizeof(long double) == 16 && LDBL_MANT_DIG == 64 ? 10 : sizeof(long double));
	this->swap();
      }
      void swap()
      {
	if (!host_is_big_endian()) std::reverse(this->octets, this->octets + sizeof(long double));
      }
      long double number()
      {
	long double object;
	this->swap();
	std::memcpy(&object, this->octets, sizeof(long double));
	return object;
      }
    };
  }

  // STD Types out
  int16_t nbostream::read_std_short()
  {
    int16_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(int16_t));
    return reorder(object);
  }

  uint16_t nbostream::read_std_ushort()
  {
    uint16_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(uint16_t));
    return reorder(object);
  }

  int32_t nbostream::read_std_int()
  {
    int32_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(int32_t));
    return reorder(object);
  }

  uint32_t nbostream::read_std_uint()
  {
    uint32_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(uint32_t));
    return reorder(object);
  }

  int64_t nbostream::read_std_long()
  {
    int64_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(int64_t));
    return reorder(object);
  }

  uint64_t nbostream::read_std_ulong()
  {
    uint64_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(uint64_t));
    return reorder(object);
  }

  float nbostream::read_std_float()
  {
    float object;
    this->read(reinterpret_cast<char*>(&object), sizeof(float));
    return reorder(object);
  }

  double nbostream::read_std_double()
  {
    double object;
    this->read(reinterpret_cast<char*>(&object), sizeof(double));
    return reorder(object);
  }

  long double nbostream::read_std_real()
  {
    octets_of_real real;
    this->read(real.octets, sizeof real.octets);
    return real.number();
  }

  size_t nbostream::read_std_size()
  {
    size_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(size_t));
    return reorder(object);
  }

  time_t nbostream::read_std_time()
  {
    time_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(time_t));
    return reorder(object);
  }

  clock_t nbostream::read_std_clock()
  {
    clock_t object;
    this->read(reinterpret_cast<char*>(&object), sizeof(clock_t));
    return reorder(object);
  }

  // STD Types load
  void nbostream::read_std_short(int16_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(int16_t));
    object = reorder(object);
  }

  void nbostream::read_std_ushort(uint16_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(uint16_t));
    object = reorder(object);
  }

  void nbostream::read_std_int(int32_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(int32_t));
    object = reorder(object);
  }

  void nbostream::read_std_uint(uint32_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(uint32_t));
    object = reorder(object);
  }

  void nbostream::read_std_long(int64_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(int64_t));
    object = reorder(object);
  }

  void nbostream::read_std_ulong(uint64_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(uint64_t));
    object = reorder(object);
  }

  void nbostream::read_std_float(float& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(float));
    object = reorder(object);
  }

  void nbostream::read_std_double(double& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(double));
    object = reorder(object);
  }

  void nbostream::read_std_real(long double& object)
  {
    octets_of_real real;
    this->read(real.octets, sizeof real.octets);
    object = real.number();
  }

  void nbostream::read_std_size(size_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(size_t));
    object = reorder(object);
  }

  void nbostream::read_std_time(time_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(time_t));
    object = reorder(object);
  }

  void nbostream::read_std_clock(clock_t& object)
  {
    this->read(reinterpret_cast<char*>(&object), sizeof(clock_t));
    object = reorder(object);
  }

  // STD Types in
  void nbostream::write_std_short(int16_t&& object)
  {
    const int16_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(int16_t));
  }

  void nbostream::write_std_ushort(uint16_t&& object)
  {
    const uint16_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(uint16_t));
  }

  void nbostream::write_std_int(int32_t&& object)
  {
    const int32_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(int32_t));
  }

  void nbostream::write_std_uint(uint32_t&& object)
  {
    const uint32_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(uint32_t));
  }

  void nbostream::write_std_long(int64_t&& object)
  {
    const int64_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(int64_t));
  }

  void nbostream::write_std_ulong(uint64_t&& object)
  {
    const uint64_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(uint64_t));
  }

  void nbostream::write_std_float(float&& object)
  {
    const float ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(float));
  }

  void nbostream::write_std_double(double&& object)
  {
    const double ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(double));
  }

  void nbostream::write_std_real(long double&& object)
  {
    const octets_of_real real(object);
    this->write(real.octets, sizeof real.octets);
  }

  void nbostream::write_std_size(size_t&& object)
  {
    const size_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(size_t));
  }

  void nbostream::write_std_time(time_t&& object)
  {
    const time_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(time_t));
  }

  void nbostream::write_std_clock(clock_t&& object)
  {
    const clock_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(clock_t));
  }

  // STD Types store
  void nbostream::write_std_short(const int16_t& object)
  {
    const int16_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(int16_t));
  }

  void nbostream::write_std_ushort(const uint16_t& object)
  {
    const uint16_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(uint16_t));
  }

  void nbostream::write_std_int(const int32_t& object)
  {
    const int32_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(int32_t));
  }

  void nbostream::write_std_uint(const uint32_t& object)
  {
    const uint32_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(uint32_t));
  }

  void nbostream::write_std_long(const int64_t& object)
  {
    const int64_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(int64_t));
  }

  void nbostream::write_std_ulong(const uint64_t& object)
  {
    const uint64_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(uint64_t));
  }

  void nbostream::write_std_float(const float& object)
  {
    const float ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(float));
  }

  void nbostream::write_std_double(const double& object)
  {
    const double ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(double));
  }

  void nbostream::write_std_real(const long double& object)
  {
    const octets_of_real real(object);
    this->write(real.octets, sizeof real.octets);
  }

  void nbostream::write_std_size(const size_t& object)
  {
    const size_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(size_t));
  }

  void nbostream::write_std_time(const time_t& object)
  {
    const time_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(time_t));
  }

  void nbostream::write_std_clock(const clock_t& object)
  {
    const clock_t ordered = reorder(object);
    this->write(reinterpret_cast<const char*>(&ordered), sizeof(clock_t));
  }

}
