# ElysiaScript for VS Code

VS Code language support for ElysiaScript.

## Features

- `.ely` language registration
- TextMate syntax highlighting for ElysiaScript core syntax
- Comments, brackets, auto-closing pairs, and folding configuration
- Snippets for functions, structs, enums, traits, extensions, properties, modules, imports, macros, and DSL blocks
- Commands for running the current file, checking the current file, opening the REPL, and running the current selection
- Compiler-backed diagnostics on save using `elysc`
- Lightweight document symbols and keyword hovers for core language constructs
- Optional semantic token highlighting (`elysiaScript.enableSemanticHighlighting`, disabled by default for rendering stability)

Set `elysiaScript.compilerPath` when `elysc` is not available from the workspace build directory or `PATH`.

## Development

```sh
npm install
npm run compile
npm run package
```

The packaged VSIX is emitted under `dist/`.
