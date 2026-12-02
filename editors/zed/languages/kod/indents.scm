; Lines inside `{ ... }`, `[ ... ]`, `( ... )` indent one level.
; The closing bracket must be captured @end in the same pattern as
; the @indent node, or Zed leaves it indented with the body.

(_ "{" "}" @end) @indent
(_ "[" "]" @end) @indent
(_ "(" ")" @end) @indent
