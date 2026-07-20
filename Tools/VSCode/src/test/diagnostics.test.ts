import assert from 'node:assert/strict';
import path from 'node:path';
import test from 'node:test';

import { parseDiagnostics } from '../compilerProcess.js';

test('parses Unix paths and source ranges', () => {
  const file = '/tmp/project/example.ely';
  const output = `${file}:3:5: error: unexpected token\n  bad\n    ^~~\n`;

  assert.deepEqual(parseDiagnostics(output, file, 10), [{
    file,
    line: 3,
    column: 5,
    severity: 'error',
    message: 'unexpected token',
    length: 3
  }]);
});

test('parses Windows and colon-containing paths without splitting at the drive colon', () => {
  const windowsFile = String.raw`C:\work:copy\example.ely`;
  const output = `${windowsFile}:12:7: warning: suspicious expression\r\n`;

  assert.deepEqual(parseDiagnostics(output, windowsFile, 10), [{
    file: windowsFile,
    line: 12,
    column: 7,
    severity: 'warning',
    message: 'suspicious expression',
    length: 1
  }]);
});

test('resolves relative diagnostic paths from the checked file', () => {
  const file = path.join('/tmp', 'project', 'src', 'example.ely');
  const output = `example.ely:1:1: note: context\n`;

  assert.equal(parseDiagnostics(output, file, 10)[0]?.file, file);
});

test('retains at most maxDiagnostics actual diagnostics and one truncation notice', () => {
  const file = '/tmp/project/example.ely';
  const output = Array.from(
    { length: 1000 },
    (_, index) => `${file}:${index + 1}:1: error: failure ${index + 1}`
  ).join('\n');

  const diagnostics = parseDiagnostics(output, file, 3);

  assert.equal(diagnostics.length, 4);
  assert.deepEqual(diagnostics.slice(0, 3).map(({ message }) => message), [
    'failure 1',
    'failure 2',
    'failure 3'
  ]);
  assert.equal(diagnostics[3]?.isTruncation, true);
  assert.match(diagnostics[3]?.message ?? '', /3/);
});
