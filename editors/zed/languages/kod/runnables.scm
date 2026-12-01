; A ▶ beside `func main` and each `test` block (docs/install.md, "Editors").
; The tags name the tasks in tasks.json.
(
  (source_file
    (function_declaration
      name: (identifier) @run
      (#eq? @run "main")))
  (#set! tag kod-main)
)

; The test's name, quotes and all, is ZED_CUSTOM_KOD_TEST_NAME, which
; `kod test --name` takes as it is.
(
  (test_declaration
    name: (string_literal) @run @KOD_TEST_NAME)
  (#set! tag kod-test)
)
