import test from 'node:test';
import assert from 'node:assert/strict';

// input.js needs only a few DOM pieces to handle hardware keys.
class Node extends EventTarget {
  constructor() {
    super();
    this.style = {};
    this.dataset = {};
    this.hidden = false;
    this.classList = { add() {}, remove() {}, toggle() {}, contains: () => false };
  }
  append() {}
  remove() {}
  setAttribute() {}
  removeAttribute() {}
  focus() { document.activeElement = this; }
  blur() {}
  contains(node) { return node === this; }
  closest() { return null; }
  querySelector() { return null; }
  querySelectorAll() { return []; }
  getBoundingClientRect() { return { left: 0, top: 0, width: 1920, height: 1080, right: 1920, bottom: 1080 }; }
}

function setNavigator(platform, userAgent) {
  Object.defineProperty(globalThis, 'navigator', {
    configurable: true,
    value: { platform, userAgent, maxTouchPoints: 0 },
  });
}

const clients = {
  windows: ['Win32', 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/143.0.0.0'],
  mac: ['MacIntel', 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) Chrome/143.0.0.0'],
};

let loads = 0;
async function viewer(client) {
  setNavigator(...clients[client]);
  const body = new Node();
  globalThis.window = Object.assign(new EventTarget(), {
    matchMedia: () => Object.assign(new EventTarget(), { matches: false }),
    innerWidth: 1920, innerHeight: 1080,
  });
  globalThis.document = Object.assign(new EventTarget(), {
    body, documentElement: new Node(), activeElement: body, hidden: false,
    getElementById: () => null, querySelector: () => null, querySelectorAll: () => [],
    createElement: () => new Node(),
  });
  // The client platform is read when the module loads.
  const { installInput } = await import(`../web/input.js?client=${loads += 1}`);
  const stage = new Node();
  const sent = [];
  installInput({
    stage, softKeyboard: new Node(), touchCursor: new Node(), touchViewer: false,
    zoom: new Proxy({}, { get: () => () => undefined }),
    mode: () => 'mouse', getHost: () => ({ platform: 'windows' }), getSwapCtrlCmd: () => false,
    send: (data) => { sent.push(data); return true; }, cancelPending() {},
  });
  stage.focus();
  const down = new Set();
  const press = (type, code) => {
    if (type === 'keydown') down.add(code); else down.delete(code);
    const has = (name) => down.has(`${name}Left`) || down.has(`${name}Right`);
    const event = Object.assign(new Event(type, { cancelable: true }), {
      code, key: code, keyCode: 0, location: 0, repeat: false, isComposing: false,
      shiftKey: has('Shift'), ctrlKey: has('Control'), altKey: has('Alt'), metaKey: has('Meta'),
      getModifierState: () => false,
    });
    stage.dispatchEvent(event);
    return event;
  };
  return { press, keys: () => sent.filter((m) => m.type === 'key').map((m) => `${m.action === 'down' ? '+' : '-'}${m.code}`), sent };
}

const chords = [
  ['Escape'], ['F11'], ['MetaLeft'],
  ['AltLeft', 'Tab'], ['AltLeft', 'ShiftLeft', 'Tab'], ['AltLeft', 'Escape'], ['AltLeft', 'F4'],
  ['AltLeft', 'Space'], ['AltLeft', 'Enter'], ['AltLeft', 'ArrowLeft'],
  ['ControlLeft', 'Escape'], ['ControlLeft', 'ShiftLeft', 'Escape'], ['ControlLeft', 'Tab'],
  ['ControlLeft', 'ShiftLeft', 'Tab'], ['ControlLeft', 'KeyT'], ['ControlLeft', 'KeyW'], ['ControlLeft', 'KeyN'],
  ['ControlLeft', 'ShiftLeft', 'KeyT'], ['ControlLeft', 'AltLeft', 'KeyA'], ['ControlLeft', 'AltLeft', 'Tab'],
  ['MetaLeft', 'KeyD'], ['MetaLeft', 'KeyE'], ['MetaLeft', 'KeyR'], ['MetaLeft', 'Tab'],
  ['MetaLeft', 'ShiftLeft', 'KeyS'], ['MetaLeft', 'ArrowLeft'], ['MetaLeft', 'ControlLeft', 'ArrowRight'],
];

for (const client of Object.keys(clients)) {
  test(`${client} client: every captured shortcut reaches the host in order and is released`, async () => {
    const v = await viewer(client);
    for (const chord of chords) {
      v.sent.length = 0;
      for (const code of chord) assert.ok(v.press('keydown', code).defaultPrevented, `${chord.join('+')}: ${code} kept from the browser`);
      for (const code of [...chord].reverse()) v.press('keyup', code);
      assert.deepEqual(v.keys(), [...chord.map((c) => `+${c}`), ...[...chord].reverse().map((c) => `-${c}`)], chord.join('+'));
    }
  });

  test(`${client} client: holding Alt and pressing Tab twice keeps Alt down`, async () => {
    const v = await viewer(client);
    v.press('keydown', 'AltLeft');
    for (let i = 0; i < 2; i += 1) { v.press('keydown', 'Tab'); v.press('keyup', 'Tab'); }
    v.press('keyup', 'AltLeft');
    assert.deepEqual(v.keys(), ['+AltLeft', '+Tab', '-Tab', '+Tab', '-Tab', '-AltLeft']);
  });

  test(`${client} client: Ctrl+Alt+End sends Ctrl+Alt+Del`, async () => {
    const v = await viewer(client);
    for (const code of ['ControlLeft', 'AltLeft', 'End']) v.press('keydown', code);
    assert.equal(v.sent.filter((m) => m.type === 'sas').length, 1);
    assert.ok(!v.keys().includes('+End'));
  });
}

test('mac client: Cmd+D releases D even though macOS sends no keyup for it', async () => {
  const v = await viewer('mac');
  v.press('keydown', 'MetaLeft');
  v.press('keydown', 'KeyD');
  v.press('keyup', 'MetaLeft');
  assert.deepEqual([...v.keys()].sort(), ['+KeyD', '+MetaLeft', '-KeyD', '-MetaLeft']);
});

test('the full screen button stays when only the button can hand system keys to the host', async () => {
  const { hidesFullscreenButton } = await import('../web/fullscreen-keys.js');
  const page = { enabled: true, active: false, lockable: true, macStandalone: false, osFullscreen: false };
  assert.equal(hidesFullscreenButton(page), false);
  // F11 or the green button on a Mac fills the screen but leaves Alt+Tab and Win with the local computer.
  assert.equal(hidesFullscreenButton({ ...page, osFullscreen: true }), false);
  assert.equal(hidesFullscreenButton({ ...page, macStandalone: true }), false);
  // Browsers without keyboard lock keep upstream's behaviour.
  assert.equal(hidesFullscreenButton({ ...page, lockable: false, osFullscreen: true }), true);
  assert.equal(hidesFullscreenButton({ ...page, lockable: false, osFullscreen: true, active: true }), false);
  assert.equal(hidesFullscreenButton({ ...page, lockable: false, macStandalone: true }), true);
  assert.equal(hidesFullscreenButton({ ...page, enabled: false }), true);
});
