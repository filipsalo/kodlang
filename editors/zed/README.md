# Kod for Zed

Zed extension for the Kod language:

- Highlighting, bracket and indent rules and the outline, from the
  tree-sitter grammar in `../tree-sitter-kod/`.
- Errors as you type, hover, go to definition, completion, signature help,
  inlay hints and formatting, from the language server `kod lsp`
  (`tools/lsp.kod`).
- Semantic tokens: names colored by what they are, `mut` ones underlined
  (`languages/kod/semantic_token_rules.json`). Zed asks for them only with
  `"semantic_tokens": "combined"` in the language's settings.
- Signature help opens by itself, as a call is typed, only with
  `"auto_signature_help": true` in Zed's settings; otherwise it's the
  "editor: show signature help" command.
- A ▶ beside `func main` and each `test` block, which runs `kod run` or
  `kod test` on that test alone, or on the whole file
  (`languages/kod/runnables.scm` and `tasks.json`).

## Install

1. Put the checkout's `kod` on your `PATH` (docs/install.md, "Using kod in
   other projects"). The extension starts `kod lsp` with it, which builds the
   server when the checkout changed.
2. In Zed, run **zed: install dev extension** and pick this directory. Zed
   checks out the grammar at the commit `extension.toml` names, from the
   checkout `extension.toml` names (a `file://` URL: change it if your
   checkout is elsewhere), and compiles it.

A `kod-lsp` entry under `lsp` in Zed's settings overrides the command; remove
one that names `build/apps/lsp/lsp`, which only works in the checkout.

## Changing the grammar

`languages/kod/highlights.scm` is a copy of the grammar's
`queries/highlights.scm` and the gates check that they are the same. After a
commit that changes the grammar, set `commit` in `extension.toml` to it and
reinstall the extension (**zed: rebuild dev extension** may not pick up a new
grammar commit).
