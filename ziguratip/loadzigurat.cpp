#include "ziguratipexception.hpp"
#include "socket.hpp"
#include "tokenizer.hpp"
#include "parser.hpp"
#include "expression.hpp"
#include "compiler.hpp"
#include "engine.hpp"
#include "globals.hpp"
#include "tcpstream.hpp"
#include "ipcstream.hpp"
#include "tcpserver.hpp"
#include "tlsserver.hpp"
#include "ipcserver.hpp"
#include "shared.cpp"


using namespace Zigurat;

// binary server configuration
std::string server_type = "TCP";
std::string server_tcp_service = "2160";
#if defined(_WIN32) || defined(_WIN64)
#else
std::string server_ipc_service = "/tmp/zigurat";
#endif
int         server_backlog = 5;
int         server_pool_size = 5;
bool        server_blocking_mode = true;
int         server_timeout = 0;
bool        server_tls_mode = false;

TCPServer tcp_server;
TLSServer tls_server;

extern TLS::HandshakeParameters security_params;
TLS::HandshakeParameters zigurat_security_params;
void require_security(const char*);
#if defined(_WIN32) || defined(_WIN64)
#else
IPCServer ipc_server;
#endif


namespace
{
  // THE SUCCESS A CALL HAS WRITTEN, TAKEN BACK (1.0.10). A compiled procedure
  // ends its own answer with the byte that says it is whole, and a commit
  // after every call comes after that byte. Nothing of an answer leaves before
  // the server next reads (socketbuf::underflow) or its put area is full, and a
  // full one is sent before the byte is put, so the byte is still there: it is
  // taken off before the commit and written again after it, and the client is
  // told of a commit that threw where it waits for the end of its answer. Left
  // there, the call had succeeded, and the error was the next one's -- or
  // nobody's, from a client that closed.
  struct PutArea : public std::basic_streambuf<char>
  {
    static bool take_back(std::basic_streambuf<char>* buf, char last)
    {
      char* (std::basic_streambuf<char>::*base)() const = &PutArea::pbase;
      char* (std::basic_streambuf<char>::*here)() const = &PutArea::pptr;
      void (std::basic_streambuf<char>::*bump)(int) = &PutArea::pbump;
      if (buf == nullptr || (buf->*here)() == (buf->*base)() || (buf->*here)()[-1] != last) return false;
      (buf->*bump)(-1);
      return true;
    }
  };
}

void handle_client()
{
  // WHETHER EVERY CALL IS COMMITTED IS THE CONNECTION'S (1.0.10), and so it is
  // kept here, for as long as the connection is served. Through 1.0.9 it was a
  // field of the engine's transaction, which the commit it asks for sets back
  // to the default: `auto_commit(true)' lasted for one call, and of three
  // inserts after it one was in the table when the client had gone.
  bool auto_commit = globals_default_autocommit_mode() != 0;

  std::cout << "Transaction Opened " << engine_transaction_id(globals_memory()) << std::endl;

  Globals::client_stream()->write_std_size(engine_transaction_id(globals_memory()));  

  std::string function;
  do {

    try {
      Globals::client_stream()->read_std_string(function);
      Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);
    } catch (...) { // Network error
      break;
    }

    try {
      function = Utility::to_lower(function);

      if (function == "echo") {
	std::string text = Globals::client_stream()->read_std_string();
	if (Globals::trace_mode())
	  std::cout << "function 'echo' '" << text << "' " << std::endl;
	Globals::client_stream()->write_std_string(text);

      } else if (function == "auto_commit") {
	auto_commit = Globals::client_stream()->read_std_bool();
	if (Globals::trace_mode())
	  std::cout << "function 'auto_commit' '" << auto_commit << "' " << std::endl;
	Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);

      } else if (function == "isolate") {
	// the wire byte is the old Zigurat::IsolationLevel; the engine's
	// enum carries the same members at the same values
	::IsolationLevel wire_level = (::IsolationLevel)Globals::client_stream()->read_std_ubyte();
	if (Globals::trace_mode())
	  std::cout << "function 'isolate' '" << (int)wire_level << "' " << std::endl;
	engine_isolate(globals_memory(), wire_level);
	Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);

      } else if (function == "call") {
	std::string func_name;
	Globals::client_stream()->read_std_string(func_name);
	
	if (Globals::trace_mode())
	  std::cout << "function 'call' '" << func_name << "' " << std::endl;

	func_name = Utility::to_upper(func_name);
#if defined(_WIN32) || defined(_WIN64)
	func_name = library_path + "/_" + func_name + "_.dll";
#else
	func_name = library_path + "/lib_" + func_name + "_.so";
#endif
	auto handle = library_pool.handle(func_name);
	auto symbol = (void (*)(void))library_pool.symbol(handle, "call");

	require_runtime(handle);
	require_objects(handle);

	Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);
	
	symbol();

	if (auto_commit) {
	  // A CALL CUT SHORT IS NOT COMMITTED. The procedure reads its own
	  // parameters, and from a client that went after its name it reads
	  // zeros and empty strings, and runs with them.
	  if (!Globals::client_stream()->good())
	    throw ZiguratException(7813, "the connection ended in the middle of a call");
	  const bool said = PutArea::take_back(Globals::client_stream()->rdbuf(), (char)ResultType::SUCCESSFUL_DONE);
	  commit_transaction(globals_memory());
	  if (said) Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);
	}

	// NONE closes an object once its transaction holds nothing of it, and
	// a cache keeps what it cached (librarypool.hpp). A call that staged a
	// row or queued an index entry keeps its object until the commit or the
	// rollback below; one that only read, or committed its own work, is
	// done with it here.
	if (!engine_transaction_holds()) library_pool.release();

      } else if (function == "compile") {
	if (Globals::trace_mode())
	  std::cout << "function 'compile'" << std::endl;

	// Refused before the code is read, so nothing a client sends gets as far
	// as the tokenizer, let alone a command line. See COMPILER/REMOTE_MODE in
	// loadcompiler.cpp for why this is off by default.
	if (!compiler_remote_mode)
	  throw ZiguratException(7805, "compiling over the network is disabled;"
				 " compile with the parsi program and let the server load the object,"
				 " or set COMPILER/REMOTE_MODE to TRUE if this instance is not exposed");

	std::string code;
	Globals::client_stream()->read_std_text(code);
	if (Globals::trace_mode())
	  std::cout << code << std::endl;
	std::list<Token> tokens;
	Tokenizer::tokenize(code, tokens);
	Expression ast = Globals::parser()->parse("SUITE", tokens);
	Globals::compiler()->compile(ast);
	Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);

      } else if (function == "commit") {
	if (Globals::trace_mode())
	  std::cout << "function 'commit'" << std::endl;      
	commit_transaction(globals_memory());
	library_pool.release();
	Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);

      } else if (function == "rollback") {
	if (Globals::trace_mode())
	  std::cout << "function 'rollback'" << std::endl;      
	rollback_transaction(globals_memory());
	library_pool.release();
	Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::SUCCESSFUL_DONE);

      } else if (function == "dba_pagefiles") {
	if (Globals::trace_mode())
	  std::cout << "function 'dba_pagefiles'" << std::endl;
	dba_pagefiles(globals_memory(), Globals::client_stream());

      } else if (function == "dba_pointers") {
	if (Globals::trace_mode())
	  std::cout << "function 'dba_pointers'" << std::endl;
	dba_pointers(globals_memory(), Globals::client_stream());

      } else if (function == "dba_attach_watcher") {
	if (Globals::trace_mode())
	  std::cout << "function 'dba_attach_watcher'" << std::endl;
	dba_attach_watcher(globals_memory(), Globals::client_stream());

      } else if (function == "dba_detach_watcher") {
	if (Globals::trace_mode())
	  std::cout << "function 'dba_detach_watcher'" << std::endl;
	dba_detach_watcher(globals_memory());

      } else if (function.size() == 0) {
	if (Globals::trace_mode())
	  std::cout << "function 'empty'" << std::endl;      
	function = "close";

      } else if (function == "close") {
	if (Globals::trace_mode())
	  std::cout << "function 'close'" << std::endl;      

      } else {
	if (Globals::trace_mode())
	  std::cout << "function error: '" << function << "'" << std::endl;      
	Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::EXCEPTION_THROWN);
	Globals::client_stream()->write_std_string("invalid function '" + function + "'");
	break;
      }
    } catch (ZiguratException& error) {
      if (Globals::trace_mode())
	std::cout << "function error: " << error.message() << std::endl;
      Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::EXCEPTION_THROWN);
      Globals::client_stream()->write_std_string(error.message());
      break;
    } catch (std::exception& error) {
      if (Globals::trace_mode())
	std::cout << "error: " << error.what() << std::endl;
      Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::EXCEPTION_THROWN);
      Globals::client_stream()->write_std_string(error.what());
      break;
    } catch (...) {
      // Nothing a client sends may bring the server down. Anything that gets
      // this far ends the connection, not the process.
      if (Globals::trace_mode())
	std::cout << "error: unknown" << std::endl;
      Globals::client_stream()->write_std_ubyte((uint8_t)ResultType::EXCEPTION_THROWN);
      Globals::client_stream()->write_std_string("unknown error");
      break;
    }
  } while (function != "close");

  // Every branch that reports an error breaks out of the loop, so nothing reads
  // from the socket afterwards to push the buffer out. Unflushed, the error byte
  // died with the connection and the client read a zero off the closed stream --
  // which is SUCCESSFUL_DONE. A failed compile looked like a successful one.
  Globals::client_stream()->flush();

  // PEEK, NOT ID: engine_transaction_id stages, and at this point the client's
  // close has committed, so asking it for an id to print OPENED A SECOND
  // TRANSACTION on every connection -- which ConnectionScope then rolled
  // back, fsyncs and all. ZiguratIP#37 watched the ids step by 2. The peek
  // reports the one that just closed and opens nothing.
  std::cout << "Transaction Closed " << engine_transaction_peek(globals_memory()) << std::endl;
}

namespace
{
  // The worker threads are pooled, so what a connection binds to its thread has
  // to be unbound again on the way out -- the stream is about to be destroyed,
  // and the next connection served by this thread would otherwise inherit a
  // pointer to it. Whether anything reads it before rebinding is not the point:
  // a pointer to a destroyed stream should not survive the stream, and a call
  // through one lands wherever its vtable used to be. Zeytun has always done
  // this in RequestScope; the binary protocol never did.
  struct ConnectionScope
  {
    ~ConnectionScope()
    {
      // A vanished client's transaction dies with its connection. Every
      // error path in handle_client breaks out of the conversation with
      // neither commit nor rollback, and a pooled thread keeps the id
      // registered as live -- so the staged work stood as debris the lazy
      // stale-lock breaker rightly refused to break, and every later
      // touch of those rows waited its whole lock timeout on a
      // transaction nothing would ever finish (measured from cocolog: a
      // client that timed out mid-forget wedged the knowledge base until
      // the server restarted). A destructor is the one place that runs on
      // every way out, the error reply throwing into a dead stream
      // included. A transaction the client committed has nothing staged,
      // so this is a no-op on the clean path.
      try { rollback_transaction(globals_memory()); } catch (...) {}
      // and with it whatever compiled objects it still had open, an error's
      // among them: the exception is caught and gone by now
      library_pool.release();
      Globals::clear_peer();
      globals_clear_peer();
      Globals::set_client_stream(nullptr);
      globals_set_client_stream(nullptr);
    }
  };
}

void zigurat_tcp_handler(Socket::handle_t client_handle)
{
  ConnectionScope scope;
  std::unique_ptr<tcpstream> client_stream_deleter(new tcpstream(client_handle, server_blocking_mode, server_timeout));
  Globals::set_client_stream(client_stream_deleter.get());
  globals_set_client_stream(client_stream_deleter.get());
  handle_client();
}

// The peer has already presented a certificate the authority issued, and is
// registered in the users directory, by the time this is called -- TLSServer
// does not hand over a connection that is neither.
//
// What that certificate grants comes with it. Nothing about the peer is looked
// up, because nothing about the peer is kept: the connection carries its own
// authority, and the same subject on a different certificate is a different set
// of permissions.
void zigurat_tls_handler(tlsstream& client_stream)
{
  ConnectionScope scope;
  Globals::set_client_stream(&client_stream);
  globals_set_client_stream(&client_stream);
  Globals::set_peer(client_stream.peer_subject(), client_stream.peer_permissions());
  globals_set_peer(client_stream.peer_subject().c_str());
  for (const std::string& granted : client_stream.peer_permissions())
    globals_add_peer_permission(granted.c_str());

  std::cout << "Peer '" << Globals::peer_subject() << "' permitted";
  for (const std::string& granted : Globals::peer_permissions())
    std::cout << " '" << granted << "'";
  std::cout << std::endl;

  handle_client();
}

void zigurat_ipc_handler(Socket::handle_t client_handle)
{
  ConnectionScope scope;
  std::unique_ptr<ipcstream> client_stream_deleter(new ipcstream(client_handle, server_blocking_mode, server_timeout));
  Globals::set_client_stream(client_stream_deleter.get());
  globals_set_client_stream(client_stream_deleter.get());
  handle_client();
}

void load_zigurat(const Configuration& conf)
{
  std::string value;

  conf.get("/SERVER/TYPE", server_type);
  if (server_type == "TCP") {
    if (!conf.get("/SERVER/PORT", server_tcp_service))
      conf.get("/SERVER/SERVICE", server_tcp_service);
    server_tcp_service = Utility::trim(server_tcp_service);
#if defined(_WIN32) || defined(_WIN64)
#else
  } else if (server_type == "IPC") {
    if (!conf.get("/SERVER/PATH", server_ipc_service))
      conf.get("/SERVER/SERVICE", server_ipc_service);
    server_ipc_service = Utility::trim(server_ipc_service);
#endif
  } else {
    throw ZiguratIPException("invalid value for '/SERVER/TYPE'");
  }

  if (conf.get("/SERVER/BACKLOG", value)) {
    std::stringstream spss(value);
    spss >> server_backlog;
  }
	
  if (conf.get("/SERVER/POOL_SIZE", value)) {
    std::stringstream spss(value);
    spss >> server_pool_size;
  }

  if (conf.get("/SERVER/BLOCKING_MODE", value)) {
    value = Utility::to_upper(value);
    if (value == "TRUE")
      server_blocking_mode = true;
    else if (value == "FALSE")
      server_blocking_mode = false;
    else
      throw ZiguratIPException("invalid value for '/SERVER/BLOCKING_MODE'");
  }
	
  if (conf.get("/SERVER/TIMEOUT", value)) {
    std::stringstream spss(value);
    spss >> server_timeout;
  }

  zigurat_security_params = security_params;
  {
    std::string mode;
    if (conf.get("/SERVER/TLS_CLIENT_AUTH", mode)) {
      mode = Utility::to_upper(Utility::trim(mode));
      if (mode == "REQUIRED")      zigurat_security_params.client_auth = TLS::ClientAuth::REQUIRED;
      else if (mode == "OPTIONAL") zigurat_security_params.client_auth = TLS::ClientAuth::OPTIONAL;
      else if (mode == "NONE")     zigurat_security_params.client_auth = TLS::ClientAuth::NONE;
      else throw ZiguratIPException("invalid value for '/SERVER/TLS_CLIENT_AUTH'");
    }
  }
  std::cout << "Server client auth: '"
	    << ((zigurat_security_params.client_auth == TLS::ClientAuth::REQUIRED) ? "REQUIRED"
		: (zigurat_security_params.client_auth == TLS::ClientAuth::OPTIONAL) ? "OPTIONAL" : "NONE")
	    << "'" << std::endl;

  if (conf.get("/SERVER/TLS_MODE", value)) {
    value = Utility::to_upper(Utility::trim(value));
    if (value == "TRUE")
      server_tls_mode = true;
    else if (value == "FALSE")
      server_tls_mode = false;
    else
      throw ZiguratIPException("invalid value for '/SERVER/TLS_MODE'");
  }

  std::cout << "Server type: '" << server_type << "'" << std::endl;
  if (server_type == "TCP") {
    std::cout << "Server service: '" << server_tcp_service << "'" << std::endl;
#if defined(_WIN32) || defined(_WIN64)
#else
  } else if (server_type == "IPC") {
    std::cout << "Server service: '" << server_ipc_service << "'" << std::endl;
#endif
  } else {
    throw ZiguratIPException("invalid value for '/SERVER/TYPE'");
  }
  std::cout << "Server backlog: '" << server_backlog << "'" << std::endl;		
  std::cout << "Server pool size: '" << server_pool_size << "'" << std::endl;		
  std::cout << "Server blocking mode: '" << ((server_blocking_mode) ? "TRUE" : "FALSE" ) << "'" << std::endl;
  std::cout << "Server timeout: '" << server_timeout << "'" << std::endl;
  std::cout << "Server TLS mode: '" << ((server_tls_mode) ? "TRUE" : "FALSE") << "'" << std::endl;

  // Permissions are carried by the certificate a connection presents, so a
  // connection with no certificate has nothing to be judged on and is allowed
  // everything. That is right, and it is also easy to configure by accident:
  // turning permissions on without turning TLS on enforces nothing at all.
  if (Globals::permissions_mode() && !server_tls_mode)
    std::cout << "Zigurat: SECURITY/PERMISSIONS_MODE is on but SERVER/TLS_MODE is not,"
	      << " so nothing is enforced on this port -- a plain connection carries"
	      << " no certificate to judge" << std::endl;

  // Before announcing readiness, so a misconfigured secure server fails to start
  // rather than starting insecure.
  if (server_tls_mode && server_type == "TCP") require_security("Zigurat");
  if (server_tls_mode && server_type != "TCP")
    throw ZiguratIPException("'/SERVER/TLS_MODE' needs '/SERVER/TYPE' to be TCP");

  std::cout << "Zigurat is ready ..." << std::endl;

  if (server_type == "TCP" && server_tls_mode) {
    std::thread server_thread([&] () {
	tls_server.credentials(zigurat_security_params);
	tls_server.run(TCPServer::IPV4, server_tcp_service, server_backlog, server_pool_size, zigurat_tls_handler);
      });
    server_thread.detach();
  } else if (server_type == "TCP") {
    std::thread server_thread([&] () {
	tcp_server.run(TCPServer::IPV4, server_tcp_service, server_backlog, server_pool_size, zigurat_tcp_handler);
      });
    server_thread.detach();
#if defined(_WIN32) || defined(_WIN64)
#else
  } else if (server_type == "IPC") {
    std::thread server_thread([&] () {		
	ipc_server.run(server_ipc_service, server_backlog, server_pool_size, zigurat_ipc_handler);
      });
    server_thread.detach();		
#endif
  } else {
    throw ZiguratIPException("invalid value for '/SERVER/TYPE'");
  }
}
