/**
 * Tree-sitter grammar for Kod. The goal is editor-grade parsing: good
 * enough for syntax highlighting, code folding, the outline and "go to
 * next function", with the right nodes for declarations, calls,
 * closures and match arms.
 *
 * Sources of truth: `stdlib/kod/lexing.kod` for tokens and
 * `stdlib/kod/parsing.kod` for shape. When in doubt, the Kod parser is
 * the spec.
 *
 * Newlines. Kod ends a statement, a declaration, a struct field or a
 * match arm at the end of its line, and an expression never continues
 * onto the next line outside brackets. Here a newline is a token
 * (`_newline`) wherever one can end something, and whitespace
 * everywhere else (inside brackets, after an operator), as in
 * tree-sitter-go; no external scanner is needed. So `.A -> return`
 * followed by a `.B -> x` line, or `f()` followed by `(a, b) = t`, stay
 * apart, and the parse tables stay small: what follows a statement is
 * its newline, not every token that can start the next one.
 */

const PREC = {
  // `and` and `or` don't mix without parentheses, so one level does.
  or: 1,
  and: 1,
  not: 3,
  compare: 4,
  // `|`, `^`, `&`, `<<` and `>>` share one level (Kod has four, all
  // above the comparisons): only how a mix of them groups differs.
  bitwise: 5,
  add: 6,
  mul: 7,
  unary: 8,
  postfix: 9,
};

module.exports = grammar({
  name: "kod",

  extras: ($) => [/\s/, $.line_comment],

  word: ($) => $.identifier,

  supertypes: ($) => [$._expression, $._type],

  rules: {
    // Each declaration ends its line, or the file (`"\0"` matches at the
    // end of the input, as in tree-sitter-go).
    source_file: ($) => repeat(seq($._top_level, choice($._newline, "\0"))),

    _newline: () => "\n",

    _top_level: ($) =>
      choice(
        $.import_declaration,
        $.extern_declaration,
        $.function_declaration,
        $.type_alias,
        $.struct_declaration,
        $.enum_declaration,
        $.interface_declaration,
        $.test_declaration,
        $.let_declaration,
        $.mut_declaration,
      ),

    line_comment: () => token(seq("//", /[^\n]*/)),

    // ── Top-level declarations ────────────────────────────────────────

    import_declaration: ($) =>
      seq(
        "import",
        field("path", $.string_literal),
        optional(
          seq("{", sepBy(",", field("item", $.identifier)), optional(","), "}"),
        ),
      ),

    // `extern func f(a: T, ...) -> R`, or `extern let name: T` for a C
    // variable.
    extern_declaration: ($) =>
      seq(
        "extern",
        choice(
          seq(
            "func",
            field("name", $.identifier),
            field("params", $.parameter_list),
            optional($._return_type),
          ),
          seq(
            "let",
            field("name", $.identifier),
            $._type_annotation,
          ),
        ),
      ),

    // Also a local function inside a block.
    function_declaration: ($) =>
      seq(
        "func",
        field("name", $.identifier),
        optional(field("type_parameters", $.type_parameters)),
        field("params", $.parameter_list),
        optional($._return_type),
        field("body", $.block),
      ),

    type_alias: ($) =>
      seq(
        "type",
        field("name", $.identifier),
        optional(field("type_parameters", $.type_parameters)),
        "=",
        field("target", $._type),
      ),

    struct_declaration: ($) =>
      seq(
        "type",
        field("name", $.identifier),
        optional(field("type_parameters", $.type_parameters)),
        "=",
        optional("shared"),
        "struct",
        field("body", $.struct_body),
      ),

    type_parameters: ($) =>
      seq(
        "[",
        sepBy1(",", seq($.identifier, optional(seq("=", field("default", $._type))))),
        optional(","),
        "]",
      ),

    struct_body: ($) =>
      seq(
        "{",
        optional($._struct_items),
        "}",
      ),

    _struct_items: ($) =>
      lines($, choice($.struct_field, $.function_declaration)),

    // `weak` is a word only before a field's name: `weak: bool` is a field.
    _weak: () => token(seq("weak", /[ \t]+/)),

    struct_field: ($) =>
      seq(
        optional(alias($._weak, "weak")),
        field("name", $.identifier),
        $._type_annotation,
        optional($._default_value),
      ),

    enum_declaration: ($) =>
      seq(
        "type",
        field("name", $.identifier),
        optional(field("type_parameters", $.type_parameters)),
        "=",
        "enum",
        field("body", $.enum_body),
      ),

    enum_body: ($) =>
      seq(
        "{",
        repeat(seq($.enum_variant, optional($._newline))),
        repeat(seq($.function_declaration, optional($._newline))),
        "}",
      ),

    enum_variant: ($) =>
      seq(
        field("name", $.identifier),
        optional(
          seq("(", optional($._variant_fields), ")"),
        ),
      ),

    _variant_fields: ($) =>
      commas($.enum_variant_field, $._variant_fields),

    // A payload field is written as a parameter is.
    enum_variant_field: ($) => $._parameter_body,

    interface_declaration: ($) =>
      seq(
        "interface",
        field("name", $.identifier),
        "{",
        optional($._interface_items),
        "}",
      ),

    _interface_items: ($) => lines($, $.interface_method),

    // A signature, or with a body a provided method.
    interface_method: ($) =>
      seq(
        "func",
        field("name", $.identifier),
        field("params", $.parameter_list),
        optional($._return_type),
        optional(field("body", $.block)),
      ),

    test_declaration: ($) =>
      seq("test", field("name", $.string_literal), field("body", $.block)),

    // ── Parameters ────────────────────────────────────────────────────

    parameter_list: ($) =>
      seq(
        "(",
        optional($._parameters),
        ")",
      ),

    // The last one may be `...` (an `extern` taking C varargs).
    _parameters: ($) =>
      choice(
        seq($.parameter, optional(seq(",", optional($._parameters)))),
        $.variadic_parameter,
      ),

    variadic_parameter: () => "...",

    parameter: ($) => $._parameter_body,

    // `[anon] [mut] label name: T = default`. A Swift-style label and
    // binding (`who person: str`), or one name for both; `self` takes no
    // type.
    _parameter_body: ($) =>
      seq(
        $._parameter_names,
        optional($._type_annotation),
        optional($._default_value),
      ),

    _parameter_names: ($) =>
      seq(
        repeat(choice("anon", "mut")),
        field("first", $.identifier),
        optional(field("second", $.identifier)),
      ),

    // Each of these keeps its leading token, so that every place that
    // uses one shares the parse states after that token.
    _type_annotation: ($) => seq(":", field("type", $._type)),
    _return_type: ($) => seq("->", field("return_type", $._type)),
    _default_value: ($) => seq("=", field("default", $._expression)),
    _value: ($) => seq("=", field("value", $._expression)),
    _body: ($) => seq("->", field("body", choice($.block, $._statement))),

    // ── Types ─────────────────────────────────────────────────────────

    _type: ($) => choice($.throws_type, $.union_type, $._type_core),

    // `T or Error`
    throws_type: ($) =>
      prec.left(
        1,
        seq(field("ok", $._type), "or", field("error", $.identifier)),
      ),

    // `A | B | none`
    union_type: ($) =>
      prec.left(
        2,
        seq(
          choice($.union_type, $._type_core),
          "|",
          $._type_core,
        ),
      ),

    _type_core: ($) =>
      choice(
        $.named_type,
        $.generic_type,
        $.array_type,
        $.map_type,
        $.optional_type,
        $.function_type,
        $.tuple_type,
        $.parenthesized_type,
      ),

    _type_atom: ($) =>
      choice(
        $.named_type,
        $.generic_type,
        $.array_type,
        $.map_type,
        $.tuple_type,
        $.parenthesized_type,
      ),

    // `T`, `mod.T`, or `none` as a type.
    named_type: ($) =>
      choice(seq($.identifier, optional(seq(".", $.identifier))), "none"),

    array_type: ($) => seq("[", $._type, "]"),

    // `[K: V]`, the type `Map[K, V]`.
    map_type: ($) =>
      seq("[", field("key", $._type), ":", field("value", $._type), "]"),

    generic_type: ($) =>
      seq(
        $.identifier,
        optional(seq(".", $.identifier)),
        "[",
        $._type_list,
        "]",
      ),

    optional_type: ($) => seq($._type_atom, "?"),

    // `func(int64, str) -> bool`
    function_type: ($) =>
      prec.right(
        seq(
          "func",
          "(",
          optional($._type_list),
          ")",
          $._return_type,
        ),
      ),

    // A named tuple's elements have names: `type Pos = (row: int64, col: int64)`.
    tuple_type: ($) =>
      seq("(", $._tuple_element, ",", $._tuple_elements, ")"),

    _tuple_elements: ($) => commas($._tuple_element, $._tuple_elements),

    _tuple_element: ($) => choice($._type, $.tuple_element),

    tuple_element: ($) =>
      seq(field("name", $.identifier), ":", field("type", $._type)),

    _type_list: ($) => commas($._type, $._type_list),

    parenthesized_type: ($) => seq("(", $._type, ")"),

    // ── Statements ────────────────────────────────────────────────────

    block: ($) =>
      seq("{", optional($._statements), "}"),

    _statements: ($) => lines($, $._statement),

    _statement: ($) =>
      choice(
        $.let_declaration,
        $.mut_declaration,
        $.let_else_declaration,
        $.function_declaration,
        $.assignment,
        $.return_statement,
        $.for_statement,
        $.foreach_statement,
        $.labeled_statement,
        $.break_statement,
        $.continue_statement,
        // No match_statement: a match statement and a match expression
        // read the same, so a statement is an expression_statement.
        $.throw_statement,
        $.assert_statement,
        $.subtest_statement,
        $.yield_statement,
        $.select_statement,
        $.expression_statement,
      ),

    let_declaration: ($) =>
      seq(
        "let",
        $._binding,
        $._value,
      ),

    // `mut name: T = value`: like `let`, but the binding is reassignable.
    mut_declaration: ($) =>
      seq(
        "mut",
        $._binding,
        $._value,
      ),

    _binding: ($) =>
      seq(
        choice(field("name", $.identifier), field("names", $.tuple_names)),
        optional($._type_annotation),
      ),

    // `(a, (b, c))`: the names a tuple is taken apart into.
    tuple_names: ($) =>
      prec(
        1,
        seq(
          "(",
          $._tuple_name_list,
          ")",
        ),
      ),

    _tuple_name_list: ($) =>
      prec(
        1,
        commas(choice($.identifier, $.tuple_names), $._tuple_name_list),
      ),

    // `let .V(a) = e else { ... }`, `let Some(x) = e else { ... }`.
    let_else_declaration: ($) =>
      seq(
        "let",
        field(
          "pattern",
          choice($.implicit_variant, $.call_expression, $.field_expression),
        ),
        $._value,
        "else",
        field("else_body", $.block),
      ),

    assignment: ($) =>
      prec.right(
        seq(
          field("lhs", $._expression),
          field("op", choice("=", alias($._update_op, $.operator))),
          field("rhs", $._expression),
        ),
      ),

    // A `return` that ends its line returns nothing, whatever the next
    // line starts with.
    return_statement: ($) =>
      prec.right(seq("return", optional($._expression))),

    // `test name { }` in a test: a subtest, named by any expression.
    subtest_statement: ($) =>
      seq("test", field("name", $._expression), field("body", $.block)),

    // `for cond { }`
    for_statement: ($) =>
      seq("for", field("condition", $._expression), field("body", $.block)),

    // `for x in xs { }`, `for i, x in xs { }`, `for (a, b) in pairs { }`,
    // `for i in 0..n step 2 { }`.
    foreach_statement: ($) =>
      seq(
        "for",
        $._for_bindings,
        "in",
        field("iter", $._expression),
        optional($._range_tail),
        field("body", $.block),
      ),

    _for_bindings: ($) =>
      prec(
        1,
        seq(
          field("binding", choice($.identifier, $.tuple_names)),
          optional(
            seq(",", field("binding", choice($.identifier, $.tuple_names))),
          ),
        ),
      ),

    _range_tail: ($) =>
      seq(
        field("range", $._range_op),
        field("stop", $._expression),
        optional(seq("step", field("step", $._expression))),
      ),

    _range_op: () => choice("..", "..="),

    // `outer: for ... { }`
    labeled_statement: ($) =>
      seq(
        field("label", $.identifier),
        ":",
        choice($.for_statement, $.foreach_statement),
      ),

    break_statement: ($) =>
      prec.right(seq("break", optional(field("label", $.identifier)))),

    continue_statement: ($) =>
      prec.right(seq("continue", optional(field("label", $.identifier)))),

    throw_statement: ($) => seq("throw", $._expression),

    assert_statement: ($) => seq("assert", $._expression),

    yield_statement: ($) => seq("yield", $._expression),

    // `select { receive(ch) is v -> ...  send(ch, x) -> ...  else -> ... }`
    select_statement: ($) =>
      seq("select", "{", optional($._select_arms), "}"),

    _select_arms: ($) => lines($, $.select_arm),

    select_arm: ($) =>
      seq(
        choice("else", field("case", $._expression)),
        $._body,
      ),

    expression_statement: ($) => $._expression,

    // ── Expressions ───────────────────────────────────────────────────

    _expression: ($) =>
      choice(
        $.match_expression,
        $.if_expression,
        $.func_literal,
        $.spawn_expression,
        $.binary_expression,
        $.unary_expression,
        $.not_expression,
        $.call_expression,
        $.field_expression,
        $.index_expression,
        $.unwrap_expression,
        $.parenthesized_expression,
        $.operator_function,
        $.tuple_expression,
        $.array_literal,
        $.map_literal,
        $.implicit_variant,
        $.integer_literal,
        $.float_literal,
        $.string_literal,
        $.fstring_literal,
        $.char_literal,
        alias("true", $.boolean_literal),
        alias("false", $.boolean_literal),
        alias("none", $.none_literal),
        $.identifier,
      ),

    parenthesized_expression: ($) => seq("(", $._expression, ")"),

    // `(+)`: an operator as a function of its two operands.
    operator_function: ($) =>
      seq(
        "(",
        field(
          "operator",
          alias(
            choice("+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "==", "!=", "<", "<=", ">", ">="),
            $.operator,
          ),
        ),
        ")",
      ),

    tuple_expression: ($) =>
      seq(
        "(",
        $._expression,
        ",",
        $._expression_list,
        ")",
      ),

    binary_expression: ($) => {
      const table = [
        [PREC.or, "or"],
        [PREC.and, "and"],
        [PREC.compare, choice(alias($._compare_op, $.operator), "is", "in")],
        [PREC.compare, seq("not", "in")],
        [PREC.bitwise, choice("|", "^", "&", alias($._shift_op, $.operator))],
        [PREC.add, choice("+", "-")],
        [PREC.mul, alias($._mul_op, $.operator)],
      ];
      return choice(
        ...table.map(([p, op]) =>
          prec.left(
            p,
            seq(
              field("lhs", $._expression),
              field("op", op),
              field("rhs", $._expression),
            ),
          ),
        ),
      );
    },

    // Operators that are alike for the grammar are one token each (an
    // `operator` node), which keeps the parse tables small.
    _compare_op: () => token(choice("==", "!=", "<", "<=", ">", ">=")),
    _shift_op: () => token(choice("<<", ">>")),
    _mul_op: () => token(choice("*", "/", "%")),
    _update_op: () =>
      token(
        choice("+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<=", ">>="),
      ),

    unary_expression: ($) =>
      prec(
        PREC.unary,
        seq(field("op", choice("-", "try", "must")), $._expression),
      ),

    // `not x` takes its operand at comparison precedence: `not a == b`
    // is `not (a == b)`, `not a and b` is `(not a) and b`.
    not_expression: ($) => prec.right(PREC.not, seq("not", $._expression)),

    // `spawn f(x)`, `spawn worker f(x)`, `spawn detached f(x)`.
    spawn_expression: ($) =>
      prec(
        PREC.unary,
        seq(alias($._spawn, "spawn"), field("call", $._expression)),
      ),

    // One token with its modifiers, which are words only before the
    // call's name (`spawn worker(x)` calls `worker`): the space after
    // each is part of it.
    _spawn: () =>
      token(prec(1, /spawn([ \t]+(worker|detached))*[ \t]+/)),

    call_expression: ($) =>
      prec(
        PREC.postfix,
        seq(
          field("callee", $._expression),
          field("arguments", $.arguments),
        ),
      ),

    arguments: ($) =>
      seq(
        "(",
        optional($._argument_list),
        ")",
      ),

    _argument_list: ($) => commas($.call_argument, $._argument_list),

    call_argument: ($) =>
      choice(
        // `name: value`, `name: mut value`
        seq(field("label", $.identifier), ":", $._argument_value),
        // `:name`, short for `name: name`
        seq(":", field("label", $.identifier)),
        $._argument_value,
      ),

    _argument_value: ($) =>
      seq(optional("mut"), field("value", $._expression)),

    // `obj.name`, `pair.0`
    field_expression: ($) =>
      prec(
        PREC.postfix,
        seq(
          field("object", $._expression),
          ".",
          field("name", choice($.identifier, $.tuple_index)),
        ),
      ),

    tuple_index: () => token.immediate(/[0-9]+/),

    // `a[i]`, `Map[str, int64]`, `m[k, default: d]`, `s[a..b]`
    index_expression: ($) =>
      prec(
        PREC.postfix,
        seq(
          field("object", $._expression),
          "[",
          choice($._index_list, field("slice", $.slice)),
          "]",
        ),
      ),

    _index_list: ($) =>
      commas(
        choice(field("index", $._expression), $.call_argument_default),
        $._index_list,
      ),

    call_argument_default: ($) =>
      seq(field("label", $.identifier), ":", field("value", $._expression)),

    // The `a..b` of `s[a..b]`, also `..b`, `a..` and `..`.
    slice: ($) =>
      seq(
        optional(field("lo", $._expression)),
        $._range_op,
        optional(field("hi", $._expression)),
      ),

    // `x?`; `x? or d` is this under `or`, `x?.f` a field of it.
    unwrap_expression: ($) =>
      prec(PREC.postfix, seq($._expression, "?")),

    // `[a, b]`, or a comprehension `[x * 2 for x in xs if x > 0]`, an
    // array literal whose element has `for` / `if` clauses after it.
    array_literal: ($) =>
      seq(
        "[",
        optional(choice($._expression_list, $._comprehension)),
        "]",
      ),

    _expression_list: ($) => commas($._expression, $._expression_list),

    // `["a": 1, "b": 2]`, `[:]` for an empty map, or a comprehension
    // `[w: len(w) for w in words]`.
    map_literal: ($) =>
      seq("[", choice(":", $._map_entries, $._map_comprehension), "]"),

    _map_comprehension: ($) =>
      seq(
        field("element", $.map_entry),
        $.comprehension_for,
        repeat(choice($.comprehension_for, $.comprehension_if)),
      ),

    _map_entries: ($) => commas($.map_entry, $._map_entries),

    map_entry: ($) =>
      seq(field("key", $._expression), ":", field("value", $._expression)),

    _comprehension: ($) =>
      seq(
        field("element", $._expression),
        $.comprehension_for,
        repeat(choice($.comprehension_for, $.comprehension_if)),
      ),

    comprehension_for: ($) =>
      seq(
        "for",
        $._for_bindings,
        "in",
        field("iter", $._expression),
        optional($._range_tail),
      ),

    comprehension_if: ($) => seq("if", field("condition", $._expression)),

    implicit_variant: ($) => seq(".", field("name", $.identifier)),

    // `func(x: int64) -> int64 { return x + 1 }`
    func_literal: ($) =>
      seq(
        "func",
        field("params", $.parameter_list),
        optional($._return_type),
        field("body", $.block),
      ),

    // An `if` statement, or an `if` used as a value (which needs its
    // `else`). Kod also takes an `else` on the next line; here it must
    // follow the `}`, so that an `if` in a match arm doesn't take the
    // `else` arm after it (the repository never breaks the line there).
    if_expression: ($) =>
      prec.right(
        seq(
          "if",
          field("condition", $._expression),
          field("then", $.block),
          optional(
            seq("else", field("else", choice($.block, $.if_expression))),
          ),
        ),
      ),

    match_expression: ($) =>
      seq(
        "match",
        field("subject", $._expression),
        "{",
        optional($._match_arms),
        "}",
      ),

    // Arms end their lines, though a short one can share a line with the
    // next: `{ Some(v) -> v + 1  none -> 0 }`.
    _match_arms: ($) =>
      seq(
        $.match_arm,
        repeat(
          choice(
            seq($._newline, $.match_arm),
            alias($._else_arm, $.match_arm),
            alias($._inline_arm, $.match_arm),
          ),
        ),
        optional($._newline),
      ),

    // A pattern is written as an expression: `.V(a, b)`, `Some(x)`,
    // `str(s)`, `Rect(w: 0, :h)`, `(a, _)`, `-1`, `.A | .B`.
    match_arm: ($) =>
      choice(
        $._else_arm,
        seq(
          field("pattern", $._expression),
          optional(seq("if", field("guard", $._expression))),
          $._body,
        ),
      ),

    // An arm after another on the same line takes one of a few simple
    // patterns (any pattern would cost the parse tables dearly).
    _inline_arm: ($) =>
      seq(
        field(
          "pattern",
          choice(
            $.integer_literal,
            alias("none", $.none_literal),
            alias($._inline_call, $.call_expression),
          ),
        ),
        $._body,
      ),

    _inline_call: ($) =>
      seq(field("callee", $.identifier), field("arguments", $.arguments)),

    // The catch-all arm: the arrow is optional (`else none`, `else 0`).
    _else_arm: ($) =>
      seq(
        "else",
        choice($._body, field("body", choice($.block, $._statement))),
      ),

    // ── Literals ──────────────────────────────────────────────────────

    // Base-prefixed forms, then decimal with thousands groups
    // (`1 000 000`: a 1-3 digit head and space-separated 3-digit
    // groups), then a plain decimal run.
    integer_literal: () =>
      /0x[0-9a-fA-F]+|0o[0-7]+|0b[01]+|[0-9]{1,3}( [0-9]{3})+|[0-9]+/,

    float_literal: () =>
      /([0-9]{1,3}( [0-9]{3})+|[0-9]+)(\.[0-9]+([eE][+-]?[0-9]+)?|[eE][+-]?[0-9]+)/,

    // `"..."`; or as one token, escapes and all, `"""..."""` across
    // lines, a raw `r"..."` / `r"""..."""` or bytes `b"..."` /
    // `b"""..."""` (as one kind of node, which keeps the tables small).
    string_literal: ($) =>
      choice(
        seq(
          '"',
          repeat(choice($._string_content, $.string_escape)),
          token.immediate('"'),
        ),
        $._string_token,
      ),

    _string_token: () =>
      token(
        choice(
          /"""([^"]|"[^"]|""[^"])*"""/,
          /r"[^"\n]*"/,
          /r"""([^"]|"[^"]|""[^"])*"""/,
          /b"([^"\\\n]|\\.)*"/,
          /b"""([^"]|"[^"]|""[^"])*"""/,
        ),
      ),

    _string_content: () => token.immediate(prec(1, /[^"\\\n]+/)),

    // `\n`, `\"`, `\u{1F600}`, and in an f-string `\{`.
    string_escape: () => token.immediate(/\\(u\{[0-9a-fA-F]*\}|.)/),

    fstring_literal: ($) =>
      choice(
        seq(
          'f"',
          repeat(
            choice(
              $._fstring_content,
              $.string_escape,
              $.fstring_interpolation,
            ),
          ),
          token.immediate('"'),
        ),
        seq(
          'f"""',
          repeat(
            choice(
              $._fstring_triple_content,
              $.string_escape,
              $.fstring_interpolation,
            ),
          ),
          token.immediate(prec(2, '"""')),
        ),
      ),

    _fstring_content: () => token.immediate(prec(1, /[^"{\\\n]+/)),

    _fstring_triple_content: () => token.immediate(prec(1, /[^"{\\]+|"/)),

    // `{expr}` or `{expr:spec}`
    fstring_interpolation: ($) =>
      seq(
        token.immediate("{"),
        $._expression,
        optional(seq(":", optional($.format_spec))),
        "}",
      ),

    format_spec: () => token.immediate(/[^}"]+/),

    char_literal: () => token(seq("'", choice(/[^'\\\n]/, /\\./), "'")),

    identifier: () => /[a-zA-Z_][a-zA-Z0-9_]*/,
  },
});

function sepBy(sep, rule) {
  return optional(sepBy1(sep, rule));
}

function sepBy1(sep, rule) {
  return seq(rule, repeat(seq(sep, rule)));
}

// `rule` on lines of their own: a newline between two of them, and
// optionally after the last.
function lines($, rule) {
  return seq(rule, repeat(seq($._newline, rule)), optional($._newline));
}

// One or more of `rule`, between commas, and maybe a comma after, as
// the rule `list`. Right recursion: every comma is the same position,
// so the states after one are shared (lists here are short).
function commas(rule, list) {
  return seq(rule, optional(seq(",", optional(list))));
}
