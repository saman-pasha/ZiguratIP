// engine-compat.hpp -- the spellings the Parsi compiler's generated code
// already uses, kept alive over the Cicili engine.
//
// The DML compilers emit exactly four shapes:
//
//   Globals::memory()->cursor<T>( [&](T& r) -> bool {...} );
//   T::INDEX.cursor_equal(v, [&](T& r) -> bool {...});          // + the range family
//   T::INDEX.cursor_equal(v, [&](Zigurat::BTreeIndex<T, Rest...>& d) -> bool {...});
//   Globals::memory()->online_insert(obj) / online_update(a, b) / truncate<T>()
//
// Rewriting those emitters would churn every compiler file and buy
// nothing, so this header keeps the spellings and changes the engine
// under them: Zigurat::BTreeIndex<T, Ks...> is defined HERE as a thin
// adapter over the engine's ::BTreeIndex and bt_* functions, and
// Globals:: is a namespace of inline forwards to the library's
// globals_* state. Generated code includes THIS header and never the
// old MVCCS ones; the two engines never meet in one translation unit.
//
// CAPTURING LAMBDAS CROSS THE BOUNDARY as a context pointer and a
// static trampoline -- the engine's callbacks are C-shaped on purpose,
// and the adapter is where the two calling conventions meet.
//
// EVERY PARSI TYPE IS AN INDEX KEY, through the engine_key64 family
// below: the integral family as itself, Float/Double/Real through the
// engine's order-preserving fold (so a range over one is a real
// range), String/Text through engine_text_key's 64-bit hash and a
// Vector through engine_words_key over its elements' folds -- see the
// note beside them in engine.cicili. A hash can collide, and that
// costs a wasted row visit, never a wrong answer, because every
// generated lookup re-applies its full WHERE predicate to each row the
// index hands back; and the WHERE compiler takes only EQUALITY to a
// hashed key, since its tree is in hash order.

#ifndef MVCCS_CICILI_ENGINE_COMPAT_HPP
#define MVCCS_CICILI_ENGINE_COMPAT_HPP

#include "engine.hpp"
#include <string>
#include <type_traits>
#include <cstdlib>
#include <cstring>   // strlen, for the const char* key64 overload
#include <vector>
#include <array>
#include <cxxabi.h>
#include <typeinfo>
#include <pthread.h>
#include "typeobject.hpp"
#include "typebool.hpp"
#include "typeubyte.hpp"
#include "typebyte.hpp"
#include "typechar.hpp"
#include "typeint.hpp"
#include "typelong.hpp"
#include "typedouble.hpp"
#include "typestring.hpp"
#include "typetext.hpp"
#include "typeshort.hpp"
#include "typeushort.hpp"
#include "typeuint.hpp"
#include "typeulong.hpp"
#include "typefloat.hpp"
#include "typereal.hpp"
#include "typetimestamp.hpp"
#include "typevector.hpp"
#include "resulttype.hpp"
#include "zexception.hpp"
#include "utility.hpp"
#include "textstream.hpp"
#include <iostream>
#include <utility>

// the engine's key rules, exported -- see engine.cicili beside them
int64_t engine_text_key  (const char * s, size_t n);
int64_t engine_real_key  (double d);
int64_t engine_words_key (const int64_t * w, size_t n);

// THE PARSI KEYWORD MACROS, verbatim from the old globals.hpp: the
// expression compiler emits these spellings and generated code cannot
// stand without them.
#undef THIS
#undef CAST
#undef AUTO
#undef VOID
#undef TRUE
#undef FALSE
#undef NULL

#define THIS (*this)
#define CAST static_cast
#define AUTO auto
#define VOID void
#define TRUE true
#define FALSE false
#define NULL nullptr
#define NEW(T) new T
#define TYPEOF(V) decltype(V)
#define CONTENTOF(V) (*V)
#define ADDRESSOF(V) &V
#define INCREMENT(I) I++
#define DECREMENT(I) I--
#define TYPEDESC Zigurat::TDByte
#define EXCEPTION Zigurat::ZiguratException
#define STDEXCEPTION std::exception
#define TEMPLATE_METHOD(M) template M

template <typename _First>
void DEBUG(_First&& first)
{
  std::cout << std::forward<_First>(first) << std::endl;
}

template <typename _First, typename... _Rest>
void DEBUG(_First&& first, _Rest&&... rest)
{
  std::cout << std::forward<_First>(first);
  DEBUG(std::forward<_Rest>(rest)...);
}

// THE PARSI SPELLINGS. The tokenizer upper-cases every identifier, so
// generated code says LONG and STRING; the old globals.hpp carried these
// aliases and generated code cannot stand without them.
typedef Zigurat::Object Object;
typedef Zigurat::Bool BOOL;
typedef Zigurat::Char CHAR;
typedef Zigurat::Byte BYTE;
typedef Zigurat::UByte UBYTE;
typedef Zigurat::Short SHORT;
typedef Zigurat::UShort USHORT;
typedef Zigurat::Int INT;
typedef Zigurat::UInt UINT;
typedef Zigurat::Long LONG;
typedef Zigurat::ULong ULONG;
typedef Zigurat::Float FLOAT;
typedef Zigurat::Double DOUBLE;
typedef Zigurat::Real REAL;
typedef Zigurat::Timestamp TIMESTAMP;
typedef Zigurat::String STRING;
typedef Zigurat::Text TEXT;
template <typename T> using VECTOR = Zigurat::Vector<T>;

inline int64_t engine_key64 (const Zigurat::Text& s);   // defined after key64 family

namespace Zigurat {
  typedef uint8_t hashkey_t[20];
  typedef const uint8_t* hashkey_ptr;
}

// ---- a value becomes an int64 index key ------------------------------
// The whole integral family folds losslessly (ULong above 2^63 wraps
// negative: equality holds, order does not, and it always was so).
// Floating keys go through the engine's order-preserving fold, so
// they range correctly; a Float widens and a Real narrows to double
// first.
//
// THE BUILTIN TYPES EACH GET THEIR OWN OVERLOAD, because a Parsi
// literal reaches this family as the bare C++ value the expression
// compiler wrote -- `WHERE amount < 0.0' arrives as a double, `id == 5'
// as an int -- and with one int64_t overload and one double overload
// an int would be ambiguous between them (both are conversions of
// equal rank), while with an int64_t overload alone a double would
// silently pick it and truncate the key. Exact matches leave no such
// choice: every integer literal type folds as itself, every floating
// one through the order-preserving fold; char, short and bool reach
// `int' by promotion, which beats every conversion.
inline int64_t engine_key64 (int v)                     { return (int64_t)v; }
inline int64_t engine_key64 (long v)                    { return (int64_t)v; }
inline int64_t engine_key64 (long long v)               { return (int64_t)v; }
inline int64_t engine_key64 (unsigned v)                { return (int64_t)v; }
inline int64_t engine_key64 (unsigned long v)           { return (int64_t)v; }
inline int64_t engine_key64 (unsigned long long v)      { return (int64_t)v; }
inline int64_t engine_key64 (float v)                   { return engine_real_key((double)v); }
inline int64_t engine_key64 (double v)                  { return engine_real_key(v); }
inline int64_t engine_key64 (long double v)             { return engine_real_key((double)v); }
inline int64_t engine_key64 (const Zigurat::Float& v)   { return engine_real_key((double)v.value()); }
inline int64_t engine_key64 (const Zigurat::Double& v)  { return engine_real_key(v.value()); }
inline int64_t engine_key64 (const Zigurat::Real& v)    { return engine_real_key((double)v.value()); }
inline int64_t engine_key64 (const Zigurat::Long& v)    { return v.value(); }
inline int64_t engine_key64 (const Zigurat::Int& v)     { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::Bool& v)    { return (int64_t)(v.value() ? 1 : 0); }
inline int64_t engine_key64 (const Zigurat::Char& v)    { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::Byte& v)    { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::UByte& v)   { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::Short& v)   { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::UShort& v)  { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::UInt& v)    { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::ULong& v)   { return (int64_t)v.value(); }
inline int64_t engine_key64 (const Zigurat::Timestamp& v) { return (int64_t)v.value(); }
// A STRING LITERAL NEEDS ITS OWN OVERLOAD, and without one this whole
// family is ambiguous for it. `const char[N]' decays to `const char*',
// and from there it reaches std::string, Zigurat::String and
// Zigurat::Text by a user-defined conversion -- but ALSO Zigurat::Bool,
// because pointer-to-bool is a standard conversion and Bool converts
// from bool. Several user-defined conversions of equal rank is exactly
// the definition of ambiguous, and the compiler said so:
//
//   demo/03-pages.parsi:66: error: call of overloaded
//     'engine_key64(const char [18])' is ambiguous
//
// which is a Parsi PAGE failing to compile over a literal key -- found
// building ZiguratIP's own demo, which had stopped compiling entirely.
// This overload takes the literal by array-to-pointer decay alone, no
// user-defined conversion, so it wins outright and the set is
// unambiguous again.
inline int64_t engine_key64 (const char* s)             { return engine_text_key(s, strlen(s)); }
inline int64_t engine_key64 (const std::string& s)      { return engine_text_key(s.data(), s.size()); }
inline int64_t engine_key64 (const Zigurat::String& s)  { return engine_key64(s.value()); }
inline int64_t engine_key64 (const Zigurat::Text& s)    { return engine_key64(s.value()); }
// A VECTOR is a key by its whole content: each element folded by its
// own rule above, the words hashed together -- for a Vector<Double>
// the same number the engine's dvec_key64 derives for the column.
template <typename T>
inline int64_t engine_key64 (const Zigurat::Vector<T>& v) {
  const std::vector<T>& elements = v.value();
  std::vector<int64_t> words;
  words.reserve(elements.size());
  for (size_t i = 0; i < elements.size(); i++) words.push_back(engine_key64(elements[i]));
  return engine_words_key(words.data(), words.size());
}

// ---- capturing lambdas over C-shaped callbacks -----------------------
template <typename T, typename F>
struct EngineRowShim {
  Memory* m; F* f;
  static bool call (void* c, Pointer* p) {
    EngineRowShim* s = (EngineRowShim*)c;
    T row;
    row.pointer = *p;
    read_row(s->m, &row);
    return (*s->f)(row);
  }
};

// ---- the index, under its old spelling -------------------------------
// One template serves the outer static, the middle levels and the
// innermost: with more than one key type left, cursors hand DEPENDENT
// index handles; with one, they hand rows. The engine's stack-built
// dependent instances (bt_dependent) are copied into the next handle,
// exactly as the defindex expansion treats them.
namespace Zigurat {

template <typename T, typename... Ks> struct BTreeIndex;

template <typename T, typename K1, typename... Kr>
struct BTreeIndex<T, K1, Kr...> {
  ::BTreeIndex bt;
  // the generated table's lazy attach: set at static initialization
  // (which touches no store), called before any walk
  void (*ensure) () = nullptr;

  static constexpr bool INNER = (sizeof...(Kr) == 0);
  typedef BTreeIndex<T, Kr...> Dep;   // meaningful only when !INNER

  template <typename F>
  struct DepShim {
    F* f;
    static bool call (void* c, ::BTreeIndex* dep) {
      DepShim* s = (DepShim*)c;
      typename BTreeIndex<T, K1, Kr...>::Dep handle;
      handle.bt = *dep;
      return (*s->f)(handle);
    }
  };

  template <typename F>
  void cursor (F f) {
    if (ensure) ensure();
    if constexpr (INNER) {
      EngineRowShim<T, F> s{ bt.m, &f };
      bt_cursor_rows_deep(&bt, &s, &EngineRowShim<T, F>::call);
    } else {
      DepShim<F> s{ &f };
      bt_cursor_dep(&bt, &s, &DepShim<F>::call);
    }
  }

  // THE KEY OF A BOUND IS THE KEY THE COLUMN WOULD HAVE (1.0.12). A bound comes
  // as whatever the statement wrote, and the WHERE compares it as the column's
  // type: made one, or, where only `==' has a road for it, converted to what the
  // column holds. Through 1.0.11 it was folded as its own: `price < 5' over a
  // Double looked for the integer 5 among keys that are folds of doubles, and
  // handed out one row of three; `f == 0.1' over a Float looked for the double.
  template <typename V>
  static int64_t key (const V& v) {
    typedef typename std::decay<V>::type bound;
    if constexpr (std::is_convertible<const V&, K1>::value) { const K1& of_column = v; return engine_key64(of_column); }
    else if constexpr (std::is_arithmetic<bound>::value && std::is_arithmetic<typename K1::SCT>::value)
      return engine_key64(K1(static_cast<typename K1::SCT>(v)));
    else return engine_key64(v);
  }

  template <typename V, typename F>
  void cursor_equal (const V& v, F f) {
    if (ensure) ensure();
    if constexpr (INNER) {
      int64_t ks[1] = { key(v) };
      EngineRowShim<T, F> s{ bt.m, &f };
      bt_cursor_equal_multi(&bt, ks, &s, &EngineRowShim<T, F>::call);
    } else {
      DepShim<F> s{ &f };
      bt_cursor_equal_dep(&bt, key(v), &s, &DepShim<F>::call);
    }
  }

  // The range family hands rows and stays single-level, as the engine's own
  // cursors do; the WHERE compiler routes anything else to a scan. WHAT IT HANDS
  // OUT IS ASKED THE WHOLE WHERE AGAIN, so a range here may be wider than the one
  // that was asked for, and must be where the key says less than the column:
  //
  //   a REAL's key is the double next to it, and two reals can have one: the
  //     bound's own key is in every range, and `<>' holds none back;
  //   a ULONG's is its signed twin, whose order breaks at 2^63: two ranges.
  static constexpr bool ROUNDED = std::is_same<K1, Zigurat::Real>::value;
  static constexpr bool UNSIGNED = std::is_same<K1, Zigurat::ULong>::value;

  template <typename V, typename F>
  void cursor_not_equal (const V& v, F f) {
    if (ensure) ensure();
    static_assert(INNER, "range cursors serve the innermost level only");
    if constexpr (ROUNDED) { cursor(f); return; }
    EngineRowShim<T, F> s{ bt.m, &f };
    bt_cursor_not_equal(&bt, key(v), &s, &EngineRowShim<T, F>::call);
  }
  template <typename V, typename F>
  void cursor_less_than (const V& v, F f) {
    if constexpr (ROUNDED) { cursor_less_than_equal(v, f); return; }
    if (ensure) ensure();
    static_assert(INNER, "range cursors serve the innermost level only");
    EngineRowShim<T, F> s{ bt.m, &f };
    if constexpr (UNSIGNED) bt_cursor_unsigned(&bt, key(v), 0, 0, &s, &EngineRowShim<T, F>::call);
    else bt_cursor_less_than(&bt, key(v), &s, &EngineRowShim<T, F>::call);
  }
  template <typename V, typename F>
  void cursor_less_than_equal (const V& v, F f) {
    if (ensure) ensure();
    static_assert(INNER, "range cursors serve the innermost level only");
    EngineRowShim<T, F> s{ bt.m, &f };
    if constexpr (UNSIGNED) bt_cursor_unsigned(&bt, key(v), 0, 1, &s, &EngineRowShim<T, F>::call);
    else bt_cursor_less_than_equal(&bt, key(v), &s, &EngineRowShim<T, F>::call);
  }
  template <typename V, typename F>
  void cursor_greater_than (const V& v, F f) {
    if constexpr (ROUNDED) { cursor_greater_than_equal(v, f); return; }
    if (ensure) ensure();
    static_assert(INNER, "range cursors serve the innermost level only");
    EngineRowShim<T, F> s{ bt.m, &f };
    if constexpr (UNSIGNED) bt_cursor_unsigned(&bt, key(v), 1, 0, &s, &EngineRowShim<T, F>::call);
    else bt_cursor_greater_than(&bt, key(v), &s, &EngineRowShim<T, F>::call);
  }
  template <typename V, typename F>
  void cursor_greater_than_equal (const V& v, F f) {
    if (ensure) ensure();
    static_assert(INNER, "range cursors serve the innermost level only");
    EngineRowShim<T, F> s{ bt.m, &f };
    if constexpr (UNSIGNED) bt_cursor_unsigned(&bt, key(v), 1, 1, &s, &EngineRowShim<T, F>::call);
    else bt_cursor_greater_than_equal(&bt, key(v), &s, &EngineRowShim<T, F>::call);
  }
};

} // namespace Zigurat

// ---- Globals, as generated code spells it ----------------------------
Zigurat::binarystream * globals_client_stream ();
Zigurat::textstream * globals_echo_stream ();
Memory * globals_memory ();

// what the engine rebuilds a table's indexes by: their names, and one row's
// keys (truncate_table, rebuild_indexes)
template <typename T> void engine_name_indexes (void*) { T::truncate_indexes(); }
template <typename T> void engine_remap_row (void* mm, Pointer* p) {
  T row;
  row.pointer = *p;
  ::read_row((Memory*)mm, &row);
  row.map(nullptr);
}
template <typename T> void engine_remove_row (void* mm, Pointer* p) {
  T row;
  row.pointer = *p;
  ::read_row((Memory*)mm, &row);
  ::online_delete((Memory*)mm, &row);
}
// a table's name as its statement spells it
template <typename T> std::string engine_table_name () {
  int bad = 0;
  char* s = abi::__cxa_demangle(typeid(T).name(), nullptr, nullptr, &bad);
  const std::string name = s == nullptr ? typeid(T).name() : s;
  std::free(s);
  return name;
}

// a compiled table says so to the engine for as long as its object is
// loaded, and a server mends a store a killed writer left (tables_mend)
template <typename T> void engine_register_table () {
  ::table_register(T::hash_key, &engine_name_indexes<T>, &engine_remap_row<T>);
}
template <typename T> void engine_unregister_table () { ::table_unregister(T::hash_key); }

struct EngineMemoryHandle {
  Memory* m;

  template <typename T, typename F>
  void cursor (F f) {
    EngineRowShim<T, F> s{ m, &f };
    engine_cursor(m, T::hash_key, &s, &EngineRowShim<T, F>::call);
  }
  // A TABLE'S INDEXES ARE ATTACHED BEFORE THE STREAMS GUARD, NEVER UNDER IT
  // (1.0.8). The first thread to attach them holds the object's own lock for
  // it, a C++ magic static's, and reads the catalogue under the guard. A
  // write attached them from the row's map(), with the guard already in
  // hand: beside a read by an index, or a TRUNCATE, that was the table's
  // first caller too, each waited for what the other held, and with the
  // guard held for good the whole server stood still -- 19 of 19 servers
  // whose first calls were eight at once.
  template <typename T> void online_insert (T& o) {
    T::attach_indexes(); ::online_insert(m, T::hash_key, &o);
  }
  template <typename T> void online_update (T& oldr, T& newr) {
    T::attach_indexes(); ::online_update(m, T::hash_key, &oldr, &newr);
  }
  template <typename T> void online_delete (T& o) {
    T::attach_indexes(); ::online_delete(m, &o);
  }
  // T::truncate_indexes names the table's indexes to the engine, which
  // rebuilds them in the hold it frees the dead rows in; and what it found of rows
  // an older release doubled is said on the server's own console (1.2.0)
  template <typename T> size_t truncate () {
    const size_t freed = ::truncate_forks(m, T::hash_key, &engine_name_indexes<T>, &engine_remap_row<T>, &engine_remove_row<T>);
    char found[600];
    if (::engine_truncate_found(found, sizeof found) != 0)
      std::cerr << "Warning: TRUNCATE " << engine_table_name<T>() << ": " << found << std::endl;
    return freed;
  }

  void begin_transaction ()    { ::begin_transaction(m); }
  void commit_transaction ()   { ::commit_transaction(m); }
  void rollback_transaction () { ::rollback_transaction(m); }
};

// HIDDEN, AND IT IS LOAD-BEARING: the server's `class Globals' (the
// parser/compiler/peer bookkeeping, in the Compiler library since the
// old engine retired) carries these exact mangled names --
// _ZN7Globals6memoryEv and friends once did, client_stream still does --
// and a dlopen'd object whose inline forwards stayed default-visible
// bound to that class through the global scope: a null pointer of the
// wrong type, dead on the first insert, back when the old engine still
// defined memory(). Hidden, every object resolves these inside itself,
// where they mean this file.
namespace Globals {
  __attribute__((visibility("hidden")))
  inline EngineMemoryHandle * memory () {
    static thread_local EngineMemoryHandle h;
    h.m = ::globals_memory();
    return &h;
  }
  __attribute__((visibility("hidden")))
  inline Zigurat::binarystream * client_stream () { return ::globals_client_stream(); }
  __attribute__((visibility("hidden")))
  inline Zigurat::textstream * echo_stream ()   { return ::globals_echo_stream(); }
}

// TRANSACTION BEGIN ... END: what the block does is a transaction of its own, for as
// long as this stands (engine_apart). Left by its end, a RETURN of the procedure, a
// BREAK or an exception, what it did not commit is rolled back
struct EngineApart {
  void * was;
  EngineApart () : was(engine_apart(::globals_memory())) { }
  ~EngineApart () { engine_apart_end(::globals_memory(), this->was); }
  EngineApart (const EngineApart&) = delete;
  EngineApart& operator= (const EngineApart&) = delete;
};

// ---- sequences -------------------------------------------------------
// -- verbatim from engine.cpp (checked by build.sh) --------------------
struct Sequence {
  Memory * m ;
  const char * name ;
  const uint8_t * hash_key ;
  int64_t from ;
  int64_t to ;
  int64_t step ;
  int64_t initialized ;
  pthread_mutex_t guard ;
};
// ----------------------------------------------------------------------
int64_t seq_current (Sequence * s);
void    seq_set_current (Sequence * s, int64_t v);
int64_t seq_next (Sequence * s);
int64_t seq_back (Sequence * s);
void    seq_reset (Sequence * s);

// ---- what an index attacher needs beyond engine.hpp ------------------
int64_t engine_key64_bytes_fold (const uint8_t * key);   // catalogue id rule

#endif
