# `sqlitex-shell`

A standalone, cross-platform C++23 command-line SQLite shell built on
`sqlitex::sqlitex` with zero external dependencies. Runs natively on **Linux**,
**macOS**, and **Windows**.

## Features

- **Native interactive terminal**: UTF-8 + Unicode display-width line editing
  (East-Asian wide characters and zero-width combining marks), persistent
  command history, live `Tab` completion (dot-commands, subcommands, SQL
  keywords, and database tables/views/columns), ANSI SQL syntax highlighting,
  and signal-safe `Ctrl-C` query cancellation.
- **Execution plan & query diagnostics**: `.eqp`, `.explain`, and
  `.plan [--analyze]` with indented ASCII `QUERY PLAN` trees, VDBE bytecode
  inspection, and `Statement::scanstatus(Complex)` runtime loop/row/cycle
  counters + VM status summaries.
- **Structured output formats**: `table` (bounded-memory sampling with Unicode
  alignment), `csv` (RFC 4180), and `json` (UTF-8 JSON Lines, one object per
  result set).
- **I/O, backup, import & dump**: `.output`, `.once`, `.backup`, `.restore`,
  `.read`, `.dump`, and RFC 4180 `.import`.
- **Automation-friendly**: non-TTY/piped execution emits no banner or prompts,
  writes query data to `stdout` and diagnostics/stats/timings to `stderr`,
  stops on the first error, and returns a nonzero exit code.
- **CloudSQLite (bcVFS) support**: optional `.bcv` subcommands when built with
  `SQLITEX_BCVFS=ON`.

---

## Building & Installing

`sqlitex-shell` is built and installed by default for top-level `sqlitex`
builds (`SQLITEX_BUILD_SHELL=ON`).

```bash
# Minimal build (SQLite + sqlitex-shell only, zero external dependencies)
cmake --preset minimal
cmake --build --preset minimal --target sqlitex-shell --parallel

# Or full Release build (includes CloudSQLite/bcVFS if curl + openssl are installed)
cmake --preset release
cmake --build --preset release --target sqlitex-shell --parallel

# Install to a prefix
cmake --install build/release --prefix /usr/local
```

When `sqlitex` is consumed as a CMake subproject (`FetchContent` /
`add_subdirectory`), `SQLITEX_BUILD_SHELL` defaults to `OFF` so library-only
consumers are unaffected.

---

## Usage

```text
sqlitex-shell [options] [database [SQL]]
```

- If `database` is omitted, an in-memory (`:memory:`) database is opened.
- If `database` is a file path, it is opened read-write (creating it if
  missing) unless `--readonly` is specified.
- If `SQL` or `-c`/`--command` is given, the shell executes the SQL and exits.
- Otherwise, the shell reads from `stdin` (interactive REPL when `stdin` and
  `stdout` are terminals; quiet batch mode when piped/redirected).

### Quick Examples

```bash
# Interactive session against an in-memory database
sqlitex-shell

# Open or create a file database
sqlitex-shell app.db

# One-liner queries
sqlitex-shell -c "SELECT 1 + 1 AS sum"
sqlitex-shell --mode json -c "SELECT 1 AS a, 'hello' AS b"
sqlitex-shell --readonly --mode csv --headers off app.db "SELECT * FROM users"

# Execute with query plan and runtime scanstatus statistics
sqlitex-shell --eqp stats app.db "SELECT * FROM users WHERE name = 'Alice'"

# Piped / scripted batch execution
sqlitex-shell --mode json app.db < query.sql
```

---

## CLI Options & Environment Variables

| Option | Description |
|--------|-------------|
| `-c`, `--command <SQL>` | Execute SQL and exit (repeatable; uses `:memory:` if no database path is given) |
| `-m`, `--mode <mode>` | Output mode: `table` (default), `csv`, or `json` |
| `--headers <on\|off>` | Show column headers in `table` and `csv` modes (default: `on`) |
| `--timer` | Print wall-clock execution time for each statement to `stderr` |
| `--eqp <mode>` | Automatic execution plan mode: `off` (default), `on`, `full`, or `stats` |
| `--readonly` | Open the database in read-only mode |
| `--no-color` | Disable interactive ANSI syntax highlighting |
| `--no-history` | Disable loading and saving persistent history |
| `--history <path>` | Override the persistent history file path |
| `-h`, `--help` | Show usage help and exit |
| `-v`, `--version` | Show `sqlitex` and SQLite versions and exit |
| `--` | Stop parsing options (allows dash-prefixed database filenames) |

### Environment Variables

- `NO_COLOR`: when set (non-empty), disables ANSI syntax highlighting.
- `SQLITEX_HISTORY`: overrides the default history file path
  (`~/.sqlitex_history` on POSIX, `%USERPROFILE%\.sqlitex_history` on Windows).

---

## Interactive Terminal

When both `stdin` and `stdout` are connected to a terminal:

- **Editing**: Left/Right arrows, `Home`/`End` (`Ctrl-A`/`Ctrl-E`),
  `Backspace`/`Delete`, `Ctrl-K` (kill to end of line), `Ctrl-U` (clear line),
  and full UTF-8 + Unicode display width handling (East-Asian wide glyphs and
  combining marks).
- **History**: Up/Down arrows navigate in-session and persistent history
  (deduplicated consecutive entries, capped at 2,000 entries, flushed on exit).
- **Tab completion**: completes dot-commands (`.pl` -> `.plan`), subcommands
  (`.mode j` -> `.mode json`, `.eqp s` -> `.eqp stats`, `.bcv ` subcommands),
  SQL keywords, and live table, view, and column names from the open database.
- **Syntax highlighting**: highlights SQL keywords, strings, numbers, comments,
  and dot-commands using ANSI escape sequences (disable with `--no-color` or
  `NO_COLOR=1`).
- **Multiline SQL**: statements continue across lines (`   ...> `) until
  SQLite's statement-completion check (`sqlitex::complete`) sees a complete
  statement (properly handling strings, comments, and `CREATE TRIGGER ... END;`).
- **Cancellation (`Ctrl-C`)**: cancels the current input line at a prompt, or
  interrupts a running SQL query / online backup via a signal-safe flag without
  exiting the shell.

---

## Execution Plans & Query Diagnostics

`sqlitex-shell` includes built-in execution plan and runtime profiling tools
backed by `sqlitex::Statement::set_explain`, `Statement::scanstatus(Complex)`,
and `Statement::status(StmtStatusOp)`.

### `.plan [--analyze] <SQL>`

Inspect a single query's execution plan as an indented ASCII tree:

```sql
sqlitex> .plan SELECT * FROM items WHERE name = 'alpha'
QUERY PLAN
`--SEARCH items USING INDEX idx_items_name (name=?)
```

Add `--analyze` to execute the query and annotate each plan node with actual
runtime counters (`loops`, `rows`, `est`, `cycles`) plus a VM status summary:

```sql
sqlitex> .plan --analyze SELECT * FROM items WHERE name = 'alpha'
QUERY PLAN
`--SEARCH items USING INDEX idx_items_name (name=?) [loops=1, rows=1, est=10, cycles=...]
Stats: fullscan_steps=0, sort=0, autoindex=0, vm_steps=..., reprepares=0, run=1, filter_miss=0, filter_hit=0, memused=...
```

### `.eqp [off|on|full|stats]` and `--eqp <mode>`

Automatically display execution plans for every SQL statement executed:

| Mode | Behavior |
|------|----------|
| `off` | Disabled (default) |
| `on` | Print the `QUERY PLAN` tree before executing each statement |
| `full` | Print the `QUERY PLAN` tree and VDBE bytecode (`EXPLAIN`), then execute |
| `stats` | Execute the statement normally (`stdout`), then print the `scanstatus`-annotated `QUERY PLAN` tree and `Stats:` summary to `stderr` so `stdout` (`json`/`csv`) remains machine-parseable |

### `.explain [auto|on|off]`

Controls formatting of explicit `EXPLAIN` and `EXPLAIN QUERY PLAN` statements:

- `auto` (default): renders `EXPLAIN QUERY PLAN` as an indented `QUERY PLAN`
  tree and `EXPLAIN` as a table.
- `on`: always renders `EXPLAIN QUERY PLAN` as a tree.
- `off`: outputs raw SQLite columns in the active output mode (`table`, `csv`,
  or `json`).

---

## Dot-Commands Reference

Dot-commands are recognized at a fresh prompt or script line (not inside a
multiline SQL statement).

### Output & Formatting
- `.mode [table|csv|json]` — show or change output format
- `.headers [on|off]` — show or toggle column headers in `table` and `csv` modes
- `.timer [on|off]` — show or toggle per-statement execution timing (`stderr`)
- `.output [file|stdout]` — redirect query output to a file (or back to `stdout`)
- `.once <file>` — redirect only the next SQL query or `.dump` to `<file>`,
  then automatically revert to the previous output destination

### Execution Plans & Diagnostics
- `.eqp [off|on|full|stats]` — show or set automatic execution plan mode
- `.explain [auto|on|off]` — show or set `EXPLAIN` / `EXPLAIN QUERY PLAN` formatting
- `.plan [--analyze] <SQL>` — show indented `QUERY PLAN` tree (with `--analyze`,
  runs the query and prints `scanstatus` + VM status stats)

### Database & Schema Inspection
- `.open [--readonly] [--vfs <name>] [path]` — close current database and open
  another (defaults to `:memory:`)
- `.databases` — list attached databases (`PRAGMA database_list`)
- `.tables [pattern]` — list tables and views (optional SQL `LIKE` pattern)
- `.indexes [table]` — list indexes (optionally filtered to one table)
- `.schema [pattern]` — print `CREATE` DDL statements (optional SQL `LIKE` pattern)

### Import, Export, Backup & Scripts
- `.read <file>` — execute SQL statements and dot-commands from `<file>`
- `.dump [table]` — dump the database (or a single table) as an SQL transaction script
- `.import <file> <table>` — import an RFC 4180 CSV file into `<table>`
  (creates the table from the CSV header row if it does not exist)
- `.backup <file>` — online backup of the current `main` database to `<file>`
  using `sqlitex::Backup` (interruptible via `Ctrl-C`)
- `.restore <file>` — restore `<file>` into the current `main` database using
  `sqlitex::Backup` (interruptible via `Ctrl-C`)

### CloudSQLite (bcVFS)
Available when `sqlitex` is built with `SQLITEX_BCVFS=ON`:

- `.bcv init <dir> [vfs_name]` — initialize and register a bcVFS cache directory
- `.bcv attach <storage> <account> <container> [sas_or_key]` — attach a cloud container
- `.bcv detach <container>` — detach a container
- `.bcv poll <container>` — poll remote manifest updates
- `.bcv upload <container>` — upload local changes to cloud storage
- `.bcv revert <container>` — discard un-uploaded local changes
- `.bcv prefetch <container> <db>` — prefetch a cloud database into the cache
- `.bcv open <container> <db>` — open a database through the active bcVFS
- `.bcv vtab` — register bcVFS inspection virtual tables on the current connection
- `.bcv status` — display active bcVFS cache and container status

### Session Control
- `.help` — display dot-command help
- `.quit [code]` / `.exit [code]` — exit the shell with optional exit status `code`

---

## Output Format Details

- **`table`**: ASCII grid with Unicode display-width alignment. Buffers a
  bounded sample of initial rows to compute column widths, then streams
  remaining rows so large result sets do not exhaust memory. Control characters
  are escaped; invalid UTF-8 bytes are sanitized to U+FFFD (`?` / replacement).
  `NULL` renders as `NULL`; `BLOB` values render as `X'...'` hex.
- **`csv`**: RFC 4180 compliant quoting for commas, double quotes, and embedded
  newlines. `NULL` renders as an empty field; `BLOB` renders as `X'...'`. Each
  result set emits its own header row when headers are enabled.
- **`json`**: UTF-8 JSON Lines (one JSON object per result set):
  ```json
  {"columns":["id","name","data"],"rows":[[1,"Alice","X'DEADBEEF'"]]}
  ```
  Duplicate column names are preserved in order. `NULL` encodes as `null`;
  non-finite floating-point values (`NaN`, `±Infinity`) encode as `null`;
  `BLOB` values encode as `"X'...'"` hex strings.

---

## Scripting & Exit Codes

- `0`: all statements and dot-commands succeeded (or `.quit 0`).
- Nonzero: invalid CLI option, failed database open, SQL error, incomplete SQL
  at EOF, failed dot-command, I/O error, or `Ctrl-C` interruption (or custom
  code from `.quit <code>`).
- In non-interactive / piped mode, execution stops immediately on the first
  error so subsequent statements are not run.
- User SQL is never implicitly wrapped in a transaction.
