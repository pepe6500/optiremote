import assert from 'node:assert/strict';
import test from 'node:test';
import { installSoftKeyboard } from '../web/input-soft-keyboard.js';

function setup() {
  const sent = [];
  const field = Object.assign(new EventTarget(), { value: '\u200b' });
  installSoftKeyboard({
    softKeyboard: field,
    latched: new Set(),
    send: ({ text }) => sent.push(text),
    keyTap: (code) => sent.push(code),
  });
  const fire = (type, props = {}) => field.dispatchEvent(Object.assign(new Event(type, { cancelable: true }), props));
  const compose = (text) => {
    fire('compositionstart');
    field.value = '\u200b' + text;
    fire('input', { isComposing: true });
  };
  return { sent, field, fire, compose };
}

const nextTask = () => new Promise((resolve) => setTimeout(resolve, 5));

test('Enter pressed while a syllable is being composed goes out after the syllable', async () => {
  const { sent, fire, compose } = setup();
  compose('한');
  fire('compositionend');
  fire('beforeinput', { inputType: 'insertLineBreak' });
  await nextTask();
  assert.deepEqual(sent, ['한', 'Enter']);
});

test('a finished syllable is sent once even without another key', async () => {
  const { sent, field, fire, compose } = setup();
  compose('글');
  fire('compositionend');
  await nextTask();
  assert.deepEqual(sent, ['글']);
  assert.equal(field.value, '\u200b');
});

test('a cancelled composition is not sent by the next key', async () => {
  const { sent, fire, compose } = setup();
  compose('한');
  fire('blur');
  fire('compositionend');
  fire('beforeinput', { inputType: 'deleteContentBackward' });
  await nextTask();
  assert.deepEqual(sent, ['Backspace']);
});
