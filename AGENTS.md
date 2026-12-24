# PMD C translation

This is a translation of the PMD (Professional Music Driver) sources by KAJA,
from PC-98 assembly to C. The translation style is intentionally literal and as
close to the original as possible, for historical preservation and accuracy.

Although the translation is in C, Zig is used for the build system and for some
supporting logic, such as the test harnesses.

## Translation guidance

### Functional requirements

- The translation should maintain the same logic as the original, including
  bugs: the presence of a bug should be noted in the translation as a comment,
  but the original logic must be preserved.
- As a minor exception to the above rule, messages printed to the program's
  standard output should be encoded using UTF-8 rather than Shift JIS, with LF
  line endings rather than CRLF. This is to ensure agreeable behavior on modern
  systems. This exception is only for standard output: files read from or
  written to disk (e.g. MML files) must remain byte-identical to what the
  original would have accepted or produced.
- Note with comments any logic from the original which is omitted from the
  translation. Generally, this should only happen when the user specifically
  says that certain logic is out of scope, such as the `_wait` functions in the
  PMD translation.
- Do not use mutable global state. All mutable global state for each program
  must be encapsulated in a single struct, e.g. `struct mc`, `struct pmd`.
- Translated logic should be faithful to the original. Preserve the flow of the
  original program in terms of execution order. This does not mean that
  translated lines must appear in the same linear order in the source, only
  that execution should flow in the same way: a strategic `goto` can be
  valuable for control flow which is genuinely difficult to replicate
  otherwise, but most translated code is expected to be fine with standard C
  control structures.

### Style and documentation requirements

- Symbol names should be preserved from labels in the original. Not every label
  from the original source needs to be translated to a C function, but C
  functions, constants, fields, etc. for translated logic should use the name
  from the original source. Additional helper functions which do not correspond
  to anything directly in the original source may be acceptable, but should be
  used very sparingly: consult existing precedent before introducing any.
- Line number comments should be used to tie the translated source back to the
  original. Lines in the "main" source file (e.g. `MC.ASM` for MC, `PMD.ASM`
  for PMD) can be specified as `:1234`; lines in other source files must also
  include the filename, e.g. `PCMLOAD.INC:1234`.
- All functions, constants, and fields should have corresponding line number
  comments. Line number comments should also be used within functions, not
  necessarily at every line, but often enough to help trace confusing logic. As
  an exception, runs of fields or constants which are adjacent in the original
  source may have just a single line number comment at the beginning of the
  run.
- Fields, declarations, etc. should be arranged in the translated file in
  source order, with included files counted at the place where they are
  included. The general order within a file is:
  1. Includes (except strings)
  2. Feature flags
  3. String includes (because these often depend on the feature flags too)
  4. Helper functions
  5. Constants and constant data, in source order
  6. Function forward declarations, in source order
  7. Any constant data which depends on function declarations, in source order
  8. Function definitions, in source order
- Always include forward declarations in section 5 for functions in section 8,
  even if this is not syntactically required: it helps as a sort of "index".

## Testing guidance

- Prefer the trace/golden-based tests for each project over ad-hoc unit tests.
  Consult the README.md under each project's subdirectory of `test` to
  understand how these tests work.
