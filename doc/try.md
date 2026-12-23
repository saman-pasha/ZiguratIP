# TRY CATCH Clause

## Syntax

```ebnf
TRY BEGIN
    [parsi_clause]*
END CATCH variable AS Exception BEGIN
    [parsi_clause]*
END

THROW [Int|String|Exception];

variable ::= [A-Z|a-z|_] [A-Z|a-z|_|0-9]*
parsi_clause ::= Parsi Clauses
```

See also: [Parsi Clauses](parsi.md)

An exception has a `code()` and a `message()`. The engine's own that a procedure may
want to tell apart:

| code | |
|---|---|
| 1063 | `unique key`: another row has it. The write left nothing, and the transaction goes on |
| 9391 | another transaction was quicker: roll back, and try again ([Concurrency](concurrency.md)) |
| 9390 | anything else of the store's, `lock wait timeout` among it |

## Example

```parsi
TRY BEGIN
    INSERT INTO human_resources::employees VALUES (1, 'pitarugi');
END CATCH ex AS Exception BEGIN
    IF ex.code() == 1063 BEGIN
        INSERT INTO log_table VALUES (Timestamp::now(), ex.message());
    END ELSE BEGIN
        THROW ex;
    END
END
```
