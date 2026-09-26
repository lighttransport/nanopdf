import assert from 'node:assert/strict';
import test from 'node:test';
import { parsePageSelection, targetMiBToBytes } from '../src/authoring-utils.js';

test('page ranges preserve requested order and allow repeated pages', () => {
  assert.deepEqual(parsePageSelection('3, 1-2, 3', 4), [2, 0, 1, 2]);
  assert.equal(parsePageSelection('all'), null);
  assert.equal(parsePageSelection('  '), null);
  for (const invalid of ['0', '3-1', '1,,2', '-1', '1x', '5']) {
    assert.throws(() => parsePageSelection(invalid, 4));
  }
});

test('target size accepts positive MiB only', () => {
  assert.equal(targetMiBToBytes(''), 0);
  assert.equal(targetMiBToBytes('1.5'), 1572864);
  assert.throws(() => targetMiBToBytes('-1'));
  assert.throws(() => targetMiBToBytes('5000'));
});
