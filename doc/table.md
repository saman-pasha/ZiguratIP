# TABLE Clause

## Syntax

```ebnf
TABLE [domain::]* name
[ REQUIRES object_name [, object_name]* ]?
BEGIN
    [COLUMN column_name AS column_type [PRIMARY KEY [DEFAULT expression]? |
        [ [UNIQUE | INDEX] KEY]? [NULL | NOT NULL]? [DEFAULT expression]? ] ;]+
    [ [PRIMARY | UNIQUE | INDEX] KEY (column_name [, column_name]*) ;]*
END

domain ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
name ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
object_name ::= [ [A-Z|a-z|_] [A-Z|a-z|_|0-9]*:: ]* [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
column_name ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
column_type ::= Data Types
expression ::= Expression
```

See also: [Data Types](datatypes.md), [Expression](expression.md)

## Keys

Every data type is a key. The engine's B-tree holds one int64 per key, and
each type folds to one:

* the integral family (`Bool`, `Char`, `Byte`, `UByte`, `Short`, `UShort`,
  `Int`, `UInt`, `Long`, `ULong`, `Timestamp`) as itself -- a `ULong` from 2^63
  up stands under zero in the tree, and a range over one is two walks (1.0.12);
* `Float`, `Double` and `Real` through an order-preserving fold of the double,
  so `<`, `<=`, `>`, `>=` over such a key are real ranges. Two `Real`s that are
  one `Double` have one key: a range hands both out and the `WHERE` tells them
  apart, and a `UNIQUE KEY` refuses the second;
* `String` and `Text` as a 64-bit hash of the bytes, and a `Vector` as a hash
  over its elements' folds. A hash orders nothing, so **only equality reaches
  a hashed index**: a range or `<>` over a `String`, `Text` or `Vector` key
  takes the table scan instead, filtered by the full predicate. A hash can
  also collide; every indexed lookup re-applies its whole `WHERE` to each row
  the index hands back, so a collision costs a row visit and never a wrong
  answer. The one place it shows is a `UNIQUE KEY` over a hashed type, which
  would refuse a distinct value whose hash another row already carries -- at
  2^63 odds, and loudly.

A composite key folds each column by its own type; the same rule applies per
level.

## Example

```parsi
TABLE human_resources::employees
BEGIN
    COLUMN id AS Long PRIMARY KEY;
    COLUMN name AS String UNIQUE KEY NOT NULL;
END
```

## Which key a WHERE walks

The first of the terms its `AND`s join chooses. If that one compares a column with
a value, and a key begins with that column, the key is walked; if not, the table is.
The other terms then bind the key's other columns, in whatever order they were
written. Of a key of several columns every one but the last can be bound by an
equality alone, and the first must be; a level nothing binds is walked whole.

```parsi
-- INDEX KEY (region, year)
SELECT id FROM demo::sales WHERE region == 'EU' AND year >= 2020;      -- the key, both columns
SELECT id FROM demo::sales WHERE region == 'EU' AND id < 100;          -- the key, all of EU
SELECT id FROM demo::sales WHERE region == 'EU' AND (year < 5 OR year > 9);  -- the same
SELECT id FROM demo::sales WHERE id < 100 AND region == 'EU';          -- the key of id, if it has one
SELECT id FROM demo::sales WHERE region == 'EU' OR year == 2020;       -- the table
```

Whatever is walked, the whole `WHERE` is asked of every row it hands out, so the
choice is one of speed and never of the answer. `BETWEEN` and `LIKE` walk no key:
written as two comparisons, a range's first one does. (Through 1.0.11 the answer did
depend on it: README.md, "Status".)
