; Highlight queries for Kod. Editor color schemes pick these up via
; the standard tree-sitter highlight capture names. We tag at the
; semantic-subgroup level (@keyword.return vs @keyword.conditional,
; @function.method vs @function.call, @type.builtin vs @type) so a
; theme can give each its own shade — themes that don't distinguish
; the subgroups fall back to the parent (@keyword, @function, @type).

; ── Comments ───────────────────────────────────────────────────────
(line_comment) @comment

; ── Keywords by semantic role ──────────────────────────────────────
"func" @keyword.function
"return" @keyword.return

[
  "if"
  "else"
  "match"
] @keyword.conditional

[
  "for"
  "in"
] @keyword.repeat
(break_statement) @keyword.repeat
(continue_statement) @keyword.repeat

[
  "throw"
  "try"
  "must"
] @keyword.exception

"import" @keyword.import

[
  "struct"
  "enum"
  "interface"
  "type"
] @keyword.type

[
  "and"
  "or"
  "is"
] @keyword.operator

[
  "mut"
  "anon"
  "extern"
] @keyword.modifier

; Catch-all for the few keywords that don't fit a finer bucket.
[
  "let"
  "test"
  "assert"
] @keyword

; ── Operators & punctuation ────────────────────────────────────────
[
  "="
  "+="
  "+"
  "-"
  "*"
  "/"
  "%"
  "=="
  "!="
  "<"
  "<="
  ">"
  ">="
] @operator

"->" @punctuation.special

[
  "("
  ")"
  "["
  "]"
  "{"
  "}"
] @punctuation.bracket

[
  ","
  ":"
  "."
  "?"
] @punctuation.delimiter

; ── Literals ───────────────────────────────────────────────────────
(integer_literal) @number
(boolean_literal) @constant.builtin
(none_literal) @constant.builtin
(string_literal) @string
(fstring_literal) @string
(char_literal) @character

; Backslash escapes inside strings get their own shade in most themes.
(string_escape) @string.escape

; The `{expr}` interpolation braces inside an f-string aren't punctuation
; bracket — flag them as special so the literal text reads as string
; and the interpolation reads as code.
(fstring_interpolation "{" @punctuation.special)
(fstring_interpolation "}" @punctuation.special)

; ── Type declarations ──────────────────────────────────────────────
(type_alias name: (identifier) @type.definition)
(struct_declaration name: (identifier) @type.definition)
(enum_declaration name: (identifier) @type.definition)
(interface_declaration name: (identifier) @type.definition)

; Generic type parameters (the `T, E` in `type Result[T, E] = …`) get
; their own subgroup — they're declared types, but distinguishable from
; full type definitions and from references to them in the body.
(type_parameters (identifier) @type.parameter)

; ── Type references ────────────────────────────────────────────────
; Module-qualified type — `lexing.Token` reads as @module + @type.
; Must come before the bare-identifier pattern below so the module
; half doesn't get re-captured as @type by the more general rule.
(named_type
  (identifier) @module
  "."
  (identifier) @type)

; Builtin primitive types render in a distinct shade from user types
; in most themes — captured by predicate against the bare name.
((named_type (identifier) @type.builtin)
  (#match? @type.builtin "^(int64|str|bool|none)$"))

(named_type (identifier) @type)
(generic_type (identifier) @type)

; ── Function & method declarations ─────────────────────────────────
; Method declarations live inside a struct body; tag them differently
; from free functions so themes can colour the dispatch surface.
(struct_body
  (function_declaration name: (identifier) @function.method))

(function_declaration name: (identifier) @function)
(extern_declaration name: (identifier) @function)
(interface_method name: (identifier) @function.method)

; ── Function & method call sites ───────────────────────────────────
; Method calls (obj.method()) must be matched before the bare-callee
; pattern AND before the field-access fallback so the method name
; reads as a call, not a property.
(call_expression
  callee: (field_expression name: (identifier) @function.method.call))

; Module-qualified free function: `mod.func(...)`. The receiver is a
; module identifier — colour it differently from a method receiver.
; The kod parser distinguishes module access from struct access by
; whether the LHS resolves to a known import; the grammar doesn't
; have that info, so the heuristic here is: if the call site looks
; like `lowercase.lowercase(...)`, treat the LHS as a module. Type-
; qualified variants (`Enum.Variant(...)`) keep their @constructor
; tag because those start with an uppercase letter.
((call_expression
  callee: (field_expression
    object: (identifier) @module
    name: (identifier) @function.call))
  (#match? @module "^[a-z]")
  (#match? @function.call "^[a-z]"))

; Builtins surfaced by the stdlib — colour them as functions but with
; a builtin shade. Keep this list tight; it's the user-visible global
; namespace, not every stdlib function.
((call_expression
  callee: (identifier) @function.builtin)
  (#match? @function.builtin "^(print|print_int|len|hash|str|fail)$"))

(call_expression
  callee: (identifier) @function.call)

; ── `self` ─────────────────────────────────────────────────────────
; The implicit method receiver. Themes typically render this with the
; same shade as language constants (this/super in other languages).
((identifier) @variable.builtin
  (#eq? @variable.builtin "self"))

; ── Parameters ─────────────────────────────────────────────────────
; Both halves of a Swift-style `label name: type` parameter are tagged
; so labels and bindings light up the same way at the declaration.
(parameter
  first: (identifier) @variable.parameter)
(parameter
  second: (identifier) @variable.parameter)

; ── Struct & enum bits ─────────────────────────────────────────────
(struct_field name: (identifier) @property)
(enum_variant name: (identifier) @constructor)
(enum_variant_field name: (identifier) @property)
(implicit_variant name: (identifier) @constructor)

; Labelled call arguments — `name: value` and `:name` shorthand. The
; label IS the receiving parameter's name as written in the called
; function, so colour it the same as a parameter declaration.
(call_argument label: (identifier) @variable.parameter)

; Field access on the right of `.` — `obj.field`. Method calls win
; first via the earlier rule; what's left here is a real field read.
(field_expression name: (identifier) @variable.member)

; ── Imports ────────────────────────────────────────────────────────
; `import "mod" { Foo, Bar }` — the selected items are almost always
; types (this is the only place imports surface them), so tag them as
; such rather than letting them fall through to the @variable bucket.
(import_declaration item: (identifier) @type)

; ── Tests ──────────────────────────────────────────────────────────
; The string after `test` is a human-readable name; keep it as a
; function-like header so it gets the same emphasis as a function
; declaration in a file outline.
(test_declaration name: (string_literal) @function)

; ── Identifiers — fallback ─────────────────────────────────────────
(identifier) @variable
