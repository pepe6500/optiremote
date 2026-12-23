import { t } from './i18n.js';
import { el } from './panel-stream.js';

// A browser keeps some shortcuts for itself (Ctrl+T, Ctrl+W, Alt+Tab, the Windows key), and a
// phone has no keys to press them with. This panel sends them to the remote computer instead.

const C = 'ControlLeft';
const A = 'AltLeft';
const S = 'ShiftLeft';
const M = 'MetaLeft';
const SAS = 'SAS';

const APPS = [
  [[C, 'KeyT'], 'keys.newTab'],
  [[C, 'KeyW'], 'keys.closeTab'],
  [[C, S, 'KeyT'], 'keys.reopenTab'],
  [[C, 'Tab'], 'keys.nextTab'],
  [[C, 'KeyN'], 'keys.newWindow'],
  [[A, 'F4'], 'keys.closeWindow'],
  [['F5'], 'keys.refresh'],
  [['F11'], 'keys.fullscreen'],
];

const PRESETS = {
  windows: [
    ['keys.groupWindows', [
      [[A, 'Tab'], 'keys.switchWindow'],
      [[M], 'keys.start'],
      [[M, 'KeyD'], 'keys.showDesktop'],
      [[M, 'KeyE'], 'keys.files'],
      [[M, S, 'KeyS'], 'keys.screenshot'],
      [[M, 'KeyV'], 'keys.clipboardHistory'],
      [[C, S, 'Escape'], 'keys.taskManager'],
      [['Lang1'], 'keys.hangul'],
      [[SAS], 'keys.security'],
    ]],
    ['keys.groupApps', APPS],
  ],
  linux: [
    ['keys.groupSystem', [
      [[A, 'Tab'], 'keys.switchWindow'],
      [[M], 'keys.start'],
      [[M, 'KeyD'], 'keys.showDesktop'],
      [[C, A, 'KeyT'], 'keys.terminal'],
      [['PrintScreen'], 'keys.screenshot'],
      [['Lang1'], 'keys.hangul'],
    ]],
    ['keys.groupApps', APPS],
  ],
};

const NAMES = {
  ControlLeft: 'Ctrl', AltLeft: 'Alt', ShiftLeft: 'Shift', Escape: 'Esc', PrintScreen: 'PrtSc',
};

export function keyName(code, platform) {
  if (code === M) return platform === 'windows' ? 'Win' : 'Super';
  if (code === SAS) return 'Ctrl+Alt+Del';
  if (code === 'Lang1') return t('keys.hangulKey');
  return NAMES[code] || code.replace(/^Key/, '');
}

export function sendShortcut(input, codes) {
  if (codes[0] === SAS) return input.sendSas();
  return input.keyChord(codes);
}

export function renderShortcutsPanel({ content, input, getHost, touchViewer, enterFullscreen }) {
  const platform = getHost()?.platform === 'windows' ? 'windows' : 'linux';

  const button = (codes, label) => {
    const b = el('button', null, 'keyBtn');
    b.type = 'button';
    const caps = el('span', null, 'keyCaps');
    for (const code of codes) caps.append(el('kbd', keyName(code, platform)));
    b.append(caps, el('span', label, 'keyLabel'));
    // Keep focus where it is: on a phone, taking it would close the on-screen keyboard.
    b.addEventListener('pointerdown', (e) => e.preventDefault());
    b.onclick = () => {
      sendShortcut(input, codes);
      b.classList.remove('sent');
      void b.offsetWidth;
      b.classList.add('sent');
    };
    return b;
  };

  const group = (title) => {
    content.append(el('div', title, 'keyGroupTitle'));
    const grid = el('div', null, 'keyGrid');
    content.append(grid);
    return grid;
  };

  for (const [title, items] of PRESETS[platform]) {
    const grid = group(t(title));
    for (const [codes, label] of items) grid.append(button(codes, t(label)));
  }

  if (!touchViewer && navigator.keyboard?.lock && !document.fullscreenElement) {
    const hint = el('div', null, 'keyHint');
    hint.append(el('p', t('keys.fullscreenHint'), 'sub'));
    const go = el('button', t('toolbar.fullscreen'));
    go.type = 'button';
    go.onclick = enterFullscreen;
    hint.append(go);
    content.append(hint);
  }
}
