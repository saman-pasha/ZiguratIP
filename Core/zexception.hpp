
#ifndef __ZIGURATEXCEPTION_HPP__
#define __ZIGURATEXCEPTION_HPP__

#include <string>
#include <exception>

namespace Zigurat 
{

  class ZiguratException : public std::exception
  {
  protected:
    int _code;
    std::string _message;

  public:
    ZiguratException() = delete;
    ZiguratException(int, std::string);
    virtual const char* what() const noexcept;
    virtual int code() const noexcept;
    virtual const std::string message() const noexcept;

    // The two as Parsi writes them, whose names are upper case by the time the
    // compiler has them: what a CATCH asks of its exception (doc/try.md). Not
    // virtual, so nothing compiled against this class is any different.
    int CODE() const { return this->code(); }
    std::string MESSAGE() const { return this->message(); }
  };

}

#endif // __ZIGURATEXCEPTION_HPP__
