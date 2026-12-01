; Lines inside `{ ... }`, `[ ... ]`, `( ... )` indent one level.
; Zed inserts the indent automatically when Enter lands on a line
; whose start byte is captured @indent (open bracket) and whose end
; matches an @end (close).

[
  (block)
  (struct_body)
  (enum_body)
  (interface_declaration)
  (match_expression)
  (select_statement)
  (parameter_list)
  (arguments)
  (array_literal)
  (tuple_expression)
  (parenthesized_expression)
] @indent

["{" "[" "("] @start
["}" "]" ")"] @end
