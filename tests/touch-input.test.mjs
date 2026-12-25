import test from 'node:test';
import assert from 'node:assert/strict';

// input.js with just enough of the DOM to play touches on a phone.
class Node extends EventTarget {
  constructor() {
    super();
    this.style = {};
    this.dataset = {};
    this.hidden = false;
    this.value = '';
    this.inputMode = '';
    this.classList = { add() {}, remove() {}, toggle() {}, contains: () => false };
  }
  append() {}
  setAttribute() {}
  getBoundingClientRect() { return { left: 0, top: 0, width: 0, height: 0, right: 0, bottom: 0 }; }
  contains(node) { return node === this; }
  focus() {
    const previous = document.activeElement;
    if (previous === this) return;
    document.activeElement = this;
    previous?.dispatchEvent(new Event('blur'));
    this.dispatchEvent(new Event('focus'));
  }
  blur() {
    if (document.activeElement !== this) return;
    document.activeElement = document.body;
    this.dispatchEvent(new Event('blur'));
  }
}

let loads = 0;
async function phone(t, mode) {
  const original = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
  Object.defineProperty(globalThis, 'navigator', {
    configurable: true,
    value: { userAgent: 'Mozilla/5.0 (Linux; Android 16; wv) Chrome/145.0.0.0 Mobile', platform: 'Linux aarch64', language: 'ko-KR' },
  });
  t.after(() => Object.defineProperty(globalThis, 'navigator', original));
  globalThis.window = new EventTarget();
  globalThis.document = Object.assign(new EventTarget(), {
    body: new Node(), documentElement: new Node(), hidden: false, getElementById: () => null, createElement: () => new Node(),
  });
  globalThis.requestAnimationFrame = () => 1;
  globalThis.cancelAnimationFrame = () => {};
  document.activeElement = document.body;
  const { installInput } = await import(`../web/input.js?touch=${loads += 1}`);
  // The inertia after a scroll must not depend on how fast the test runs.
  let now = 1000;
  t.mock.method(performance, 'now', () => now);
  t.mock.timers.enable({ apis: ['setTimeout'] });

  const stage = new Node();
  const softKeyboard = new Node();
  const box = { left: 0, top: 0, width: 400, height: 225, right: 400, bottom: 225 };
  const sent = [];
  const input = installInput({
    stage, softKeyboard, touchCursor: new Node(), touchViewer: true,
    zoom: { frame: box, viewport: box, scale: 1, isZoomed: false, keyboardInset: 0, zoomAt() {}, panBy() {} },
    mode: () => mode, getHost: () => ({ platform: 'windows' }), getSwapCtrlCmd: () => false,
    send: (data) => { sent.push(data); return true; }, cancelPending() {},
  });
  stage.focus();
  sent.length = 0;

  const touch = (type, ...points) => stage.dispatchEvent(Object.assign(new Event(type, { cancelable: true }), {
    targetTouches: points.map(([clientX, clientY]) => ({ clientX, clientY })),
  }));
  const wait = (ms) => { now += ms; t.mock.timers.tick(ms); };
  // Moves of the pointer are left out: every gesture has some.
  const log = () => sent.filter((e) => e.action !== 'move').map((e) => {
    if (e.type === 'text') return e.text;
    if (e.type === 'wheel') return `wheel ${e.dx},${e.dy}`;
    return `${e.action} ${e.code ?? e.button}`;
  });
  const compose = (text) => {
    if (!softKeyboard.composing) softKeyboard.dispatchEvent(new Event('compositionstart'));
    softKeyboard.composing = true;
    softKeyboard.value = softKeyboard.value.replace(/[^\u200b]*$/, text);
    softKeyboard.dispatchEvent(Object.assign(new Event('input'), { inputType: 'insertCompositionText', isComposing: true }));
  };
  return { input, sent, log, touch, wait, compose, softKeyboard };
}

for (const mode of ['mouse', 'direct']) {
  test(`${mode}: a tap clicks and a tap with two fingers clicks the right button`, async (t) => {
    const { log, touch, wait } = await phone(t, mode);
    touch('touchstart', [100, 100]);
    touch('touchend');
    wait(200);
    assert.deepEqual(log(), ['down 0', 'up 0']);
    touch('touchstart', [100, 100]);
    touch('touchstart', [100, 100], [160, 100]);
    touch('touchend', [160, 100]);
    touch('touchend');
    wait(200);
    assert.deepEqual(log().slice(2), ['down 2', 'up 2']);
  });

  test(`${mode}: two fingers scroll`, async (t) => {
    const { log, touch, wait } = await phone(t, mode);
    touch('touchstart', [100, 100], [160, 100]);
    wait(16);
    touch('touchmove', [100, 120], [160, 120]);
    wait(16);
    touch('touchmove', [100, 150], [160, 150]);
    touch('touchend');
    const wheel = log();
    assert.ok(wheel.length > 0 && wheel.every((entry) => /^wheel -?0,-\d/.test(entry)), wheel.join(' | '));
  });

  test(`${mode}: holding still and then moving drags`, async (t) => {
    const { sent, log, touch, wait } = await phone(t, mode);
    touch('touchstart', [100, 100]);
    wait(500);
    assert.deepEqual(log(), ['down 0']);
    touch('touchmove', [140, 100]);
    wait(16);
    touch('touchmove', [180, 100]);
    assert.equal(sent.at(-1).action, 'move');
    assert.equal(sent.at(-1).buttons, 1);
    touch('touchend');
    assert.deepEqual(log(), ['down 0', 'up 0']);
  });
}

test('a touch on the screen sends the waiting syllable first', async (t) => {
  const { input, log, touch, wait, compose, softKeyboard } = await phone(t, 'mouse');
  input.openSoftKeyboard();
  compose('하');
  compose('한');
  assert.deepEqual(log(), []);
  touch('touchstart', [100, 100]);
  touch('touchend');
  wait(500);
  assert.deepEqual(log(), ['한', 'down 0', 'up 0']);
  assert.equal(document.activeElement, softKeyboard);
});

test('Ctrl from the key bar and the first letter of a word make a shortcut', async (t) => {
  const { input, log, compose, softKeyboard } = await phone(t, 'mouse');
  input.openSoftKeyboard();
  compose('가');
  input.toggleModifier('ControlLeft');
  assert.deepEqual(log(), ['가', 'down ControlLeft']);
  softKeyboard.composing = false;
  compose('a');
  assert.deepEqual(log().slice(2), ['down KeyA', 'up KeyA', 'up ControlLeft']);
  assert.equal(input.hasModifier('ControlLeft'), false);
});

test('leaving the page or the keyboard sends the waiting syllable, a lost connection does not', async (t) => {
  const { input, log, wait, compose, softKeyboard } = await phone(t, 'mouse');
  input.openSoftKeyboard();
  compose('가');
  document.hidden = true;
  document.dispatchEvent(new Event('visibilitychange'));
  document.hidden = false;
  assert.deepEqual(log(), ['가']);
  softKeyboard.composing = false;
  compose('나');
  input.closeSoftKeyboard();
  wait(500);
  assert.deepEqual(log(), ['가', '나']);
  input.openSoftKeyboard();
  softKeyboard.composing = false;
  compose('다');
  input.releaseAll(false);
  wait(500);
  assert.deepEqual(log(), ['가', '나']);
});

test('a correction is sent as Backspace keys in front of the new text', async (t) => {
  const { input, log, compose } = await phone(t, 'mouse');
  input.openSoftKeyboard();
  compose('teh');
  compose('the ');
  assert.deepEqual(log(), ['teh', 'down Backspace', 'up Backspace', 'down Backspace', 'up Backspace', 'he ']);
});
