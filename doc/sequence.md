# SEQUENCE Clause

## Syntax

```ebnf
SEQUENCE [domain::]* name
[REQUIRES object_name [, object_name]* ]?
BEGIN
    FROM expression;
    TO expression;
    STEP expression;
END

domain ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
name ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
object_name ::= [ [A-Z|a-z|_] [A-Z|a-z|_|0-9]*:: ]* [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
expression ::= Expression
```

See also: [Expression](expression.md)

## GLOBAL CURRENT() RETURNS Long

Returns a current available value of sequence.

## GLOBAL SET_CURRENT(Long) RETURNS Void

Sets a current available value of sequence.

## GLOBAL NEXT() RETURNS Long

Returns a current available value then sets a current available value add by STEP value.

A sequence belongs to no transaction: a rollback does not give a number back, and two
transactions never draw the same one. Once the transaction that drew it has committed, no
later server draws it either, however this one ended (1.1.0; with `MEMORY/JOURNAL: FALSE` a
machine that stops is not covered). Until then a server that is killed may take the number
with it, and the next one hands it out again: so do not act on a number outside the store --
print it, send it -- before the commit. A number that was rolled back is as good as one that
was committed, unless the disk refused to take it: a rollback has nobody to tell.

A store that has a sequence twice, which a machine's clock set back under a release before
1.2.1 made, goes on from the number that went furthest (1.2.3). What the two had both given
out before is in the tables twice already, and a `TRUNCATE` counts the rows that share a
`UNIQUE` key for it.

## GLOBAL BACK() RETURNS Long

Returns a current available value then sets a current available value subtract by STEP value.

## GLOBAL RESET() RETURNS Void

Sets a current available value of sequence to FROM value.

## Example

```parsi
SEQUENCE human_resources::employees_id_sequence
BEGIN
    FROM 1;
    TO Long::MAX;
    STEP 1;
END

DECLARE employee_id AS Long = human_resources::employees_id_sequence::NEXT();
```
