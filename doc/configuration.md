# Configuration

ziguratip searches for configuration file named ziguratip.conf as order, --config "path_to/ziguratip.conf" command line argument, $ZIGURATIP_HOME/etc/ziguratip.conf environment variable, $HOME/ZiguratIP/etc/ziguratip.conf folder in current user home directory, /etc/ZiguratIP/ziguratip.conf in UNIXs or %PROGRAMDATA%/ZiguratIP/ziguratip.conf in Windows.

## LOCALE

The locale facility includes internationalization support for character classification and string collation, numeric, monetary, and date/time formatting and parsing, and message retrieval. Locale settings control the behavior of stream I/O, and other components of the ZiguratIP project. [Available locales](locales.md).

## HOME_PATH

The path of the ZiguratIP home directory. If is not specified, ziguratip searches for home folder as order, $ZIGURATIP_HOME enviroment variable, $HOME/ZiguratIP folder in current user home directory.

## CATALOG_PATH

Explicitly defined the path of the ZiguratIP catalog directory.

## RESET_MODE

Boolean config for reset the whole data stored in ZiguratIP data directory at start of process.

## TRACE_MODE

Boolean config that enables tracing on ziguratip transactions and client calls.

## LIBRARY/CACHE_MODE

How long the server keeps a compiled object it has opened. Three values:

- `GLOBAL`, the default: as long as the process runs. An object compiled again is
  ignored until the server restarts.
- `LOCAL`: as long as the worker thread that opened it, which is the process's
  life too, with a table of its own for each thread and no lock to take.
- `NONE`: until the transaction that called it has ended -- or sooner, after a call
  that left the transaction nothing to commit. An object compiled again is what
  the next transaction gets, which is what you want while developing. One that a
  model in the pool came from stays open while the model is held
  (`Library/modelpool.hpp`).

## TRANSACTION/MODE

Two values: AUTOCOMMIT, NON-AUTOCOMMIT allowed for this config for enbaling a commit after each Remote Procedure Call.

## TRANSACTION/ISOLATION_LEVEL

Allowed values: READ-UNCOMMITTED, READ-COMMITTED, REPEATABLE-READ, SNAPSHOT, SERIALIZABLE specifies default SQL-92 transaction isolation level standard.

## PARSER/TRACE_MODE

Enables tracing parser Decision Tree and Abstract Syntax Tree during parsing [Parsi Server Side Programming Language](parsi.md) code.

## PARSER/PATTERNS_FILE

Explicitly specifies path to parser patterns file. As default is ZIGURATIP_HOME/etc/patterns.conf.

## COMPILER/CPP

Defines path to c++ compiler. Default value is c++.

## COMPILER/CPP_FLAGS

Defines flags for compiling libraries. Default value is -Wall -std=c++17 -fPIC -O3, which is what every shipped `ziguratip-*.conf` carries.

## COMPILER/LD_FLAGS

Defines flags for building and linking libraries. Default value is -shared.

## COMPILER/INCLUDE_PATH

Defines path where the ZiguratIP headers are. Default value is ZIGURATIP_HOME/include.

## COMPILER/OBJ_PATH

Defines path where c++ object files xxx.o should stored. Default value is ZIGURATIP_HOME/obj.

## COMPILER/LIB_PATH

Defines path where the ZiguratIP libraries are. Default value is ZIGURATIP_HOME/lib.

## COMPILER/TMP_PATH

Define path to TEMP folder. Default value is ZIGURATIP_HOME/tmp.

## COMPILER/LD_PATH

Defines path where user headers and libraries should stored. Default value is ZIGURATIP_HOME/ld.

## COMPILER/TRACE_MODE

Enables tracing c++ header and implementation files and commands to produce them.

## MEMORY/PAGE_SIZE

Bytes per page of a NEW store: a multiple of 16, at most 65536, which is also
the default (8192 before 1.0.0). `MEMORY/BLOCK_SIZE` and
`MEMORY/MEMORY_PAGE_SIZE` are older names for it. NOTICE: max row size
computes as PAGE_SIZE - 96.

A store keeps its own page in `data/pagesize`, written at its first open, and
opens at that page whatever the setting says later; the startup line
`Memory page size:` names both when they differ. A store older than that file
was made at the PAGE_SIZE of its day (8192 unless it was changed): it opens,
and is marked, under 8192, and is refused under any other page until its page
is written into `data/pagesize` by hand. Opened at a page it was not written
at, a store would be rewritten, not read.

## MEMORY/STORE_IO

`MAP` (the default) maps the store's two files into memory; `FILE` reads and writes them
through a buffer, slower, with no journal. Under `FILE`, or `MAP` with `JOURNAL: FALSE`, a
write or a sync that the disk has refused is one for good: no commit says yes from then on,
and the next start has the store as a killed server leaves it. A full disk is met before it
comes to that, as a row there is no room for; and a start whose files have less of the disk
than they are long -- the last server was killed as they grew, or they are a sparse copy -- is
refused where the disk has not the rest (1.2.3).

## MEMORY/JOURNAL

`TRUE` (the default with `STORE_IO: MAP`): a commit is written to `data/journal` and synced
there, and the store's files are written from memory when 64 MB have gathered. The next
start writes what the journal holds into them, whether the server was killed or its machine
stopped, and has the store as it was at the last commit. On macOS a sync puts the writes in
order and does not wait for the drive: a Mac that loses its power has a whole store, and may
have lost the last commits before the cut. The journal is part of the store: copy `data/`
whole, with the server stopped.

`FALSE` writes the files in place, as before 1.1.0. A machine that stops may then leave an
index in pieces, which `TRUNCATE` puts right. A journal that is there is written into the
files first, so one start with `FALSE` is also the way back to a release before 1.1.0, which
refuses a store whose journal is not empty.

`data/byteorder.bin` says `JOURNAL` while the journal holds what the files do not have. A
store is refused where the files do not go together, and the message says what to do: the
journal is gone; one of `hexmap` and `data` is gone while the other has bytes; or the files
are not of the moment the journal goes on from, as a backup's are that was put back beside a
journal of later (put its own journal back too, or remove the journal if the backup was made
of a server that had stopped cleanly). Without the memory for an image of the
files -- the kernel counts every page that may be written, `vm.overcommit_memory` 2 -- the
store is opened as with `FALSE`, and a warning on the server's stderr says so.

In the environment, `ZIGURATIP_JOURNAL=0` says `FALSE`, and `ZIGURATIP_JOURNAL_LIMIT` how
many bytes gather, 65536 at the least.

## SERVER/TYPE

Defines type of DBMS server, TCP or IPC (UNIXs only).

## SERVER/PATH

Defines path of IPC type server.

## SERVER/PORT

Defines port number of TCP type server. Default is 2160 like ZIGO.

## SERVER/BACKLOG

How many connections the kernel will hold waiting to be accepted. Beyond it a
client is refused at connect time.

## SERVER/POOL_SIZE

Worker threads, and so **the most clients that can be connected to the binary
port at once**.

This is not a throughput setting to be tuned later. A connection holds one of
these threads for its whole life — the transaction *is* the connection, see
[transaction.md](transaction.md) — so `POOL_SIZE` is a hard limit on how many
clients the server will talk to. Connections past it are not refused: they sit
in the accept queue with no greeting until a thread frees, which the client can
only see as its own socket timing out. Nothing appears in the server log.

So set it above the number of clients you expect to be connected at the same
time, not the number of requests per second. It ships as 32.

## SERVER/TIMEOUT

Defines timeout of idle or half-closed state connections.

## SERVER/TLS_MODE

Requires every client of the binary protocol to present a certificate the
SECURITY authority issued, and encrypts the connection. TCP only. A server told
to be secure that cannot read its certificate refuses to start rather than
listening in the clear. See [security.md](security.md).

## SECURITY/CERTIFICATE_PATH

Where the certificate files live. A bare file name in the settings below is
looked for here; an absolute path is taken as given. Defaults to
ZIGURATIP_HOME/etc/cert.

## SECURITY/CERTIFICATE

This installation's own certificate, presented by both servers and issued by
the authority below.

## SECURITY/PRIVATE_KEY

The key that certificate belongs to.

## SECURITY/PRIVATE_KEY_CIPHER

Its pass phrase, if the key file is encrypted. Empty otherwise.

## SECURITY/AUTHORITY

The certificate that must have signed a peer's, and so the whole of who may
connect. Both servers and the connector name the same one.

## SECURITY/PERMISSIONS_MODE

TRUE keys what a connection may reach on the certificate that opened it: the
subject has to be registered in USERS_PATH, and every table and procedure the
request touches has to be covered by a permission the issuer wrote into that
certificate. FALSE, the default, leaves the connection encrypted and
authenticated but enforces nothing beyond that. See
[security.md](security.md#permissions).

## SECURITY/USERS_PATH

The directory of subjects that may connect: one file per subject, named after
it. Managed with `ca put`, `ca off` and `ca users`. Defaults to
ZIGURATIP_HOME/etc/users. Read only when PERMISSIONS_MODE is TRUE.

## HTTP/PORT

Defines the port number of HTTP Server. Maybe 80 or 2190 like zigo.

## HTTP/BACKLOG

Defines limit the number of concurrent client connections or sessions.

## HTTP/TIMEOUT

Defines timeout of idle or half-closed state connections.

## HTTP/BLOCKING_MODE

Enables persistent connection or keep-alive.

## HTTP/ASYNCHRONOUS_MODE

Enables pipelining.

## HTTP/TLS_MODE

The same as SERVER/TLS_MODE, for Zeytun: OpenSSL's TLS 1.2 and 1.3, ECDHE and
authenticated ciphers only, static RSA refused, so a browser can speak it. HTTPS is
answered on HTTP/PORT; nothing listens on 443 unless that is the port.

## HTTP/TLS_CLIENT_AUTH

Whether a visitor must present a certificate: `REQUIRED` (the default), `OPTIONAL` or
`NONE`. A browser has none to present, so a port meant for browsers wants `NONE`.

## HTTP/MAX_URL_LENGTH

Limits the maximum of characters allowed in URL. Default is 8,000.

## HTTP/MAX_HEADERS_LENGTH

Limits the maximum of characters allowed in headers sent by client. Default is 16,000.

## HTTP/MAX_CONTENT_LENGTH

Limits the maximum of characters allowed in data sent by client. Default is 8,388,608 (8 MB):
a whole body is held in memory, once for each worker that is reading one.

## HTTP/MIME_FILE

Explicitly specifies path to mime definitions file. As default is ZIGURATIP_HOME/etc/mime.conf.
