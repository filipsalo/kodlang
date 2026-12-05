; A ▶ beside `func main`, each `test` block and each subtest named by a
; string directly in one (docs/install.md, "Editors").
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

; A subtest: its parent's literal is ZED_CUSTOM_KOD_TEST_NAME and its own
; ZED_CUSTOM_KOD_SUBTEST_NAME, which the task joins with `/` for `--name`.
(
  (test_declaration
    name: (string_literal) @KOD_TEST_NAME
    body: (block
      (subtest_statement
        name: (string_literal) @run @KOD_SUBTEST_NAME)))
  (#set! tag kod-subtest)
)
