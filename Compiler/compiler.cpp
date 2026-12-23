#include "compiler.hpp"
#include "compileexception.hpp"
#include "utility.hpp"
#include "libraryloader.hpp"
#include <fstream>
#include <sstream>
#include <set>


namespace Zigurat
{

  std::string Compiler::TAB1(1, '\t');
  std::string Compiler::TAB2(2, '\t');
  std::string Compiler::TAB3(3, '\t');
  std::string Compiler::TAB4(4, '\t');
  std::string Compiler::TAB5(5, '\t');

  Compiler::Compiler()
    : _expr(*this, { })
  {
    std::stringstream ss_endl;
    ss_endl << std::endl;
    this->ENDL = ss_endl.str();
    this->ENDL_LENGTH = ss_endl.tellp();
  }
  
  // The generated paths are built as directory + name, so the separator has to
  // be part of the directory. Every caller passes them without one.
  static std::string with_separator(const std::string& path)
  {
    if (path.empty()) return path;
    if (path[path.size() - 1] == '/') return path;
#if defined(_WIN32) || defined(_WIN64)
    if (path[path.size() - 1] == '\\') return path;
#endif
    return path + "/";
  }

  Compiler::Compiler(std::string cpp, std::string cpp_flags, std::string ld_flags,
		     std::string catalog_path, std::string include_path, std::string obj_path, 
		     std::string lib_path, std::string tmp_path, std::string ld_path, bool trace_mode)
    : _expr(*this, { }), _cpp(cpp), _cpp_flags(cpp_flags), _ld_flags(ld_flags),
      _catalog_path(with_separator(catalog_path)), _include_path(with_separator(include_path)),
      _obj_path(with_separator(obj_path)), _lib_path(with_separator(lib_path)),
      _tmp_path(with_separator(tmp_path)), _ld_path(with_separator(ld_path)),
      _trace_mode(trace_mode)
  {
    std::stringstream ss_endl;
    ss_endl << std::endl;
    this->ENDL = ss_endl.str();
    this->ENDL_LENGTH = ss_endl.tellp();
  }

  void Compiler::configure(std::string cpp, std::string cpp_flags, std::string ld_flags,
			   std::string catalog_path, std::string include_path, std::string obj_path, 
			   std::string lib_path, std::string tmp_path, std::string ld_path, bool trace_mode)
  {
    this->_cpp = cpp;
    this->_cpp_flags = cpp_flags;
    this->_ld_flags = ld_flags;
    this->_catalog_path = with_separator(catalog_path);
    this->_include_path = with_separator(include_path);
    this->_obj_path = with_separator(obj_path);
    this->_lib_path = with_separator(lib_path);
    this->_tmp_path = with_separator(tmp_path);
    this->_ld_path = with_separator(ld_path);
    this->_trace_mode = trace_mode;
  }

  void Compiler::compile(const Expression& ast)
  {
    this->_includes.clear();
    this->_links.clear();
    this->_compiles.clear();
    if (ast.token.value != "SUITE") {
      throw CompileException("wrong parse", ast);
    }

    // A suite holds declarations -- TABLE, PROCEDURE, CLASS, PAGE, TYPE, ENUM,
    // SEQUENCE -- and nothing else. Source that begins with anything else parses
    // to an empty suite rather than an error, and used to compile to silence:
    // Connector::compile("ECHO 'hello';") reported success and did nothing.
    if (ast.args.empty()) {
      throw CompileException("nothing to compile: a suite holds declarations, "
			     "and statements belong in a procedure or a page", ast);
    }

    this->_suite(ast);
  }

  void Compiler::permission(Compiler::permit_t permit)
  {
    this->_permit = permit;
  }

  // Reading a required object's own answer, rather than working it out again,
  // is what makes this stop at the first named object: a page that requires a
  // page that requires a table sees the table, and a page that requires a
  // procedure sees the procedure and not what the procedure touches.
  std::vector<std::string> Compiler::_reachable(std::list<std::string>& requires, const Expression& expr)
  {
    std::set<std::string> reached;
    for (std::string& lib : requires) {
#if defined(_WIN32) || defined(_WIN64)
      auto ldhandle = LibraryLoader::handle("\"" + this->_ld_path + lib + ".dll\"");
#else
      auto ldhandle = LibraryLoader::handle(this->_ld_path + "lib" + lib + ".so");
#endif
      try {
	auto symobjects = (Compiler::links_t)LibraryLoader::symbol(ldhandle, "objects");
	for (const std::string& object : symobjects())
	  reached.insert(object);
      } catch (const std::exception&) {
	LibraryLoader::close(ldhandle);
	throw CompileException("'" + lib + "' was compiled before permissions existed; recompile it", expr);
      }
      LibraryLoader::close(ldhandle);
    }

    return std::vector<std::string>(reached.begin(), reached.end());
  }

  void Compiler::_cicili_file(const std::string& name, const std::string& content)
  {
    std::ofstream cicili_file(this->_ld_path + name + ".cicili", std::ios::trunc);
    cicili_file << content;
    cicili_file.flush();
  }

  void Compiler::_build(std::string name, std::list<std::string>& requires,
			std::stringstream& head, std::stringstream& impl, std::stringstream& conf, const Expression& expr,
			const std::string& type_name, bool named)
  {
    // The named objects this declaration's REQUIRES reach. Declaring something
    // takes permission for all of them, plus for the declaration itself when it
    // is a name a certificate can carry.
    const std::vector<std::string> required = this->_reachable(requires, expr);

    if (this->_permit) {
      if (named) this->_permit(type_name);
      for (const std::string& object : required) this->_permit(object);
    }

    // A named object answers for itself: whoever holds permission for it is
    // entitled to whatever it does. A page cannot be named in a permission, so
    // it answers with what it requires instead.
    const std::vector<std::string> reachable = (named)
      ? std::vector<std::string>{ type_name } : required;

    std::string head_file_path = this->_ld_path + name + ".hpp";
    std::string impl_file_path = this->_tmp_path + name + ".cpp";
    std::string conf_file_path = this->_catalog_path + name + ".conf";
    std::string obj_file_path = this->_obj_path + name + ".o";
    std::string out_file_path = this->_tmp_path + name + ".out";

#if defined(_WIN32) || defined(_WIN64)
    std::string ld_file_path = "\"" + this->_ld_path + name + ".dll\"";
#else
    std::string ld_file_path = this->_ld_path + "lib" + name + ".so";
#endif

    std::ofstream head_file(head_file_path, std::ios::trunc);
    std::ofstream impl_file(impl_file_path, std::ios::trunc);
    std::ofstream conf_file(conf_file_path, std::ios::trunc);

    for (std::string& header : this->_includes) {
      head_file << "#include " << header.substr(11, header.size() - 21) << std::endl;
    }

    head_file << head.str();
    impl_file << impl.str();
    conf_file << conf.str();
    
    head_file.flush();
    impl_file.flush();
    conf_file.flush();

    head_file << "extern \"C\" std::vector<std::string> links();" << std::endl;
    impl_file << "extern \"C\" std::vector<std::string> links() { return {";

    std::set<std::string> libs_pack;
    std::stringstream libs_pack_code;
    for (std::string& lib : this->_libs) {
      libs_pack.insert("-l" + lib);
    }
    
    bool has_link = false;
    for (std::string& lib : this->_links) {
      libs_pack.insert(lib.substr(11, lib.size() - 21));
      impl_file << "\"" << lib.substr(11, lib.size() - 21) << "\", ";
      has_link = true;
    }

    for (std::string& lib : requires) {
#if defined(_WIN32) || defined(_WIN64)
      auto ldhandle = LibraryLoader::handle("\"" + this->_ld_path + lib + ".dll\"");
#else
      auto ldhandle = LibraryLoader::handle(this->_ld_path + "lib" + lib + ".so");
#endif
      auto symlinks = (Compiler::links_t)LibraryLoader::symbol(ldhandle, "links");
      std::vector<std::string> lib_links = symlinks();
      impl_file << "\"-l" << lib << "\", ";
      for (std::string& lib_link : lib_links) {
	libs_pack.insert(lib_link);
        impl_file << "\"" << lib_link << "\", ";
      }
      libs_pack.insert("-l" + lib);

      LibraryLoader::close(ldhandle);
      has_link = true;
    }

    for (const std::string& lib : libs_pack) {
      libs_pack_code << lib << " ";
    }

    if (has_link)
      impl_file.seekp(-2, std::ios::cur);
    impl_file << "}; }" << std::endl;

    // What a caller has to be allowed before this may run. The server reads it
    // off the loaded library rather than working it out from the catalogue, so
    // the answer travels with the code it describes and cannot drift from it.
    head_file << "extern \"C\" std::vector<std::string> objects();" << std::endl;
    impl_file << "extern \"C\" std::vector<std::string> objects() { return {";
    for (size_t i = 0; i < reachable.size(); i++)
      impl_file << ((i > 0) ? ", " : "") << "\"" << reachable[i] << "\"";
    impl_file << "}; }" << std::endl;

    head_file.close();
    impl_file.close();
    conf_file.close();

    if (this->_trace_mode) {
      std::cout << head.str() << std::endl;
      std::cout << impl.str() << std::endl;
    }

    // The object's own COMPILE flags go after the configured ones, so an object
    // asking for -std=c++17 gets it whatever the server's default is: the last
    // -std on a g++ or clang++ line wins.
    //
    // substr(11, size - 21) for the same reason the two loops above use it: a
    // Parsi string is tokenized as a C++ RAW STRING, R"ZIP0ML0S0(…)ZIP0ML0S0",
    // and the clause handler strips only the outer R and quote. What is left
    // here is "ZIP0ML0S0( … )ZIP0ML0S0 -- 11 leading characters and 10 trailing
    // ones. Skipping this put the delimiter into the compile line, where the
    // shell answered `Syntax error: Unterminated quoted string'.
    std::string object_flags;
    for (const std::string& flag : this->_compiles)
      object_flags += " " + flag.substr(11, flag.size() - 21);

    std::string cpp_compile_cmd = this->_cpp + " " + this->_cpp_flags + object_flags
      + " -I" + this->_ld_path
      + " -I" + this->_include_path + " -c " + impl_file_path + " -o " + obj_file_path;
    std::string echo_compile_cmd = "echo \"" + cpp_compile_cmd + "\" > " + out_file_path + ENDL;
    system(echo_compile_cmd.c_str());
    cpp_compile_cmd += " >> " + out_file_path + " 2>&1";

    // -L is where the linker looks; it says nothing about where the loader will
    // look later. A Mach-O object records each dependency by the path it was
    // linked from, so on macOS an object that requires another finds it with
    // nothing further asked. An ELF object records only the file name, and the
    // loader then searches its own paths, which do not include ld_path -- so a
    // procedure that REQUIRES a table opened with "lib_DEMO::AUTHORS_.so:
    // cannot open shared object file", having linked against that very file a
    // moment earlier. Record the two directories in the object itself rather
    // than requiring whoever starts the server to have exported them.
    std::string rpath_flags;
#if !defined(_WIN32) && !defined(_WIN64)
    rpath_flags = " -Wl,-rpath," + this->_lib_path + " -Wl,-rpath," + this->_ld_path;
#endif

    std::string cpp_build_cmd = this->_cpp + " " + this->_ld_flags + " -L" + this->_lib_path + " -L" + this->_ld_path
      + rpath_flags
      + " -o " + ld_file_path + " " + obj_file_path + " " + libs_pack_code.str();
    std::string echo_build_cmd = "echo \"" + cpp_build_cmd + "\" >> " + out_file_path + ENDL;
    system(echo_build_cmd.c_str());
    cpp_build_cmd += " >> " + out_file_path + " 2>&1";

    if (this->_trace_mode) {
      std::cout << cpp_compile_cmd << std::endl;
    }

    int cpp_compile_err = system(cpp_compile_cmd.c_str());

    if (cpp_compile_err > 0) {
      std::ifstream out_file(out_file_path);
      std::stringstream out_ss;
      out_ss << out_file.rdbuf();
      std::string error_str = out_ss.str();
      throw CompileException(Utility::split(error_str.substr(error_str.find("error:")), '\n')[0], expr);
    }
    
    if (this->_trace_mode) {
      std::cout << cpp_build_cmd << std::endl;
    }

    int cpp_build_err = system(cpp_build_cmd.c_str());

    if (cpp_build_err > 0) {
      std::ifstream out_file(out_file_path);
      std::stringstream out_ss;
      out_ss << out_file.rdbuf();
      std::string error_str = out_ss.str();
      throw CompileException(Utility::split(error_str.substr(error_str.find("error:")), '\n')[0], expr);
    }
  }

  void Compiler::_clause(const Expression& ast, std::stringstream& code, int lvl)
  {
    if (ast.token.value == "ECHO") {
      this->_echo(ast, code, lvl);
    } else if (ast.token.value == "DECLARE") {
      this->_declare(ast, code, lvl, false, false, "");
    } else if (ast.token.value == "SET") {
      this->_set(ast, code, lvl);
    } else if (ast.token.value == "CALL") {
      this->_call(ast, code, lvl);
    } else if (ast.token.value == "RETURN") {
      this->_return(ast, code, lvl);
    } else if (ast.token.value == "IF") {
      this->_if(ast, code, lvl);
    } else if (ast.token.value == "DO") {
      this->_do(ast, code, lvl);
    } else if (ast.token.value == "WHILE") {
      this->_while(ast, code, lvl);
    } else if (ast.token.value == "CONTINUE") {
      this->_continue(ast, code, lvl);
    } else if (ast.token.value == "BREAK") {
      this->_break(ast, code, lvl);
    } else if (ast.token.value == "TRANSACTION") {
      this->_transaction(ast, code, lvl);
    } else if (ast.token.value == "TRY") {
      this->_try(ast, code, lvl);
    } else if (ast.token.value == "THROW") {
      this->_throw(ast, code, lvl);
    } else if (ast.token.value == "INSERT") {
      this->_insert(ast, code, lvl);
    } else if (ast.token.value == "SELECT") {
      this->_select(ast, code, lvl);
    } else if (ast.token.value == "UPDATE") {
      this->_update(ast, code, lvl);
    } else if (ast.token.value == "DELETE") {
      this->_delete(ast, code, lvl);
    } else if (ast.token.value == "TRUNCATE") {
      this->_truncate(ast, code, lvl);
    } else {
      throw CompileException("unknown clause", ast);
    }
  }
	
  void Compiler::_suite(const Expression& ast)
  {
    for (const Expression& suite : ast.args) {
      if (suite.token.value == "INCLUDE") {
	this->_include(suite);
      } else if (suite.token.value == "LINK") {
	this->_link(suite);
      } else if (suite.token.value == "COMPILE") {
	this->_compile_flag(suite);
      } else if (suite.token.value == "TABLE") {
	this->_table(suite);
      } else if (suite.token.value == "PROCEDURE") {
	this->_procedure(suite);
      } else if (suite.token.value == "CLASS") {
	this->_class(suite, false);
      } else if (suite.token.value == "PAGE") {
	this->_class(suite, true);
      } else if (suite.token.value == "TYPE") {
	this->_type(suite);
      } else if (suite.token.value == "ENUM") {
	this->_enum(suite);
      } else if (suite.token.value == "SEQUENCE") {
	this->_sequence(suite);
      } else {
	throw CompileException("wrong suite", suite);
      }
    }
  }

  std::string Compiler::_name(const Expression& ast) const
  {
    const Expression* expr = &ast;
    std::string name = expr->token.value;
    while (!expr->args.empty() && expr->args[0].token.value != "$tmpl") {
      expr = &(expr->args[0]);
    }
    return expr->token.value;
  } 

  std::string Compiler::_domain(const Expression& ast) const
  {
    const Expression* expr = &ast;
    std::string domain;
    while (!expr->args.empty()) {
      domain += expr->token.value + "::";
      expr = &(expr->args[0]);
    }
    if (!domain.empty())
      return domain.substr(0, domain.size() - 2);
    return domain;
  }

  std::string Compiler::_full_name(const Expression& ast) const
  {
    const Expression* expr = &ast;
    std::string name = expr->token.value;
    while (!expr->args.empty()) {
      expr = &(expr->args[0]);
      name = name + "_" + expr->token.value;
    }
    return name;
  } 

  std::string Compiler::_type_name(const Expression& ast) const
  {
    const Expression* expr = &ast;
    std::string name = expr->token.value;
    while (!expr->args.empty()) {
      if (expr->args[0].token.value == "$tmpl") {
	name = name + "< ";
	for (const Expression& ch_expr : expr->args[0].args) {
	  name = name + this->_type_name(ch_expr) + ", ";
	}
	name = name.substr(0, name.size() - 2) + " >";
	if (expr->args.size() > 1) {
	  expr = &(expr->args[1]);
	} else {
	  return name;
	}
      } else {
	expr = &(expr->args[0]);
      }
      name = name + "::" + expr->token.value;
    }
    return name;
  } 

  // Derived from the include name so that a domain separator stays
  // distinguishable from an underscore in the name. Joining both with "_" gave
  // demo::books and demo_books the same guard, and whichever header came second
  // was then skipped in silence -- taking its includes with it.
  std::string Compiler::_guard_name(const Expression& ast) const
  {
    std::string name = this->_include_name(ast);
    for (size_t i = 0; i < name.size(); i++)
      if (name[i] == ':') name[i] = '_';
    return name + "HPP_";
  }
	
  std::string Compiler::_include_name(const Expression& ast) const
  {
    const Expression* expr = &ast;
    std::string name = "_" + expr->token.value;
    while (!expr->args.empty() && expr->args[0].token.value != "$tmpl") {
      expr = &(expr->args[0]);
      name = name + "::" + expr->token.value;
    }
    return name + "_";
  }
	
  void Compiler::_open_namespace(const Expression& ast, std::stringstream& code)
  {
    if (ast.args.empty() || ast.args[0].token.value == "$tmpl") {
      //      code << "namespace { " << std::endl;
    } else {
      const Expression* expr = &ast;
      while (!expr->args.empty() && expr->args[0].token.value != "$tmpl") {
	code << "namespace " << expr->token.value << " { ";
	expr = &(expr->args[0]);
      }
      code << std::endl;
    }
  }

  void Compiler::_close_namespace(const Expression& ast, std::stringstream& code)
  {
    if (ast.args.empty() || ast.args[0].token.value == "$tmpl") {
      //      code << "} " << std::endl;
    } else {
      const Expression* expr = &ast;
      while (!expr->args.empty() && expr->args[0].token.value != "$tmpl") {
	code << "} ";
	expr = &(expr->args[0]);
      }
      code << std::endl;
    }
  }

  // ECHO escapes what it is given, unless the page wrote it as a literal.
  //
  // Nothing escaped anything before this, and the shipped example of how to
  // write a page -- demo/03-pages.parsi -- puts database columns straight into
  // HTML. So anything a visitor could get into a table came back out as markup,
  // and the pattern was the one anybody following the tutorial would copy.
  //
  // Escaping everything is not an option: a page is mostly markup, and it is
  // written as literals in the source. But that is the distinction worth
  // drawing, and it happens to be exactly the right one -- a literal is markup
  // the author typed, and everything else is a value from somewhere else. So
  // literals go out as they are and values are escaped, and a page that was
  // already correct is unchanged while one that was not is fixed without its
  // author doing anything.
  //
  // A page that really does have markup in a variable says so with
  // Utility::raw, which is the only way past this.
  void Compiler::_echo(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    for (const Expression& expr : ast.args) {

      if (expr.token.type == TokenType::STR) {
	code << tab << "*Globals::echo_stream() << ";
	this->_expr.compile(expr, code);
	code << ';' << std::endl;
      } else {
	code << tab << "Zigurat::Utility::echo_escaped(*Globals::echo_stream(), ";
	this->_expr.compile(expr, code);
	code << ");" << std::endl;
      }
    }
  }

  void Compiler::_declare(const Expression& ast, std::stringstream& code, int lvl, bool in_head, bool in_impl, std::string class_name)
  {
    std::string tab(lvl, '\t');
    for (const Expression& expr : ast.args) {
      size_t offset = 0;
      char storage = 'a';
      if (expr.token.value == "GLOBAL") {
        storage = 's';
	offset++;
      } else if (expr.token.value == "THREAD") {
        storage = 't';
	offset++;
      } else if (expr.token.value == "SESSION") {

	// SESSION LOCAL was thread_local wearing the wrong name, and the name is
	// the dangerous part: it reads as "belongs to this visitor" and means
	// "belongs to this worker thread". Worker threads are pooled across
	// visitors, so anything a page kept there was handed to whoever the
	// thread served next.
	//
	// Refused here rather than removed from the grammar, so this says which
	// of the two things was meant instead of "syntax error near SESSION".
	throw CompileException("SESSION LOCAL is thread local, not session local, and the two are"
			       " not the same: a worker thread serves many visitors in turn."
			       " Use THREAD LOCAL for something shared by everything that"
			       " thread serves -- a connection, a buffer -- or Session::SET and"
			       " Session::GET for anything belonging to the visitor", expr);

      } else if (in_impl) {
	continue;
      }
      const Expression* expr_ptr = (offset == 1) ? &expr.args[0] : &expr;
      code << tab;
      
      //if (storage == 't' && (in_head || in_impl))
      //throw CompileException("session local as class member", expr);

      if (!in_head && !in_impl) {
	if (storage == 's') {
	  code << "static ";
	} else if (storage == 't') {
	  code << "static thread_local ";
	}
      } else if (in_head && !in_impl) {
	if (storage == 's') {
	  code << "static ";
	} else if (storage == 't') {
	  code << "static thread_local ";
	}
      } else if (!in_head && in_impl) {
	if (storage == 't') {
	  code << "thread_local ";
	}
      }
      code << this->_type_name(expr_ptr->args[0]) << ((in_impl) ? " " + class_name + "::" : " ") << (expr_ptr->token.value);
      if (!in_head && expr_ptr->args.size() > 1) {
	if (expr_ptr->args[1].token.value == "=") {
	  code << " = ";
	  this->_expr.compile(expr_ptr->args[2], code);
	} else {
	  code << '(';
	  for (size_t i = 1; i < expr_ptr->args.size(); i++) {
	    this->_expr.compile(expr_ptr->args[i], code);
	    code << ", ";
	  }
	  code.seekp(-2, std::ios::cur);
	  code << ')';
	}
      }
      code << ';' << std::endl;
    }
  }

  void Compiler::_set(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab;
    this->_expr.compile(ast.args[0], code);
    code << " = ";
    this->_expr.compile(ast.args[1], code);
    code << ';' << std::endl;
  }

  void Compiler::_call(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    if (ast.args.size() == 1) {
      code << tab;
      this->_expr.compile(ast.args[0], code);
    } else {
      code << tab << ast.args[0].token.value << " = ";
      this->_expr.compile(ast.args[1], code);
    }
    code << ';' << std::endl;
  }

  void Compiler::_return(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "return";
    if (ast.args.size() > 0) {
      code << ' ';
      this->_expr.compile(ast.args[0], code);
    }
    code << ';' << std::endl;
  }
 
  void Compiler::_if(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "if (";
    this->_expr.compile(ast.args[0], code);
    code << ") {" << std::endl;
    for (const Expression& expr : ast.args[1].args) {
      this->_clause(expr, code, lvl + 1);
    }
    for (size_t i = 2; i < ast.args.size(); i++) {
      if (ast.args[i].args.size() > 1) {
	code << tab << "} else if (";
	this->_expr.compile(ast.args[i].args[0], code);
	code << ") {" << std::endl;
	for (const Expression& expr : ast.args[i].args[1].args) {
	  this->_clause(expr, code, lvl + 1);
	}    
      } else {
	code << tab << "} else {" << std::endl;
	for (const Expression& expr : ast.args[i].args[0].args) {
	  this->_clause(expr, code, lvl + 1);
	}
      }
    }
    code << tab << "}" << std::endl;    
  }

  void Compiler::_do(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "do {";
    for (const Expression& expr : ast.args[0].args) {
      this->_clause(expr, code, lvl + 1);
    }
    code << tab << "} while (" << std::endl;
    this->_expr.compile(ast.args[1], code);
    code << ");" << std::endl;
  }

  void Compiler::_while(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "while (";
    this->_expr.compile(ast.args[0], code);
    code << ") {" << std::endl;
    for (const Expression& expr : ast.args[1].args) {
      this->_clause(expr, code, lvl + 1);
    }
    code << tab << "}" << std::endl;
  }

  void Compiler::_continue(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "continue;" << std::endl;
  }

  void Compiler::_break(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "break;" << std::endl;
  }

  void Compiler::_transaction(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    if (ast.args[0].token.value == "COMMIT") {
      code << tab << "Globals::memory()->commit_transaction();" << std::endl;
    } else if (ast.args[0].token.value == "ROLLBACK") {
      code << tab << "Globals::memory()->rollback_transaction();" << std::endl;
    } else if (ast.args[0].token.value == "BODY") {
      // A transaction of its own is a thread of its own. WHAT IT DID NOT COMMIT IS
      // TAKEN BACK as the body is left, by its end, a RETURN or an exception; and
      // the exception is the procedure's, thrown again where the clause stands
      // (1.1.0). It left the thread, which ends a server; and rows nobody would
      // ever commit stayed locked
      std::string obj = "o_" + std::to_string(std::rand());
      code << tab << "std::exception_ptr threw_" << obj << ";" << std::endl;
      code << tab << "std::thread " << obj << "([&] () {" << std::endl;
      code << tab << "struct ended { ~ended() { try { Globals::memory()->rollback_transaction(); } catch (...) { } } } ended_" << obj << ";" << std::endl;
      code << tab << "try {" << std::endl;
      code << tab << TAB1 << "Globals::memory()->begin_transaction();" << std::endl;
      for (const Expression& expr : ast.args[0].args) {
	this->_clause(expr, code, lvl + 1);
      }
      code << tab << "} catch (...) { threw_" << obj << " = std::current_exception(); }" << std::endl;
      code << tab << "});" << std::endl;
      code << tab << obj << ".join();" << std::endl;
      code << tab << "if (threw_" << obj << ") std::rethrow_exception(threw_" << obj << ");" << std::endl;
    } else if (ast.args[0].token.value == "ISOLATION") {
      // The engine keeps the transaction thread-local behind the library
      // boundary, so the level is set through a free function; the enum's
      // members carry the same names the old Zigurat::IsolationLevel had.
      std::string setter = "engine_set_isolation(IsolationLevel::";

      if (ast.args[0].args[0].token.value == "UNCOMMITTED") {
	code << tab << setter << "READ_UNCOMMITTED);" << std::endl;
      } else if (ast.args[0].args[0].token.value == "COMMITTED") {
	code << tab << setter << "READ_COMMITTED);" << std::endl;
      } else if (ast.args[0].args[0].token.value == "REPEATABLE") {
	code << tab << setter << "REPEATABLE_READ);" << std::endl;
      } else if (ast.args[0].args[0].token.value == "SNAPSHOT") {
	code << tab << setter << "SNAPSHOT);" << std::endl;
      } else if (ast.args[0].args[0].token.value == "SERIALIZABLE") {
	code << tab << setter << "SERIALIZABLE);" << std::endl;
      } else {
	throw CompileException("unknown isolation level '" + ast.args[0].args[0].token.value + "'", ast);
      }
    }
  }

  void Compiler::_try(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "try {" << std::endl;
    for (const Expression& expr : ast.args[0].args) {
      this->_clause(expr, code, lvl + 1);
    }
    code << tab << "} catch (" << this->_type_name(ast.args[2]) << "& " << ast.args[1].token.value << ") {" << std::endl;
    for (const Expression& expr : ast.args[3].args) {
      this->_clause(expr, code, lvl + 1);
    }
    code << tab << '}' << std::endl;
  }

  void Compiler::_throw(const Expression& ast, std::stringstream& code, int lvl)
  {
    std::string tab(lvl, '\t');
    code << tab << "throw ";
    this->_expr.compile(ast.args[0], code);
    code << ';' << std::endl;
  }

  Compiler::~Compiler()
  {

  }
	
}
