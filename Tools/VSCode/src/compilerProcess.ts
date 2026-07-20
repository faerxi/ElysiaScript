import { execFile, type ChildProcess, type ExecFileException } from 'node:child_process';
import * as path from 'node:path';

export const compilerTimeoutMs = 10_000;
export const compilerMaxBuffer = 1024 * 1024;

export type DiagnosticSeverity = 'error' | 'warning' | 'note';

export interface ParsedDiagnostic {
  file: string;
  line: number;
  column: number;
  severity: DiagnosticSeverity;
  message: string;
  length: number;
  isTruncation?: boolean;
}

export interface CompilerResult {
  stdout: string;
  stderr: string;
  exitCode: number | null;
}

export type CompilerProcessErrorKind = 'cancelled' | 'timeout' | 'maxBuffer' | 'execution';

export class CompilerProcessError extends Error {
  constructor(
    readonly kind: CompilerProcessErrorKind,
    message: string,
    options?: ErrorOptions
  ) {
    super(message, options);
    this.name = 'CompilerProcessError';
  }
}

interface ActiveProcess {
  child: ChildProcess;
  cancelled: boolean;
  finished: Promise<void>;
  markFinished: () => void;
}

interface CompilerProcessOptions {
  timeoutMs?: number;
  maxBuffer?: number;
}

export class CompilerProcessRunner {
  private readonly active = new Map<string, ActiveProcess>();
  private readonly generations = new Map<string, number>();
  private readonly timeoutMs: number;
  private readonly maxBuffer: number;
  private disposed = false;

  constructor(options: CompilerProcessOptions = {}) {
    this.timeoutMs = options.timeoutMs ?? compilerTimeoutMs;
    this.maxBuffer = options.maxBuffer ?? compilerMaxBuffer;
  }

  get activeCount(): number {
    return this.active.size;
  }

  run(key: string, command: string, args: readonly string[], cwd?: string): Promise<CompilerResult> {
    const generation = (this.generations.get(key) ?? 0) + 1;
    this.generations.set(key, generation);
    const previous = this.active.get(key);
    if (previous) this.stop(previous);

    return this.startAfterPrevious(previous, generation, key, command, args, cwd);
  }

  private async startAfterPrevious(
    previous: ActiveProcess | undefined,
    generation: number,
    key: string,
    command: string,
    args: readonly string[],
    cwd: string | undefined
  ): Promise<CompilerResult> {
    await previous?.finished;
    if (this.disposed || this.generations.get(key) !== generation) {
      throw new CompilerProcessError('cancelled', 'Compiler process was cancelled.');
    }

    return new Promise((resolve, reject) => {
      let entry: ActiveProcess;
      const callback = (error: ExecFileException | null, stdout: string, stderr: string): void => {
        entry.markFinished();
        if (this.active.get(key) === entry) {
          this.active.delete(key);
        }

        if (entry.cancelled) {
          reject(new CompilerProcessError('cancelled', 'Compiler process was cancelled.'));
          return;
        }

        if (!error) {
          resolve({ stdout, stderr, exitCode: 0 });
          return;
        }

        if (error.code === 'ERR_CHILD_PROCESS_STDIO_MAXBUFFER'
          || error.message.includes('maxBuffer')) {
          reject(new CompilerProcessError(
            'maxBuffer',
            `Compiler output exceeded the ${this.maxBuffer} bytes limit.`,
            { cause: error }
          ));
          return;
        }

        if (error.killed) {
          reject(new CompilerProcessError(
            'timeout',
            `Compiler process timed out after ${this.timeoutMs} ms.`,
            { cause: error }
          ));
          return;
        }

        if (typeof error.code === 'number') {
          resolve({ stdout, stderr, exitCode: error.code });
          return;
        }

        reject(new CompilerProcessError(
          'execution',
          `Unable to start compiler: ${error.message}`,
          { cause: error }
        ));
      };

      try {
        let markFinished!: () => void;
        const finished = new Promise<void>((finish) => {
          markFinished = finish;
        });
        const child = execFile(command, [...args], {
          cwd,
          windowsHide: true,
          timeout: this.timeoutMs,
          maxBuffer: this.maxBuffer,
          encoding: 'utf8'
        }, callback);
        entry = { child, cancelled: false, finished, markFinished };
        this.active.set(key, entry);
      } catch (error) {
        reject(new CompilerProcessError(
          'execution',
          `Unable to start compiler: ${error instanceof Error ? error.message : String(error)}`,
          { cause: error }
        ));
      }
    });
  }

  cancel(key: string): void {
    this.generations.set(key, (this.generations.get(key) ?? 0) + 1);
    const entry = this.active.get(key);
    if (!entry) return;

    this.stop(entry);
  }

  private stop(entry: ActiveProcess): void {
    entry.cancelled = true;
    entry.child.kill();
  }

  dispose(): void {
    this.disposed = true;
    for (const key of [...this.active.keys()]) {
      this.cancel(key);
    }
  }
}

interface CompilerResolutionOptions {
  workspaceTrusted: boolean;
  configuredPath: string;
  workspaceRoot: string | undefined;
  buildDirectory: string;
  extensionRoot: string;
  exists: (candidate: string) => boolean;
  platform?: NodeJS.Platform;
}

export function resolveCompiler(options: CompilerResolutionOptions): string | undefined {
  const executable = options.platform === 'win32' || (!options.platform && process.platform === 'win32')
    ? 'elysc.exe'
    : 'elysc';
  const extensionCandidates = [
    path.join(options.extensionRoot, 'bin', executable),
    path.join(options.extensionRoot, executable)
  ];

  if (!options.workspaceTrusted) {
    return extensionCandidates.find(options.exists);
  }

  const configured = options.configuredPath.trim();
  if (configured) return configured;

  if (options.workspaceRoot) {
    const candidates = [
      path.join(options.workspaceRoot, options.buildDirectory, executable),
      path.join(options.workspaceRoot, 'Build', 'Mac', 'Debug', executable),
      path.join(options.workspaceRoot, 'build', executable)
    ];
    for (const candidate of candidates) {
      if (options.exists(candidate)) return candidate;
    }
  }

  for (const candidate of extensionCandidates) {
    if (options.exists(candidate)) return candidate;
  }

  return executable;
}

export function runFileArguments(filePath: string): string[] {
  return [filePath];
}

export function runSelectionArguments(selectionText: string): string[] {
  return ['-e', selectionText];
}

interface VersionedCompilerOptions {
  runner: CompilerProcessRunner;
  key: string;
  version: number;
  currentVersion: () => number;
  command: string;
  args: readonly string[];
  cwd?: string;
}

export async function runVersionedCompiler(
  options: VersionedCompilerOptions
): Promise<CompilerResult | undefined> {
  const result = await options.runner.run(
    options.key,
    options.command,
    options.args,
    options.cwd
  );
  return options.currentVersion() === options.version ? result : undefined;
}

export function parseDiagnostics(
  output: string,
  defaultFile: string,
  maxDiagnostics: number
): ParsedDiagnostic[] {
  const diagnostics: ParsedDiagnostic[] = [];
  const limit = Math.max(1, Math.floor(maxDiagnostics));
  const headerPattern = /^(.*):(\d+):(\d+):\s+(error|warning|note):\s+(.*)$/;
  let offset = 0;

  while (offset <= output.length) {
    const current = readLine(output, offset);
    offset = current.nextOffset;
    const match = headerPattern.exec(current.text);
    if (!match) {
      if (current.done) break;
      continue;
    }

    const diagnosticFile = resolveDiagnosticPath(match[1], defaultFile);
    if (!sameFile(diagnosticFile, defaultFile)) {
      if (current.done) break;
      continue;
    }

    if (diagnostics.length >= limit) {
      diagnostics.push({
        file: defaultFile,
        line: 1,
        column: 1,
        severity: 'note',
        message: `Diagnostics truncated after ${limit} entries.`,
        length: 1,
        isTruncation: true
      });
      break;
    }

    const sourceLine = readLine(output, current.nextOffset);
    const caretLine = readLine(output, sourceLine.nextOffset).text;
    const caretIndex = caretLine.indexOf('^');
    const tildes = caretIndex < 0
      ? 0
      : caretLine.slice(caretIndex + 1).match(/^~*/)?.[0].length ?? 0;
    diagnostics.push({
      file: diagnosticFile,
      line: Number(match[2]),
      column: Number(match[3]),
      severity: match[4] as DiagnosticSeverity,
      message: match[5],
      length: caretIndex < 0 ? 1 : Math.max(1, tildes + 1)
    });

    if (current.done) break;
  }

  return diagnostics;
}

interface Line {
  text: string;
  nextOffset: number;
  done: boolean;
}

function readLine(output: string, offset: number): Line {
  const newline = output.indexOf('\n', offset);
  if (newline < 0) {
    const text = output.slice(offset).replace(/\r$/, '');
    return { text, nextOffset: output.length + 1, done: true };
  }

  const text = output.slice(offset, newline).replace(/\r$/, '');
  return { text, nextOffset: newline + 1, done: false };
}

function resolveDiagnosticPath(file: string, defaultFile: string): string {
  if (isWindowsPath(file)) return path.win32.normalize(file);
  if (path.posix.isAbsolute(file)) return path.posix.normalize(file);
  if (isWindowsPath(defaultFile)) {
    return path.win32.resolve(path.win32.dirname(defaultFile), file);
  }
  return path.resolve(path.dirname(defaultFile), file);
}

function sameFile(left: string, right: string): boolean {
  if (isWindowsPath(left) || isWindowsPath(right)) {
    return path.win32.normalize(left).toLowerCase() === path.win32.normalize(right).toLowerCase();
  }
  return path.normalize(left) === path.normalize(right);
}

function isWindowsPath(file: string): boolean {
  return /^[A-Za-z]:[\\/]/.test(file) || file.startsWith('\\\\');
}
