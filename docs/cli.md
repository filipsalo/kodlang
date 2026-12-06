---
icon: lucide/terminal
---

# CLI reference

The CLI is `kod`, the native tool `build/apps/kod/kod` (built from `tools/kod.kod`). Run it as `./kod ...` from the repository root: `./kod` is a link there to that tool, and started through it the tool first refreshes the toolchain with `make` (step 1 below). Build it once with `make kod` (see [Install](install.md)); until then `./kod` fails with the shell's `no such file or directory`. From another directory it works on the project there, with the checkout's toolchain and standard library ([Using kod in other projects](install.md#using-kod-in-other-projects)).

## Public commands

### `kod build [-o PATH] <file>`

Compile a Kod source file to a native ARM64 binary.

```shell
./kod build hello.kod
./build/apps/hello/hello
```

In a project outside the checkout the program is also written to the
working directory, named after the file: `kod build cmd/server.kod` writes
`./server`. `-o PATH` writes it to `PATH` instead (relative to the working
directory), in the checkout too. The program is written beside `PATH` and
renamed into place, so one that is running is replaced whole; its directory
is made if it is missing. A directory at `PATH` is an error.

Build pipeline:

1. Refresh the toolchain, when started any way but by the tool's own path `build/apps/kod/kod` (through `./kod`, or a link on `PATH`; the checkout is found by following the links to the executable): under a lock on `build/.toolchain.lock`, `make -s -q stage1 kod` checks it (a few milliseconds), and when the compiler, the C runtime, an always-linked stdlib module or the tool itself changed, `make -s stage1 kod` rebuilds it, its output on stderr, and the freshly built tool takes over with the same arguments. An outer make's `MAKEFLAGS`, `MFLAGS` and `MAKELEVEL` are not passed on. If the rebuild fails, `kod` prints `kod: failed to rebuild the toolchain` and exits with make's status; when `make` is not installed, the step is skipped. Invoking `build/apps/kod/kod` directly, as the tests do, skips it.
2. Parse the entry and walk its transitive imports. A missing entry file (`path:1:1: error: no such file`) or a missing import (`importer:line:col: error: no such module ...`) is an error. Then read the comment lines at the top of each module for the C files, link arguments and required files it declares ([Link inputs](modules.md#link-inputs)); a mistake in them, or a required file that isn't there, stops the build before anything is compiled.
3. Compile each module that isn't prebuilt in `build/stage0/` to a `.o` with `sh_kodc _compile`, as many at a time as the machine has cores (`tasks.cores()`); if any fails, the errors shown are those of the first that fails in import order, the entry first, and nothing more is built. Then compile each C file the modules name, once, unless `build/cache/` has its object: a compile writes a dependency file (`-MMD`), and the object is named by a SHA-256 of the compile's command (`CC`, the flags, the file's path), the file's text and the path and text of each header it included that isn't a system header (and of the SDK's `SDKSettings.json`, which clang lists). So editing the file, a header of the project or the runtime's, or the flags, or another SDK, compiles it again; a new compiler of the same name does not (`make clean-apps` empties the cache). A module compiled before is taken from `build/cache/` instead: its object there is named by a SHA-256 of `sh_kodc`, the module's path, and the path and text of each module it loads (what it imports, directly or not, and the `STAGE0_KOD` modules), which is all its object depends on. So an unchanged module isn't compiled again, whichever program it's in. Only modules named by a relative path, inside the project, are kept there. A failing module's errors follow those in the declarations of the modules it loads, such as an import that names no file, an unknown return type, a field declared twice or a parse error, since its own may be only their cascades.
4. Generate and assemble the `_main` runtime shim that calls the user's `main`.
5. Link everything against the prebuilt `build/stage0/` objects with the `LINK` command of `link.cfg` (`clang`, see [Self-hosting](self-hosting.md)), followed by the arguments the modules give with `kod:link`. The driver reads `link.cfg`, and `link.local.cfg` if there is one, from the checkout.

Step 1 happens only through `./kod`; the tool runs steps 2–5 however it is started.

A syntax error is reported once: the parser skips the rest of the statement, struct
field, parameter or declaration it is in, and carries on with the next, so a later
mistake is still found. A missing `,` between parameters, or a missing `:` before a
field's type, is taken as written. Type errors inside a declaration (a function, a type,
a constant) that has a syntax error aren't reported, since they may come from what the
parser skipped; the other declarations are checked as usual.

On a terminal, errors are coloured: the location and message in bold, `error:` and
the caret under the column in red. Set `NO_COLOR` to any non-empty value, or
`TERM=dumb`, to turn colour off. When stderr is a file or a pipe there is none.

### `kod run <file>`

`kod build` + execute. Arguments after the file are passed to the program.

```shell
./kod run hello.kod
```

`kod` replaces itself with the program (`execvp`), so the program has your terminal. Its stdin, stdout and stderr are yours, its output appears as it is written, and its exit status, or the signal that killed it, is what your shell sees. (stdout is block-buffered when it is not a terminal; call `io.flush_stdout()` where the order of the two streams matters; a panic flushes it before its message.) If the program cannot be executed, `kod` says so and exits 127.

A file without `func main` is an error, `day4.kod: error: no `main` function to run`,
which points to `kod test` when the file has tests.

### `kod test <path> [--name NAME]`

Run `test "..." { ... }` blocks. Path can be a file or a directory.
`--name NAME` runs only the tests named `NAME` (see [Testing](testing.md#one-test-by-name)).

- File: builds the file + all transitively-imported modules that contain tests, runs everything in one binary, prints a rolled-up summary.
- Directory: walks for `*_test.kod` and builds them all into one program, with no temporary module, so two test files may share a file name. A file with a path component below the directory that starts with `.` (worktrees under `.claude/`, editor files) and a `build` directory directly below it are skipped; a `*_test.kod` that cannot be read (a link to nothing) stops the run. `kod test <file>` takes the file named, whatever its path.

```shell
./kod test stdlib/map_test.kod
./kod test stdlib            # everything under stdlib/
./kod test .                 # everything in the project
./kod test stdlib/map_test.kod --name "map lookup hits"
```

Both replace `kod` with the test binary, as `kod run` does with a program: its output appears as it is written and its exit status is `kod`'s. The test reporter flushes stdout around every result line and before a failure's detail goes to stderr, so the `ok`/`FAIL` lines and the `assertion failed` detail stay in order on a pipe or in a CI log too; output a test prints itself is flushed with them.

See [Testing](testing.md) for the syntax.

### `kod check <file>`

Run the full compile pipeline through codegen, report errors, but write no artifacts and skip the link step. Exits non-zero on any error. It also checks the link directives at the top of each module (see [Link inputs](modules.md#link-inputs)), but compiles no C file and does not look for a `kod:require` file. An error already shown for one module isn't shown again for another.

```shell
./kod check src/foo.kod
```

### `kod fmt <path>...`

Format Kod source files in place: each path is a `.kod` file or a directory,
whose `.kod` files are formatted at any depth (directories whose names start
with `.`, and `build/`, are skipped). Each file that changes is printed. With
`--check` nothing is written: the files that would change are printed, and the
exit status is 1 if there are any.

```shell
./kod fmt stdlib/json.kod tools
./kod fmt --check .
```

A file with a syntax error is left as it is; its errors are printed and the
exit status is 1. The files are formatted on every core (`spawn worker`,
[Tasks](tasks.md#workers)), and named in the order of their paths. `kod fmt` needs no build: it runs anywhere, not only in the
repository root.

The formatter keeps the line breaks it is given; it only reorders import lines
and adds blank lines between declarations, as below. It decides everything
else:

- **Indentation** is four spaces per level. A line is one level deeper than
  the line that opened the innermost bracket (`(`, `[` or `{`) still open at
  its start; a line that starts by closing brackets is at the level of the
  line that opened the last of them.
- **Spaces** separate tokens, one each, except: none after `(` and `[`, and
  none before `)`, `]`, `,` and `?`; none around `.`, `..` and `...`; none
  before `(` or `[` that follows a name, a literal or a closing bracket (a
  call or an index), nor in `func(`; none before `:` and one after, except
  after a `:name` shorthand argument; none after a prefix `-`; none in `{}`.
  A `.` that starts an implicit variant (`= .Red`) has a space before it.
- A **comment** at the end of a line keeps the space before it.
- Inside a `{ … }` that closes on the same line, a gap of two or more spaces
  stays two, so the arms of a one-line `match` stay apart.
- **Blank lines**: at most one in a row, none at the start or the end of the
  file and none before a line that closes a bracket. The file ends with one
  newline, and no line has trailing spaces or tabs.
- A **top-level declaration** that follows one spanning several lines (a
  function, a type, a test) has a blank line before it, or before the comments
  just above it.
- **Imports** are sorted in each group of import lines with no blank line
  between: the standard library's first, then those whose path starts with
  `./`, each by path, and imports of one path in the order they were. A
  comment line between two imports moves with the one below it; one above a
  group stays where it is.
- The **last import** has a blank line after it, or the comments just below it
  do: comment lines followed by code take the blank line above them.
- A **list** whose closing bracket starts a line ends with a comma: the
  arguments or parameters of a call or a `func`, and an array literal.
- A **multi-line string**'s lines move with the line it starts on, so its
  value stays the same (see [multi-line strings](strings.md#multi-line-strings)).

Formatting a formatted file changes nothing.

### `kod lsp`

Run the language server, `tools/lsp.kod`, which an editor starts and talks to
over stdin and stdout ([Editors](install.md#editors)). It brings the toolchain
up to date as the other commands do, then builds the server into
`build/apps/lsp/lsp` in the checkout when that is out of date (from the cache,
some 0.1 s, when nothing changed), and becomes it, in the checkout, wherever it
was started. Anything the build prints goes to stderr, which editors log, as
stdout is the server's.

The server compiles each open file as `kod check` would, with the standard
library from the checkout and the file's `import "./name"` modules from beside
it. From that it gives:

- **Errors** as you type, a quarter of a second after the last key.
- **Warnings**, shown faded, for a `let`, `mut`, `for` variable or name a
  pattern binds that is never used, and for an import (or a name it brings
  in, `import "x" { name }`) that the file never uses. A name starting with
  `_` is meant to be unused and gets none, and so does a parameter, which a
  function may have to take. These aren't compile errors: `kod build`
  doesn't report them.
- **Hover**: the type of a name, a declaration with its doc comment, or a
  function's or method's signature and doc comment, `str`'s and arrays' methods
  included. A signature is shown as declared, on one line: with its type
  parameters and defaults (`func sort.sorted_by_key[T, K](anon xs: [T], key:
  func(T) -> K) -> [T]`).
- **Go to definition** of a function, method, type or field.
- **Completion** after `.` (a value's methods and fields, a module's
  functions); after a `.` that starts a value or pattern, the variants of
  the enum expected there (the matched value's in a `match` arm or after
  `is`, a written type's in `let c: Color = .`, else every enum the file
  sees); in a call, the labels of the parameters not given yet (`to: `);
  and of the file's top-level names, its imports and types, and the locals
  declared before the cursor in its function. A function or method comes
  with its signature beside its name.
- **Signature help**: typing a call shows the function's parameters, with
  the one being typed marked, by its label once one is written (`to: `) and
  by position before that; in an f-string's `{…}`, the call there.
- **Inlay hints**: the type of each `let` or `mut` without one written, and
  of a `for` loop's variable, after its name (`let n: int64 = len(xs)`). A
  tuple's names (`let (a, b) = ...`) get none.
- **Formatting**: the file as `kod fmt` would write it; a file with a syntax
  error is left as it is.
- **Quick fixes** for the warnings: *Remove unused import* (or the unused
  name from an `import "x" { ... }`, and the line with it when it was the
  only one), and *Prefix with `_`* for a local that is never used. For an
  unknown name `x` used as `x.f`, where the standard library has a module
  `x` (`stdlib/x.kod`, or deeper, as `net/http` is `http`): *Import "x"*,
  added among the file's other standard library imports in order.
- **Quick fix** *Add missing arms*, on a `match` that doesn't cover every
  case: an arm for each case it lacks (`.Green`, `.Blue(level)` with the
  variant's field names, `none`, `Err(e)`, ...), before its closing `}`, with
  `{}` as the body in a `match` statement and `panic("not done")` in a `match`
  that gives a value.
- **Highlights, references and rename.** Of a local (a `let`, `mut`, `for`
  variable, parameter or name a pattern binds): its declaration and every use
  of that binding in the file, not of another of the same name that hides it
  or that it hides. Of a function, method, type, field, enum variant or
  module-level `let`/`mut`: its declaration and every use in the project's files (see
  symbols below) that has its name and imports its module, directly or not,
  compiled to tell it from another of the same name; a highlight looks in the
  open file only. A method is told by its receiver's type; where that isn't
  known and several types have a method of the name, rename refuses and says
  where. Rename also refuses a declaration outside the project (the standard
  library's, in another project) and a new name that isn't an identifier or
  is a keyword. A variant is told by its enum, as the compiler resolves it:
  `.Red` by the type expected there or the value it is matched against,
  `Color.Red` by its name, so another enum's `Red` stays apart.
- **Semantic tokens**: what each name is, as the compiler sees it, so an
  editor can color them apart where the grammar can't: `namespace` (an
  import), `type`, `struct`, `enum`, `interface`, `parameter`, `variable`
  (a local or a module-level `let`/`mut`), `property` (a field), `enumMember`,
  `function`, `method`, with the modifiers `declaration`, `readonly` (a
  `let`), `mutable` (a `mut`) and `defaultLibrary` (a primitive type such as
  `int64`). Names in an f-string's `{...}` count.
- **Symbols across the project**: the functions, methods, types, enum
  variants and module-level `let`s and `mut`s of every `.kod` file in the
  editor's folder, by name (the letters typed, in order, in any case). When
  the folder is a git repository's root, the files are those git tracks or
  would (`git ls-files --cached --others --exclude-standard`); otherwise every
  `.kod` file below it but in dot-directories, `build/` and `.kod-build/`. A
  file is parsed again only when it changed.

## Build outputs

| Path | Description |
|------|-------------|
| `build/stage0/` | The objects `sh_kodc`, `kod` and every app share: the C files and Kod modules `link.cfg` lists as `RUNTIME_C` and `STAGE0_KOD` (`arena.o`, `rc.o`, `runtime.o`, `_<name>.o`; see [Self-hosting](self-hosting.md#build-chain)) and the compiler library the two tools link. |
| `build/stage1/` | The self-hosted compiler `sh_kodc` and the objects it is linked from (`kodc.{s,o}`, `runtime_main.{s,o}`). |
| `build/apps/<stem>/` | The final executable, `<stem>` (or `<stem>_test` for `kod test`). `<stem>` is the entry's file name without `.kod`; for `kod test <dir>` it is the directory with every byte outside letters, digits, `_` and `-` replaced by `_` (its last 200 bytes, when it is longer), then `_tests`. A file whose name without `.kod` is empty, `.` or `..` has no program name and is refused. An entry named `kod` or `lsp` (other than `tools/kod.kod` and `tools/lsp.kod`, however they are spelled) is refused, because its executable would replace the tool. So is one whose directory the volume takes for the tool's, such as `KOD` on a case-insensitive volume. |
| `build/apps/<stem>/<stem>.obj/` | The program's objects, in a tree that mirrors the source tree: each module's `.o` (`lib/json.kod` is `<stem>.obj/lib/json.kod.o`), with its `.s` beside it only when `KOD_ASM_TEXT` is set or link.cfg's `AS` is another assembler and the module was compiled rather than taken from the cache, the object of each C file a module names (`<stem>.obj/lib/json.c.o`) and the `_main` shim (`<entry>.main.{s,o}`, or `<first entry>.testmain.{s,o}` for tests). So `json` and `./json`, or `a/util` and `b/util`, are different objects. |

| `build/cache/` | Module and C objects by key (step 3), `<sha256>.o`; for each C compile the headers it included, `<sha256>.deps`; and for each module text, under the SHA-256 of the text, what step 2 reads from it (the modules it imports, and whether it has tests), `<sha256>.imports`, so an unchanged module isn't parsed again. Rebuilding `sh_kodc` empties it, since every module key names the compiler (and the parser changes only with it). |

In a project outside the checkout, what is under `build/apps/` above goes to
the project's `.kod-build/apps/` instead, and `kod build` copies the program
to the working directory (or `-o PATH`); the cache is the checkout's.

`make clean-apps` (which also empties `build/cache/`), `make clean-stage1`, `make clean` give scoped cleanup.

## Internal / debug commands

These exist for the build and for debugging. Their shape may change: `sh_kodc` has the internal subcommands `_compile`, `_emit-runtime-main` and `_emit-test-runtime-main`.
