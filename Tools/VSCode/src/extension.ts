import * as childProcess from 'node:child_process';
import * as fs from 'node:fs';
import * as os from 'node:os';
import * as path from 'node:path';
import * as vscode from 'vscode';

const languageId = 'elysiascript';
const diagnosticCollection = vscode.languages.createDiagnosticCollection('elysiascript');
const semanticTokenTypes = ['comment', 'keyword', 'type', 'number', 'string', 'property', 'function', 'operator', 'macro'];
const semanticLegend = new vscode.SemanticTokensLegend(semanticTokenTypes);

interface ParsedDiagnostic {
  file: string;
  line: number;
  column: number;
  severity: vscode.DiagnosticSeverity;
  message: string;
  length: number;
}

export function activate(context: vscode.ExtensionContext): void {
  context.subscriptions.push(diagnosticCollection);
  context.subscriptions.push(vscode.commands.registerCommand('elysiascript.runFile', runCurrentFile));
  context.subscriptions.push(vscode.commands.registerCommand('elysiascript.checkFile', checkCurrentFile));
  context.subscriptions.push(vscode.commands.registerCommand('elysiascript.openRepl', openRepl));
  context.subscriptions.push(vscode.commands.registerCommand('elysiascript.runSelection', runSelection));
  context.subscriptions.push(vscode.languages.registerDocumentSymbolProvider({ language: languageId }, new ElysiaDocumentSymbolProvider()));
  context.subscriptions.push(vscode.languages.registerHoverProvider({ language: languageId }, new ElysiaHoverProvider()));
  if (getConfig().get<boolean>('enableSemanticHighlighting', true)) {
    context.subscriptions.push(vscode.languages.registerDocumentSemanticTokensProvider({ language: languageId }, new ElysiaSemanticTokensProvider(), semanticLegend));
  }

  for (const document of vscode.workspace.textDocuments) {
    if (shouldForceElysiaLanguage(document)) {
      void vscode.languages.setTextDocumentLanguage(document, languageId);
    }
  }

  context.subscriptions.push(vscode.workspace.onDidSaveTextDocument((document) => {
    if (isElysiaDocument(document) && getConfig().get<boolean>('diagnosticsOnSave', true)) {
      void updateDiagnostics(document);
    }
  }));

  context.subscriptions.push(vscode.workspace.onDidOpenTextDocument((document) => {
    if (shouldForceElysiaLanguage(document)) {
      void vscode.languages.setTextDocumentLanguage(document, languageId);
      return;
    }
    if (isElysiaDocument(document) && getConfig().get<boolean>('diagnosticsOnOpen', false)) {
      void updateDiagnostics(document);
    }
  }));

  for (const document of vscode.workspace.textDocuments) {
    if (isElysiaDocument(document) && getConfig().get<boolean>('diagnosticsOnOpen', false)) {
      void updateDiagnostics(document);
    }
  }
}

export function deactivate(): void {
  diagnosticCollection.dispose();
}

async function runCurrentFile(): Promise<void> {
  const editor = await requireElysiaEditor();
  if (!editor) return;
  await editor.document.save();
  const terminal = getTerminal();
  terminal.show();
  terminal.sendText(`${shellQuote(resolveCompilerPath())} ${shellQuote(editor.document.uri.fsPath)}`);
}

async function checkCurrentFile(): Promise<void> {
  const editor = await requireElysiaEditor();
  if (!editor) return;
  await editor.document.save();
  await updateDiagnostics(editor.document, true);
}

async function openRepl(): Promise<void> {
  const terminal = getTerminal();
  terminal.show();
  terminal.sendText(shellQuote(resolveCompilerPath()));
}

async function runSelection(): Promise<void> {
  const editor = await requireElysiaEditor();
  if (!editor) return;
  const selectionText = editor.document.getText(editor.selection).trim();
  if (!selectionText) {
    void vscode.window.showInformationMessage('Select ElysiaScript code to run.');
    return;
  }
  const terminal = getTerminal();
  terminal.show();
  terminal.sendText(`${shellQuote(resolveCompilerPath())} -e ${shellQuote(selectionText)}`);
}

async function updateDiagnostics(document: vscode.TextDocument, showStatus = false): Promise<void> {
  if (document.isUntitled) return;
  const compilerPath = resolveCompilerPath();
  const cwd = workspaceRootFor(document) ?? path.dirname(document.uri.fsPath);

  const output = await runCompiler(compilerPath, [document.uri.fsPath], cwd);
  const diagnostics = parseDiagnostics(output.stdout + output.stderr, document.uri.fsPath)
    .map((diagnostic) => toVsCodeDiagnostic(diagnostic));

  diagnosticCollection.set(document.uri, diagnostics);
  if (showStatus) {
    const label = diagnostics.length === 0 ? 'No diagnostics.' : `${diagnostics.length} diagnostic(s).`;
    void vscode.window.showInformationMessage(`ElysiaScript check finished: ${label}`);
  }
}

function runCompiler(command: string, args: string[], cwd: string): Promise<{ stdout: string; stderr: string; exitCode: number | null }> {
  return new Promise((resolve) => {
    childProcess.execFile(command, args, { cwd, windowsHide: true, maxBuffer: 1024 * 1024 }, (error, stdout, stderr) => {
      const exitCode = typeof (error as { code?: unknown } | null)?.code === 'number'
        ? (error as { code: number }).code
        : null;
      resolve({ stdout, stderr, exitCode });
    });
  });
}

function parseDiagnostics(output: string, defaultFile: string): ParsedDiagnostic[] {
  const lines = output.split(/\r?\n/);
  const diagnostics: ParsedDiagnostic[] = [];
  const headerPattern = /^(.*?):(\d+):(\d+):\s+(error|warning|note):\s+(.*)$/;

  for (let index = 0; index < lines.length; index += 1) {
    const match = headerPattern.exec(lines[index]);
    if (!match) continue;

    let length = 1;
    if (index + 2 < lines.length) {
      const caretLine = lines[index + 2];
      const caretIndex = caretLine.indexOf('^');
      if (caretIndex >= 0) {
        const tildes = caretLine.slice(caretIndex + 1).match(/^~*/)?.[0].length ?? 0;
        length = Math.max(1, tildes + 1);
      }
    }

    diagnostics.push({
      file: path.resolve(path.dirname(defaultFile), match[1]),
      line: Number(match[2]),
      column: Number(match[3]),
      severity: severityFromString(match[4]),
      message: match[5],
      length
    });
  }

  return diagnostics.filter((diagnostic) => sameFile(diagnostic.file, defaultFile));
}

function toVsCodeDiagnostic(parsed: ParsedDiagnostic): vscode.Diagnostic {
  const start = new vscode.Position(Math.max(0, parsed.line - 1), Math.max(0, parsed.column - 1));
  const end = start.translate(0, parsed.length);
  return new vscode.Diagnostic(new vscode.Range(start, end), parsed.message, parsed.severity);
}

function severityFromString(severity: string): vscode.DiagnosticSeverity {
  switch (severity) {
    case 'warning': return vscode.DiagnosticSeverity.Warning;
    case 'note': return vscode.DiagnosticSeverity.Information;
    default: return vscode.DiagnosticSeverity.Error;
  }
}

function sameFile(left: string, right: string): boolean {
  return path.normalize(left) === path.normalize(right);
}

async function requireElysiaEditor(): Promise<vscode.TextEditor | undefined> {
  const editor = vscode.window.activeTextEditor;
  if (!editor || !isElysiaDocument(editor.document)) {
    void vscode.window.showWarningMessage('Open an ElysiaScript .ely file first.');
    return undefined;
  }
  return editor;
}

function isElysiaDocument(document: vscode.TextDocument): boolean {
  return document.languageId === languageId || document.uri.fsPath.endsWith('.ely');
}

function shouldForceElysiaLanguage(document: vscode.TextDocument): boolean {
  return document.uri.scheme === 'file'
    && document.uri.fsPath.endsWith('.ely')
    && document.languageId !== languageId;
}

function getTerminal(): vscode.Terminal {
  return vscode.window.terminals.find((terminal) => terminal.name === 'ElysiaScript')
    ?? vscode.window.createTerminal('ElysiaScript');
}

function resolveCompilerPath(): string {
  const configured = getConfig().get<string>('compilerPath', '').trim();
  if (configured) return configured;

  const root = firstWorkspaceRoot();
  if (root) {
    const buildDirectory = getConfig().get<string>('buildDirectory', 'Build/Mac/Debug');
    const candidates = [
      path.join(root, buildDirectory, executableName('elysc')),
      path.join(root, 'Build', 'Mac', 'Debug', executableName('elysc')),
      path.join(root, 'build', executableName('elysc'))
    ];
    for (const candidate of candidates) {
      if (fs.existsSync(candidate)) return candidate;
    }
  }

  return executableName('elysc');
}

function executableName(name: string): string {
  return os.platform() === 'win32' ? `${name}.exe` : name;
}

function workspaceRootFor(document: vscode.TextDocument): string | undefined {
  return vscode.workspace.getWorkspaceFolder(document.uri)?.uri.fsPath ?? firstWorkspaceRoot();
}

function firstWorkspaceRoot(): string | undefined {
  return vscode.workspace.workspaceFolders?.[0]?.uri.fsPath;
}

function getConfig(): vscode.WorkspaceConfiguration {
  return vscode.workspace.getConfiguration('elysiaScript');
}

function shellQuote(value: string): string {
  if (os.platform() === 'win32') {
    return `"${value.replace(/"/g, '\\"')}"`;
  }
  return `'${value.replace(/'/g, `'\\''`)}'`;
}

class ElysiaDocumentSymbolProvider implements vscode.DocumentSymbolProvider {
  provideDocumentSymbols(document: vscode.TextDocument): vscode.DocumentSymbol[] {
    const symbols: vscode.DocumentSymbol[] = [];
    const stack: Array<{ symbol: vscode.DocumentSymbol; depth: number }> = [];

    for (let lineNumber = 0; lineNumber < document.lineCount; lineNumber += 1) {
      const line = document.lineAt(lineNumber);
      const symbol = symbolFromLine(line);
      if (!symbol) continue;

      const depth = leadingSpaceCount(line.text);
      while (stack.length > 0 && stack[stack.length - 1].depth >= depth) {
        stack.pop();
      }

      if (stack.length > 0) {
        stack[stack.length - 1].symbol.children.push(symbol);
      } else {
        symbols.push(symbol);
      }
      stack.push({ symbol, depth });
    }

    return symbols;
  }
}

class ElysiaHoverProvider implements vscode.HoverProvider {
  provideHover(document: vscode.TextDocument, position: vscode.Position): vscode.Hover | undefined {
    const range = document.getWordRangeAtPosition(position, /[#.]?[A-Za-z_][A-Za-z0-9_]*/);
    if (!range) return undefined;
    const word = document.getText(range);
    const text = hoverText(word);
    return text ? new vscode.Hover(new vscode.MarkdownString(text), range) : undefined;
  }
}

class ElysiaSemanticTokensProvider implements vscode.DocumentSemanticTokensProvider {
  provideDocumentSemanticTokens(document: vscode.TextDocument): vscode.SemanticTokens {
    const builder = new vscode.SemanticTokensBuilder(semanticLegend);

    for (let lineNumber = 0; lineNumber < document.lineCount; lineNumber += 1) {
      const line = document.lineAt(lineNumber).text;
      for (const token of semanticTokensFromLine(line, lineNumber)) {
        const typeIndex = semanticTokenTypes.indexOf(token.type);
        if (typeIndex >= 0) {
          builder.push(token.line, token.start, token.length, typeIndex, 0);
        }
      }
    }

    return builder.build();
  }
}

interface SemanticToken {
  line: number;
  start: number;
  length: number;
  type: string;
}

function semanticTokensFromLine(text: string, line: number): SemanticToken[] {
  const tokens: SemanticToken[] = [];

  const commentIndex = text.indexOf('//');
  const code = commentIndex >= 0 ? text.slice(0, commentIndex) : text;
  if (commentIndex >= 0) {
    tokens.push({ line, start: commentIndex, length: text.length - commentIndex, type: 'comment' });
  }

  const patterns: Array<[RegExp, string]> = [
    [/\b(let|static|intrinsic|use|func|struct|enum|trait|extend|associated|module|import|export|macro|where|forall|if|else|guard|match|case|return|throw|try|catch|await|and|or|not|mut|ref|owned|shared|weak|async|some|any|inout)\b/g, 'keyword'],
    [/\b(Int|Float|String|Bool|Char|Path|Nil|Type|IOError|ProcessResult|DeclNode|ExprNode|StmtNode|TypeNode|PatternNode|ASTNode|TokenStream|[A-Z][A-Za-z0-9_]*)\b/g, 'type'],
    [/\b(?:[0-9]+\.[0-9]*|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\b|\b[0-9]+\b/g, 'number'],
    [/"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'/g, 'string'],
    [/\.[A-Za-z_][A-Za-z0-9_]*\b|\.[0-9]+\b/g, 'property'],
    [/#[A-Za-z_][A-Za-z0-9_.]*\b|@[A-Za-z_][A-Za-z0-9_.]*\b/g, 'macro'],
    [/\|>|->|=>|\.\.\.|\.\.|\?\?|\?\.|==|!=|<=|>=|\+=|-=|\*=|\/=|%=|=|<|>|\+|-(?!>)|\*|\/|%|\?|!|\||&|~/g, 'operator'],
    [/\b([A-Za-z_][A-Za-z0-9_]*)\s*(?=\()/g, 'function']
  ];

  for (const [pattern, type] of patterns) {
    for (const match of code.matchAll(pattern)) {
      if (match.index === undefined) continue;
      const value = match[1] ?? match[0];
      const start = match.index + match[0].indexOf(value);
      tokens.push({ line, start, length: value.length, type });
    }
  }

  return withoutOverlaps(tokens.sort((left, right) => left.start - right.start || right.length - left.length));
}

function withoutOverlaps(tokens: SemanticToken[]): SemanticToken[] {
  const result: SemanticToken[] = [];
  let previousEnd = -1;

  for (const token of tokens) {
    if (token.start < previousEnd) continue;
    result.push(token);
    previousEnd = token.start + token.length;
  }

  return result;
}

function symbolFromLine(line: vscode.TextLine): vscode.DocumentSymbol | undefined {
  const text = line.text.trim();
  if (text.startsWith('//')) return undefined;

  const patterns: Array<[RegExp, vscode.SymbolKind, string]> = [
    [/^let\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*func\b/, vscode.SymbolKind.Function, 'function'],
    [/^let\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*struct\b/, vscode.SymbolKind.Struct, 'struct'],
    [/^let\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*enum\b/, vscode.SymbolKind.Enum, 'enum'],
    [/^let\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*trait\b/, vscode.SymbolKind.Interface, 'trait'],
    [/^let\s+([A-Za-z_][A-Za-z0-9_]*)\b/, vscode.SymbolKind.Variable, 'binding'],
    [/^func\s+([A-Za-z_][A-Za-z0-9_]*)\b/, vscode.SymbolKind.Function, 'function'],
    [/^extend\s+([A-Za-z_][A-Za-z0-9_.]*)\b/, vscode.SymbolKind.Namespace, 'extend'],
    [/^import\s+([A-Za-z_][A-Za-z0-9_.]*)\b/, vscode.SymbolKind.Module, 'import'],
    [/^macro\s+([A-Za-z_][A-Za-z0-9_]*)\b/, vscode.SymbolKind.Function, 'macro'],
    [/^([A-Za-z_][A-Za-z0-9_]*)\s*\{\s*get\b/, vscode.SymbolKind.Property, 'property']
  ];

  for (const [pattern, kind, detail] of patterns) {
    const match = pattern.exec(text);
    if (!match) continue;
    const start = line.text.indexOf(match[1]);
    const range = new vscode.Range(line.lineNumber, start, line.lineNumber, start + match[1].length);
    const fullRange = line.range;
    return new vscode.DocumentSymbol(match[1], detail, kind, fullRange, range);
  }

  return undefined;
}

function leadingSpaceCount(text: string): number {
  return text.length - text.trimStart().length;
}

function hoverText(word: string): string | undefined {
  const entries = new Map<string, string>([
    ['let', 'Declares an immutable or mutable binding. Use `let name : mut Type = value` for mutable storage.'],
    ['func', 'Defines a function value. Parameters use dotted names, for example `func (.x Int) -> Int { x }`.'],
    ['struct', 'Creates a struct type value. In expression position the type object is still a value.'],
    ['enum', 'Creates an enum type value with named variants.'],
    ['trait', 'Declares an interface-like contract for later implementation.'],
    ['extend', 'Adds methods or properties to an existing type.'],
    ['ref', 'Creates or names a first-class reference. Escaping refs are checked by lifetime rules.'],
    ['mut', 'Marks a binding, parameter, or reference as mutable.'],
    ['forall', 'Introduces a generic type parameter.'],
    ['import', 'Imports a module member or namespace from the standard library or source path.'],
    ['match', 'Pattern matches over values such as enums.'],
    ['macro', 'Declares a user macro used by decorators or DSL blocks.'],
    ['#shell', 'Standard-library DSL block for shell-oriented code.'],
    ['#query', 'Standard-library DSL block for query pipelines.'],
    ['.value', 'Dereferences or updates the target behind a first-class ref.']
  ]);

  return entries.get(word);
}
