// A WHERE BY AN INDEX AND WITHOUT ONE, over the binary protocol: what
// Test/run-where-e2e.sh asks a server. Four tables hold the same rows; one has no
// key at all, and so reads every row and asks the WHERE of each. The others have
// keys of one, two and three columns, of every kind a key can be. Whatever the
// WHERE, the four must say the same.
//
//   where-probe write DIRECTORY      the tables and the procedures, as Parsi
//   where-probe work PORT            every check; 1 if one fails
//   where-probe up PORT SECONDS      whether something answers there, in time
#include <chrono>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>
#include "connector.hpp"
#include "types.hpp"
#include "zexception.hpp"
using namespace Zigurat;

// ---- the questions -----------------------------------------------------------
struct Column { const char* name; const char* type; std::vector<std::string> bounds; };
static const std::vector<Column> COLUMNS = {
  { "a", "Int",    { "0", "2", "0 - 2", "9", "0 - 9", "ai", "1.5" } },
  { "b", "Long",   { "0", "3", "0 - 4", "99", "bi", "5000000000" } },
  { "c", "String", { "'ab'", "'b'", "'nobody'", "cs" } },
  // a whole number against a column of fractions (and never a bare 0, which is a
  // null pointer to a C++ compiler as well, and so none of the types' `==')
  { "d", "Double", { "1", "2", "0 - 1", "1.5", "0 - 2.5", "dv", "99" } },
  { "f", "Float",  { "1", "0 - 1", "2", "fv" } },
  { "r", "Real",   { "1", "2", "rv", "rw" } },
  { "u", "ULong",  { "1", "3", "uv", "uw", "ux" } },
  { "x", "Short",  { "1", "2", "0 - 3", "7" } } };
static const char* const OPS[] = { "==", "=", "<>", "<", "<=", ">", ">=" };

static unsigned long seed = 20261223;
static unsigned long draw (unsigned long n) { seed = seed * 6364136223846793005UL + 1442695040888963407UL; return (seed >> 33) % n; }
static std::string term (const Column& c, bool equal) {
  return std::string(c.name) + ' ' + (equal ? "==" : OPS[draw(7)]) + ' ' + c.bounds[draw(c.bounds.size())];
}
static const Column& any () { return COLUMNS[draw(COLUMNS.size())]; }
static std::string tree (int depth) {
  if (depth == 0 || draw(3) == 0) return term(any(), draw(3) == 0);
  const std::string l = tree(depth - 1), r = tree(depth - 1);
  return "(" + l + (draw(2) ? " AND " : " OR ") + r + ")";
}

static std::vector<std::string> questions () {
  std::vector<std::string> q;
  // each column by each comparison, with each of its bounds
  for (const Column& c : COLUMNS) for (int o = 1; o < 7; o++) for (const std::string& b : c.bounds) q.push_back(std::string(c.name) + ' ' + OPS[o] + ' ' + b);
  // only `==' has a road for these
  q.push_back("f == 0.1"); q.push_back("f == 2.5"); q.push_back("d == 5000000000"); q.push_back("b == 3.9"); q.push_back("x == 2.7"); q.push_back("a == 2.0");
  // what the review of 1.0.10 found, and its neighbours: an OR below a key's first
  // column, terms outside the key, a range at a middle level, each at two and at
  // three levels
  for (const char* w : { "a == 1 AND (b > 0 OR b < 3)", "a == 1 AND (b == 2 OR b == 2)", "a == 1 AND (b > 0 OR d < 2)", "a == 2 AND id > 5 AND id < 100", "a == 2 AND (id > 5 OR id < 100)",
	 "a == 2 AND id > 5 AND b == 1", "a == 1 AND b > 0 AND b < 4", "a == 1 AND x > 0 - 2 AND d > 1", "a == 1 AND x == 1 AND id > 9 AND id < 200 AND d < 2", "a > 0 AND b == 1", "a > 0", "a <> 1 AND b > 0",
	 "c == 'ab' AND a > 0 AND u > 3", "c == 'ab' AND a == 1", "c == 'ab' AND u == 3", "c == 'ab' AND a == 1 AND u <> 3 AND u < 9", "c == 'ab' AND (a == 1 OR u == 3)", "c > 'ab' AND a == 1",
	 "b == 1 AND c <> 'b'", "b == 1 AND c == 'b' AND c == 'ab'", "c == 'b' AND c == 'ab'", "b == id", "b == id AND a == 1", "a == 1 AND b == id", "b == 1 AND c LIKE 'a%'", "a == 1 AND (b BETWEEN 0 AND 3)", "b BETWEEN 0 AND 3 AND c == 'ab'",
	 "(a == 1 AND b == 1) AND (b == 1 AND a == 1)", "(a == 1 AND b == 1) OR (a == 1 AND b == 2)", "x == 1 AND f > 1 AND f < 2 AND r > 1", "a == 1 AND NOT (b == 1)", "keyed.a == 1 AND keyed.b > 0" })
    q.push_back(w);
  for (int i = 0; i < 90; i++) {
    std::string w = term(any(), draw(3) != 0);
    for (int n = 1 + draw(3); n > 0; n--) w += " AND " + (draw(4) == 0 ? tree(2) : term(any(), draw(3) == 0));
    q.push_back(w);
  }
  return q;
}

// ---- the tables, and a procedure for every forty questions ------------------------
static const char* const TABLES[4] = { "plain", "single", "pairs", "triples" };
static const char* const KEYS[4] = { "",
  "    INDEX KEY (a);\n    INDEX KEY (b);\n    INDEX KEY (c);\n    INDEX KEY (d);\n    INDEX KEY (f);\n    INDEX KEY (r);\n    INDEX KEY (u);\n    INDEX KEY (x);\n",
  "    INDEX KEY (a, b);\n    INDEX KEY (b, c);\n    INDEX KEY (c, d);\n    INDEX KEY (d, f);\n    INDEX KEY (f, r);\n    INDEX KEY (r, u);\n    INDEX KEY (u, x);\n    INDEX KEY (x, a);\n",
  "    INDEX KEY (a, x, d);\n    INDEX KEY (b, a, r);\n    INDEX KEY (c, a, u);\n    INDEX KEY (x, f, b);\n    INDEX KEY (u, d, c);\n" };
static const size_t PART = 32;
static int write (const std::string& dir) {
  std::ofstream t(dir + "/tables.parsi");
  for (int k = 0; k < 4; k++) {
    t << "TABLE wheretest::" << TABLES[k] << "\nBEGIN\n    COLUMN id AS Long" << (k ? " PRIMARY KEY" : "") << ";\n";
    for (const Column& c : COLUMNS) t << "    COLUMN " << c.name << " AS " << c.type << ";\n";
    t << KEYS[k] << "END\n\n";
  }
  t << "PROCEDURE wheretest::put(p_id AS Long";
  for (const Column& c : COLUMNS) t << ", p_" << c.name << " AS " << c.type;
  t << ")\nRETURNS Long\nREQUIRES ";
  for (int k = 0; k < 4; k++) t << (k ? ", " : "") << "wheretest::" << TABLES[k];
  t << "\nBEGIN\n";
  for (int k = 0; k < 4; k++) { t << "    INSERT INTO wheretest::" << TABLES[k] << " VALUES (p_id"; for (const Column& c : COLUMNS) t << ", p_" << c.name; t << ");\n"; }
  t << "    RETURN p_id;\nEND\n";
  const std::vector<std::string> q = questions();
  for (size_t part = 0; part * PART < q.size(); part++) {
    std::ofstream o(dir + "/ask" + std::to_string(part) + ".parsi");
    o << "PROCEDURE wheretest::ask" << part << "(p_q AS Long, p_table AS Long, ai AS Int, bi AS Long, cs AS String, dv AS Double, fv AS Float, rv AS Real, rw AS Real, uv AS ULong, uw AS ULong, ux AS ULong)\nRETURNS Long\nREQUIRES ";
    for (int k = 0; k < 4; k++) o << (k ? ", " : "") << "wheretest::" << TABLES[k];
    o << "\nBEGIN\n    DECLARE n AS Long = 0;\n    DECLARE s AS Long = 0;\n";
    for (size_t i = part * PART; i < q.size() && i < (part + 1) * PART; i++) {
      o << "    IF p_q == " << i << " BEGIN\n";
      for (int k = 0; k < 4; k++) o << "        IF p_table == " << k << " BEGIN SELECT n = n + 1, s = s + id * id FROM wheretest::" << TABLES[k] << " AS keyed WHERE " << q[i] << "; END\n";
      o << "    END\n";
    }
    o << "    RETURN n * 1000000000 + s;\nEND\n";
  }
  return 0;
}

// ---- asked ---------------------------------------------------------------------------
static std::string port;
static long done (Connector& c) {
  Long r(0);
  for (ResultType t = c.result(); t != ResultType::SUCCESSFUL_DONE; t = c.result()) { if (t == ResultType::CURSOR_OPEN) c.columns(); else if (t == ResultType::RETURN_VALUE) c.fetch(r); }
  return r.value();
}
static int work () {
  const uint64_t HIGH = (uint64_t)1 << 63; const long ROWS = 240;
  Connector c; c.open("127.0.0.1", port, true, 60);
  for (long i = 1; i <= ROWS; i++) {
    c.call("wheretest::put"); c.write_long(Long(i)); c.write_int(Int((int)(draw(7)) - 3)); c.write_long(Long((long)draw(9) - 4));
    static const char* const WORD[5] = { "a", "ab", "b", "ba", "c" }; c.write_string(String(std::string(WORD[draw(5)])));
    c.write_double(Double(((double)draw(13) - 6) / 2)); c.write_float(Float(draw(3) ? ((float)draw(9) - 4) / 2 : 0.1f));
    // two of a double's own reals, and its neighbours by less than a double tells
    c.write_real(Real((long double)draw(4) + (draw(2) ? 0.0L : 1e-19L * (long double)draw(9))));
    c.write_ulong(ULong(draw(2) ? (uint64_t)draw(9) : HIGH + draw(9))); c.write_short(Short((int16_t)((int)draw(9) - 4)));
    done(c);
  }
  c.commit();
  const std::vector<std::string> q = questions(); long wrong = 0, met = 0, asked = 0;
  for (size_t i = 0; i < q.size(); i++) {
    long said[4];
    for (int k = 0; k < 4; k++) {
      c.call("wheretest::ask" + std::to_string(i / PART)); c.write_long(Long((long)i)); c.write_long(Long((long)k)); c.write_int(Int(1)); c.write_long(Long(2L)); c.write_string(String("ab"));
      c.write_double(Double(0.5)); c.write_float(Float(0.1f)); c.write_real(Real(1.0L)); c.write_real(Real(1.0L + 3e-19L)); c.write_ulong(ULong((uint64_t)4)); c.write_ulong(ULong(HIGH + 4)); c.write_ulong(ULong(HIGH));
      said[k] = done(c); asked++;
    }
    c.commit(); if (said[0]) met++;
    for (int k = 1; k < 4; k++) if (said[k] != said[0]) { wrong++; std::cout << "FAIL WHERE " << q[i] << ": " << said[0] / 1000000000 << " rows, and by the keys of " << TABLES[k] << " " << said[k] / 1000000000 << std::endl; }
  }
  std::cout << "     " << q.size() << " questions, " << met << " of which some row answers, each of four tables: " << asked << std::endl;
  std::cout << (wrong ? "FAIL " : "ok   ") << "a WHERE says the same by a key and without one: " << wrong << " wrong" << std::endl;
  return wrong || met < (long)q.size() / 3 ? 1 : 0;
}

int main (int argc, char** argv) {
  const std::string what = argc > 1 ? argv[1] : ""; port = argc > 2 ? argv[2] : "2160";
  if (what == "write" && argc > 2) return write(argv[2]);
  if (what == "up") {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(argc > 3 ? atoi(argv[3]) : 0);
    do { try { Connector c; c.open("127.0.0.1", port, true, 2); return 0; } catch (...) {} usleep(50000); } while (std::chrono::steady_clock::now() < until);
    return 1;
  }
  if (what == "work") { try { return work(); } catch (const std::exception& e) { std::cout << "FAIL threw: " << e.what() << std::endl; return 1; } }
  std::cerr << "usage: where-probe write DIRECTORY | up PORT SECONDS | work PORT" << std::endl; return 2;
}
