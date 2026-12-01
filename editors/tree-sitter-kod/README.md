# tree-sitter-kod

Tree-sitter grammar for the Kod language. Editor-grade parsing — good enough
for syntax highlighting, code folding, and structural navigation. The Kod
self-hosted parser remains the source of truth for everything semantic.

It lives in the Kod repository, `editors/tree-sitter-kod/` (until 2026-12
in a repository of its own), so that it changes with the language.

## Build & test

```sh
tree-sitter generate
tree-sitter test
tree-sitter parse path/to/file.kod
```

## Editor integration

The `tree-sitter` block in `package.json` points editors at the right
highlight query. For Zed, Neovim, Helix, etc. the standard parser-discovery
flow picks the grammar up; see your editor's tree-sitter docs.

## Coverage notes

The grammar follows `stdlib/kod/lexing.kod` and `stdlib/kod/parsing.kod`.
Every tracked `.kod` file in the repository parses without an error node,
except fixtures that are meant not to parse.

Newlines end statements, declarations, struct fields and match arms, as
in Kod: a newline is a token where something can end, and whitespace
elsewhere (inside brackets, after an operator). There is no external
scanner.

Simplifications, to keep `src/parser.c` under 500 KB:

- A match arm's pattern is parsed as an expression (`.V(a, b)` is a call on
  an implicit variant, `.A | .B` a binary `|`). An arm that shares its
  line with the arm before it (`{ Some(v) -> v  none -> 0 }`) can only
  start with `else`, `none`, an integer or `Name(...)`.
- `|`, `^`, `&`, `<<` and `>>` share one precedence level, as do `and` and
  `or` (which Kod doesn't let mix without parentheses).
- `"""..."""`, raw `r"..."` and bytes `b"..."` strings are single
  `string_literal` tokens (no escape nodes inside).
- An `if` is an `if_expression`, as a statement too (in an
  `expression_statement`); its `else` must follow the `}` on the same line.
