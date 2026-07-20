import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import test from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';

import {
  CompilerProcessError,
  CompilerProcessRunner,
  resolveCompiler,
  runFileArguments,
  runVersionedCompiler,
  runSelectionArguments
} from '../compilerProcess.js';

const node = process.execPath;

test('starting a new process for a document cancels the previous process', async () => {
  const runner = new CompilerProcessRunner({ timeoutMs: 1000, maxBuffer: 1024 * 1024 });
  const first = runner.run('file:///example.ely', node, ['-e', 'setTimeout(() => {}, 500)']);
  const second = runner.run('file:///example.ely', node, ['-e', 'process.stdout.write("latest")']);

  await assert.rejects(first, (error: unknown) =>
    error instanceof CompilerProcessError && error.kind === 'cancelled');
  assert.equal((await second).stdout, 'latest');
  assert.equal(runner.activeCount, 0);
});

test('waits for a cancelled document process to exit before starting its replacement', async () => {
  const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'elysia-vscode-test-'));
  const marker = path.join(directory, 'active');
  const runner = new CompilerProcessRunner({ timeoutMs: 1000, maxBuffer: 1024 * 1024 });
  const firstScript = [
    'const fs = require("node:fs")',
    `const marker = ${JSON.stringify(marker)}`,
    'fs.writeFileSync(marker, "active")',
    'process.on("SIGTERM", () => setTimeout(() => { fs.unlinkSync(marker); process.exit(0) }, 80))',
    'setTimeout(() => {}, 500)'
  ].join(';');
  const secondScript = `process.stdout.write(require("node:fs").existsSync(${JSON.stringify(marker)}) ? "overlap" : "clean")`;

  try {
    const first = runner.run('file:///serial.ely', node, ['-e', firstScript]);
    await waitForFile(marker);
    const second = runner.run('file:///serial.ely', node, ['-e', secondScript]);

    await assert.rejects(first, (error: unknown) =>
      error instanceof CompilerProcessError && error.kind === 'cancelled');
    assert.equal((await second).stdout, 'clean');
  } finally {
    runner.dispose();
    fs.rmSync(directory, { recursive: true, force: true });
  }
});

test('discards compiler output when the document version changes', async () => {
  const runner = new CompilerProcessRunner({ timeoutMs: 1000, maxBuffer: 1024 * 1024 });
  let version = 4;
  const result = runVersionedCompiler({
    runner,
    key: 'file:///versioned.ely',
    version,
    currentVersion: () => version,
    command: node,
    args: ['-e', 'setTimeout(() => process.stdout.write("stale"), 40)']
  });

  version = 5;

  assert.equal(await result, undefined);
});

test('reports compiler timeouts clearly and cleans up the process', async () => {
  const runner = new CompilerProcessRunner({ timeoutMs: 20, maxBuffer: 1024 * 1024 });

  await assert.rejects(
    runner.run('file:///timeout.ely', node, ['-e', 'setTimeout(() => {}, 500)']),
    (error: unknown) =>
      error instanceof CompilerProcessError
      && error.kind === 'timeout'
      && /20 ms/.test(error.message)
  );
  assert.equal(runner.activeCount, 0);
});

test('reports maxBuffer overflow clearly and cleans up the process', async () => {
  const runner = new CompilerProcessRunner({ timeoutMs: 1000, maxBuffer: 1024 });

  await assert.rejects(
    runner.run('file:///large.ely', node, ['-e', 'process.stdout.write("x".repeat(8192))']),
    (error: unknown) =>
      error instanceof CompilerProcessError
      && error.kind === 'maxBuffer'
      && /1024 bytes/.test(error.message)
  );
  assert.equal(runner.activeCount, 0);
});

test('dispose cancels every active compiler process', async () => {
  const runner = new CompilerProcessRunner({ timeoutMs: 1000, maxBuffer: 1024 * 1024 });
  const first = runner.run('file:///one.ely', node, ['-e', 'setTimeout(() => {}, 500)']);
  const second = runner.run('file:///two.ely', node, ['-e', 'setTimeout(() => {}, 500)']);
  const firstRejected = assert.rejects(first, (error: unknown) =>
    error instanceof CompilerProcessError && error.kind === 'cancelled');
  const secondRejected = assert.rejects(second, (error: unknown) =>
    error instanceof CompilerProcessError && error.kind === 'cancelled');

  runner.dispose();

  await Promise.all([firstRejected, secondRejected]);
  assert.equal(runner.activeCount, 0);
});

test('untrusted workspaces can only use an extension-owned compiler', () => {
  const extensionRoot = path.join(path.sep, 'extension');
  const extensionCompiler = path.join(extensionRoot, 'bin', process.platform === 'win32' ? 'elysc.exe' : 'elysc');
  const exists = (candidate: string): boolean => candidate === extensionCompiler;

  assert.equal(resolveCompiler({
    workspaceTrusted: false,
    configuredPath: path.join(path.sep, 'workspace', 'configured-elysc'),
    workspaceRoot: path.join(path.sep, 'workspace'),
    buildDirectory: 'Build/Debug',
    extensionRoot,
    exists
  }), extensionCompiler);

  assert.equal(resolveCompiler({
    workspaceTrusted: false,
    configuredPath: path.join(path.sep, 'workspace', 'configured-elysc'),
    workspaceRoot: path.join(path.sep, 'workspace'),
    buildDirectory: 'Build/Debug',
    extensionRoot,
    exists: () => false
  }), undefined);
});

test('trusted workspaces preserve configured compiler resolution', () => {
  const configuredPath = path.join(path.sep, 'tools', 'elysc');
  const extensionRoot = path.join(path.sep, 'extension');
  const extensionCompiler = path.join(extensionRoot, 'bin', process.platform === 'win32' ? 'elysc.exe' : 'elysc');

  assert.equal(resolveCompiler({
    workspaceTrusted: true,
    configuredPath,
    workspaceRoot: path.join(path.sep, 'workspace'),
    buildDirectory: 'Build/Debug',
    extensionRoot,
    exists: (candidate) => candidate === extensionCompiler
  }), configuredPath);
});

test('run arguments preserve file and selection execution semantics', () => {
  const file = String.raw`C:\work & tests\sample.ely`;
  const selection = 'println("a; b && c")';

  assert.deepEqual(runFileArguments(file), [file]);
  assert.deepEqual(runSelectionArguments(selection), ['-e', selection]);
});

async function waitForFile(file: string): Promise<void> {
  for (let attempt = 0; attempt < 50; attempt += 1) {
    if (fs.existsSync(file)) return;
    await delay(10);
  }
  throw new Error(`Timed out waiting for ${file}`);
}
