import test from 'node:test';
import assert from 'node:assert/strict';
import { keyName, sendShortcut } from '../web/shortcuts.js';

test('each kind of shortcut goes out the right way', () => {
  const calls = [];
  const input = {
    keyChord: (codes) => calls.push(['chord', ...codes]),
    sendSas: () => calls.push(['sas']),
  };
  sendShortcut(input, ['ControlLeft', 'KeyT']);
  sendShortcut(input, ['MetaLeft', 'KeyV']);
  sendShortcut(input, ['SAS']);
  assert.deepEqual(calls, [
    ['chord', 'ControlLeft', 'KeyT'],
    ['chord', 'MetaLeft', 'KeyV'],
    ['sas'],
  ]);
});

test('keys are named the way the remote computer names them', () => {
  assert.equal(keyName('MetaLeft', 'windows'), 'Win');
  assert.equal(keyName('MetaLeft', 'linux'), 'Super');
  assert.equal(keyName('KeyT', 'windows'), 'T');
});
