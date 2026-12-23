#include "wherecompiler.hpp"
#include "expression.hpp"
#include "compiler.hpp"
#include <iostream>


namespace Zigurat
{

  WhereCompiler::WhereCompiler(const Compiler& compiler, const Expression& from)
    : _compiler(compiler), 
      _from(from), 
      _name((from.args.size() > 1) ? compiler._name(from.args[1]) : compiler._name(from.args[0])),
      _type_name(compiler._type_name(from.args[0])),
      _catalog(compiler._catalog_path + compiler._include_name(from.args[0]) + ".conf"),
      _expr(compiler, {from})
  {

  }

  // HOW A WHERE BECOMES A WALK (1.0.12).
  //
  // It is taken apart at its ANDs, and the FIRST of the terms chooses: if it
  // binds the first column of a key, that key is walked, and if not the table
  // is. The other terms bind the key's other columns, whichever of them does and
  // in whatever order they were written. A level nobody binds is walked whole.
  //
  // WHAT A CURSOR HANDS OUT IS NEVER THE ANSWER. The innermost lambda asks the
  // whole WHERE of every row, so a walk may hand out more than the terms said --
  // a string's key is a hash, two of which may be one -- but never less, and
  // never one row twice. So there is one walk, whatever the WHERE: an OR is a
  // term like any other that no key serves. Through 1.0.11 an OR below a
  // composite's first column opened a cursor for each of its sides, and a row
  // both sides held came twice, to a SUM and to an UPDATE's body alike. And the
  // terms were paired with the key's columns by their place in the WHERE: one
  // that named no column of the key used a level up, and one too many of them
  // ended the compiler with a SIGSEGV.
  void WhereCompiler::compile(const Expression* where, std::stringstream& code, int lvl, std::function<void (int)> content) const
  {
    const Expression* filter = where ? &where->args[0] : nullptr;
    std::list<const Expression*> terms;
    if (filter) this->_terms(*filter, terms);

    std::string index_name;
    std::vector<std::string> columns, types;
    if (terms.empty() || !this->_key_of(*terms.front(), index_name, columns, types)) {
      std::string tab(lvl, '\t');
      code << tab << "Globals::memory()->cursor<" << this->_type_name << ">" << std::endl;
      code << tab << "(";
      this->_rows(filter, code, lvl, content);
      return;
    }

    // from the outermost column in, each lambda open until the rows are written
    const size_t last = columns.size() - 1;
    for (size_t i = 0; i <= last; i++) {
      const std::string tab(lvl + i, '\t');
      const Expression* term = i ? this->_term_for(columns[i], types[i], i == last, terms) : terms.front();
      code << tab << (i ? "_btreeindex_" : this->_type_name + "::" + index_name) << '.'
	   << (term ? this->_cursor_name(term->token.value) : "cursor") << std::endl;
      code << tab << "(";
      if (term) {
	this->_expr.compile(term->args[1], code);
	code << ", ";
      }
      if (i == last) {
	this->_rows(filter, code, lvl + i, content);
      } else {
	code << "[&] (Zigurat::BTreeIndex<" << this->_type_name;
	for (size_t k = i + 1; k <= last; k++)
	  code << ", " << types[k];
	code << ">& _btreeindex_) -> bool {" << std::endl;
      }
    }
    for (size_t i = last; i > 0; i--) {
      const std::string tab(lvl + i - 1, '\t');
      code << tab << this->_compiler.TAB1 << "return true;" << std::endl;
      code << tab << "});" << std::endl;
    }
  }

  // the rest of a cursor's call: the lambda that asks FILTER of each row
  void WhereCompiler::_rows(const Expression* filter, std::stringstream& code, int lvl, std::function<void (int)>& content) const
  {
    const std::string tab(lvl, '\t');
    code << "[&] (" << this->_type_name << "& " << this->_name << ") -> bool {" << std::endl;
    if (filter) {
      code << tab << this->_compiler.TAB1 << "if (";
      this->_expr.compile(*filter, code);
      code << ") {" << std::endl;
      content(lvl + 2);
      code << tab << this->_compiler.TAB1 << "}" << std::endl;
    } else {
      content(lvl + 1);
    }
    code << tab << this->_compiler.TAB1 << "return true;" << std::endl;
    code << tab << "});" << std::endl;
  }

  // what EXPR says at its ANDs, in the order it was written
  void WhereCompiler::_terms(const Expression& expr, std::list<const Expression*>& terms) const
  {
    if (expr.token.type == TokenType::OP && expr.token.value == "AND" && expr.args.size() == 2) {
      this->_terms(expr.args[0], terms);
      this->_terms(expr.args[1], terms);
    } else {
      terms.push_back(&expr);
    }
  }

  // the column of this table that OBJ names, or nothing. What has a name before
  // it is the row's only if that is the row's name: `limit.id' is a member of a
  // variable, though the table has an ID
  std::string WhereCompiler::_column(const Expression& obj) const
  {
    if (obj.token.value != "$obj" || obj.args.empty()) return "";
    const Expression& what = obj.args[0];
    std::string name;
    if (what.token.type == TokenType::NAME && what.args.empty()) {
      name = what.token.value;
    } else if (what.token.type == TokenType::OP && what.token.value == "." && what.args.size() == 2 &&
	       what.args[0].token.value == this->_name && what.args[1].args.empty()) {
      name = what.args[1].token.value;
    }
    std::list<const Option*> opts;
    return (!name.empty() && name[0] != '@' && this->_catalog.extract("/$TABLE/COLUMNS/COLUMN/NAME:" + name, opts)) ? name : "";
  }

  // whether EXPR reads the row: a bound is worked out before there is one
  bool WhereCompiler::_of_row(const Expression& expr) const
  {
    if (!this->_column(expr).empty()) return true;
    for (const Expression& arg : expr.args)
      if (this->_of_row(arg)) return true;
    return false;
  }

  // the column TERM compares with a value of its own, or nothing. BETWEEN has
  // two bounds and LIKE none, and both read every row: written out as two
  // comparisons, a range's first one has the index
  std::string WhereCompiler::_bound(const Expression& term) const
  {
    if (term.token.type != TokenType::OP || term.args.size() != 2 || this->_cursor_name(term.token.value) == "cursor") return "";
    const std::string column = this->_column(term.args[0]);
    return (column.empty() || this->_of_row(term.args[1])) ? "" : column;
  }

  // WHETHER A LEVEL OF A KEY CAN BE WALKED BY TERM. An equality always. A range
  // at the innermost level alone, which is the one that hands out rows; and not
  // where the column's key is a hash, whose tree is in the hashes' order. The
  // floating family is not hashed: its fold keeps the order.
  bool WhereCompiler::_serves(const Expression& term, const std::string& type, bool innermost) const
  {
    if (this->_cursor_name(term.token.value) == "cursor_equal") return true;
    return innermost && type.find("STRING") == std::string::npos && type.find("TEXT") == std::string::npos &&
      type.find("VECTOR") == std::string::npos;
  }

  // the term to walk COLUMN by: an equality before a range, the first of each
  const Expression* WhereCompiler::_term_for(const std::string& column, const std::string& type, bool innermost,
					     const std::list<const Expression*>& terms) const
  {
    const Expression* range = nullptr;
    for (const Expression* term : terms) {
      if (this->_bound(*term) != column || !this->_serves(*term, type, innermost)) continue;
      if (this->_cursor_name(term->token.value) == "cursor_equal") return term;
      if (!range) range = term;
    }
    return range;
  }

  // the first key that begins with the column TERM binds, and can be walked by it
  bool WhereCompiler::_key_of(const Expression& term, std::string& index_name, std::vector<std::string>& columns,
			      std::vector<std::string>& types) const
  {
    const std::string column = this->_bound(term);
    std::list<const Option*> keys;
    if (column.empty() || !this->_catalog.extract("/TABLE/KEYS/$KEY/COLUMNS/COLUMN:" + column, keys)) return false;
    for (const Option* key : keys) {
      std::list<std::string> its_columns, its_types;
      if (!this->_catalog.list(*key, "/COLUMNS/COLUMN", its_columns) || !this->_catalog.list(*key, "/TYPES/TYPE", its_types)) continue;
      if (its_columns.front() != column || its_columns.size() != its_types.size()) continue;
      if (!this->_serves(term, its_types.front(), its_columns.size() == 1)) continue;
      this->_catalog.get(*key, "/NAME", index_name);
      columns.assign(its_columns.begin(), its_columns.end());
      types.assign(its_types.begin(), its_types.end());
      return true;
    }
    return false;
  }

  std::string WhereCompiler::_cursor_name(const std::string& opr) const
  {
    if (opr == "=" || opr == "==" || opr == "IS")
      return "cursor_equal";
    else if (opr == "<>")
      return "cursor_not_equal";
    else if (opr == "<")
      return "cursor_less_than";
    else if (opr == "<=")
      return "cursor_less_than_equal";
    else if (opr == ">")
      return "cursor_greater_than";
    else if (opr == ">=")
      return "cursor_greater_than_equal";
    return "cursor";
  }

}
