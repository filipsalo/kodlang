; A ▶ beside `func main` and each `test` block (docs/install.md, "Editors").
; The tags name the tasks in tasks.json.
(
  (source_file
    (function_declaration
      name: (identifier) @run
      (#eq? @run "main")))
  (#set! tag kod-main)
)

(
  (test_declaration
    name: (string_literal) @run)
  (#set! tag kod-test)
)
