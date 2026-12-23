
#ifndef __WHERECOMPILER_HPP__
#define __WHERECOMPILER_HPP__

#include "configuration.hpp"
#include "exprcompiler.hpp"
#include <sstream>
#include <string>
#include <list>
#include <vector>
#include <functional>

namespace Zigurat
{

  class Compiler;
  class Expression;

  class WhereCompiler
  {
  private:
    const Compiler& _compiler;
    const Expression& _from;
    const std::string _tab;
    const std::string _name;
    const std::string _type_name;
    const Configuration _catalog;
    const ExprCompiler _expr;
    void _rows(const Expression*, std::stringstream&, int, std::function<void (int)>&) const;
    void _terms(const Expression&, std::list<const Expression*>&) const;
    std::string _column(const Expression&) const;
    bool _of_row(const Expression&) const;
    std::string _bound(const Expression&) const;
    bool _serves(const Expression&, const std::string&, bool) const;
    const Expression* _term_for(const std::string&, const std::string&, bool, const std::list<const Expression*>&) const;
    bool _key_of(const Expression&, std::string&, std::vector<std::string>&, std::vector<std::string>&) const;
    std::string _cursor_name(const std::string&) const;

  public:
    WhereCompiler(const Compiler&, const Expression&);
    void compile(const Expression*, std::stringstream&, int, std::function<void (int)>) const;
  };

}

#endif // __WHERECOMPILER_HPP__
