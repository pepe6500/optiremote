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

// Android. The events and their order were recorded from Gboard in an Android 17 WebView.

const segmenter = new Intl.Segmenter();
const withoutLast = (text) => Array.from(segmenter.segment(text), (part) => part.segment).slice(0, -1).join('');

class Field extends EventTarget {
  text = '';
  inputMode = '';
  onScriptChange = () => {};
  get value() { return this.text; }
  set value(text) { this.text = text; this.onScriptChange(); }
}

// A phone keyboard with its text field, and a computer that types what it receives.
function android(t, { language = 'ko-KR', userAgent = 'Mozilla/5.0 (Linux; Android 16) Chrome/145.0.0.0 Mobile' } = {}) {
  const original = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { userAgent, language } });
  t.after(() => Object.defineProperty(globalThis, 'navigator', original));
  t.mock.timers.enable({ apis: ['setTimeout'] });

  const field = new Field();
  const latched = new Set();
  const sent = [];
  let pc = '';
  let soft;
  const keyTap = (code) => {
    soft.commitText();
    sent.push([...latched, code].join('+'));
    if (code === 'Backspace') pc = withoutLast(pc);
    else if (code === 'Enter') pc += '\n';
    latched.clear();
  };
  soft = installSoftKeyboard({
    softKeyboard: field,
    latched,
    modifiers: () => (latched.has('ControlLeft') ? 2 : 0),
    send: ({ text }) => { sent.push(text); pc += text; },
    keyTap,
    clearLatched: () => latched.clear(),
    enqueue: (command) => command(),
  });
  const fire = (type, inputType, isComposing, cancelable = true) =>
    field.dispatchEvent(Object.assign(new Event(type, { cancelable }), { inputType, isComposing }));
  soft.cancelSoftKeyboard();
  fire('focus');

  let typed = '';
  let word = '';
  field.onScriptChange = () => { word = ''; };
  const phone = {
    // The keyboard replaces the word it is composing.
    compose(...steps) {
      for (const next of steps) {
        if (!word) fire('compositionstart');
        fire('beforeinput', 'insertCompositionText', true, false);
        field.text = field.text.slice(0, field.text.length - word.length) + next;
        typed = typed.slice(0, typed.length - word.length) + next;
        word = next;
        fire('input', 'insertCompositionText', true);
        if (!word) fire('compositionend');
      }
    },
    commit(text = word) {
      phone.compose(text);
      word = '';
      fire('compositionend');
    },
    insert(text) {
      if (word) phone.commit();
      fire('beforeinput', 'insertText', false);
      field.text += text;
      typed += text;
      fire('input', 'insertText', false);
    },
    backspace() {
      if (word) phone.commit();
      typed = withoutLast(typed);
      if (!fire('beforeinput', 'deleteContentBackward', false) || !field.text) return;
      field.text = withoutLast(field.text);
      fire('input', 'deleteContentBackward', false);
    },
    enter() {
      if (word) phone.commit();
      typed += '\n';
      if (!fire('beforeinput', 'insertLineBreak', false)) return;
      field.text += '\n';
      fire('input', 'insertLineBreak', false);
    },
    // The browser ends the composition before the field loses focus.
    blur() {
      if (word) phone.commit();
      fire('blur');
    },
    pause: (ms = 300) => t.mock.timers.tick(ms),
    get text() { return typed; },
  };
  return { phone, field, latched, sent, soft, keyTap, fire, pcText: () => pc };
}

function assertSame({ phone, pcText }) {
  phone.pause();
  assert.equal(pcText(), phone.text);
}

test('Korean goes out syllable by syllable, without a space and without a Backspace', (t) => {
  const it = android(t);
  it.phone.compose('ㅇ', '아', '안', '안ㄴ', '안녀', '안녕', '안녕ㅎ', '안녕하', '안녕핫', '안녕하세', '안녕하셍', '안녕하세요');
  assert.deepEqual(it.sent, ['안', '녕', '하', '세']);
  it.phone.pause(299);
  assert.equal(it.sent.length, 4);
  it.phone.pause(1);
  assert.deepEqual(it.sent, ['안', '녕', '하', '세', '요']);
  assertSame(it);
});

test('a final consonant that moves to the next syllable needs no Backspace', (t) => {
  const one = android(t);
  one.phone.compose('ㅎ', '하', '한', '하나');
  assertSame(one);
  assert.deepEqual(one.sent, ['하', '나']);
});

test('half of a double final consonant moves to the next syllable', (t) => {
  const it = android(t);
  it.phone.compose('ㄷ', '다', '달', '닭', '달가');
  assertSame(it);
  assert.deepEqual(it.sent, ['달', '가']);
});

test('a syllable that changes after a pause is replaced with one Backspace', (t) => {
  const it = android(t);
  it.phone.compose('ㅎ', '하', '한');
  it.phone.pause();
  it.phone.compose('하나');
  assertSame(it);
  assert.deepEqual(it.sent, ['한', 'Backspace', '하', '나']);
  it.phone.compose('하난');
  assert.equal(it.sent.length, 4);
  assertSame(it);
  assert.deepEqual(it.sent.slice(4), ['Backspace', '난']);
  it.phone.compose('하난ㄷ', '하난다');
  assertSame(it);
  assert.deepEqual(it.sent.slice(6), ['다']);
});

test('the dots of the Cheonjiin layout wait with the syllable before them', (t) => {
  const it = android(t);
  it.phone.compose('ㄱ', 'ㄱㆍ', '고', '곡', '곡ㆍ', '고고', '고고ㆍ', '고고ᆢ', '고교');
  assertSame(it);
  assert.deepEqual(it.sent, ['고', '교']);
});

test('English letters go out at once and autocorrection replaces only what changed', (t) => {
  const it = android(t);
  it.phone.compose('t', 'te', 'teh');
  assert.deepEqual(it.sent, ['t', 'e', 'h']);
  it.phone.commit('the');
  it.phone.insert(' ');
  assert.deepEqual(it.sent.slice(3), ['Backspace', 'Backspace', 'he', ' ']);
  it.phone.compose('room101');
  assertSame(it);
});

test('Korean autocorrection at a space', (t) => {
  const it = android(t);
  it.phone.compose('ㅅ', 'ㅅㄷ', 'ㅅ도');
  it.phone.commit('수도');
  it.phone.insert(' ');
  assert.deepEqual(it.sent, ['ㅅ', 'Backspace', '수', '도 ']);
  assertSame(it);
});

test('an emoji counts as one Backspace', (t) => {
  const it = android(t);
  for (const emoji of ['😀', '👍🏽', '👨‍👩‍👧', '🇰🇷', '1️⃣', '❤️']) {
    it.phone.compose('좋아', '좋아' + emoji);
    it.sent.length = 0;
    it.phone.commit('좋아');
    assert.deepEqual(it.sent, ['Backspace'], emoji);
    it.phone.insert(emoji);
    it.phone.insert(' ');
    assertSame(it);
  }
  it.phone.compose('👍');
  it.sent.length = 0;
  it.phone.compose('👍🏽');
  assert.deepEqual(it.sent, ['Backspace', '👍🏽']);
});

test('marks typed on top of a letter are taken back one by one', (t) => {
  const it = android(t, { language: 'th-TH' });
  it.phone.compose('ที่');
  it.sent.length = 0;
  it.phone.compose('ที');
  assert.deepEqual(it.sent, ['Backspace']);
});

test('Backspace while composing shortens both texts alike', (t) => {
  const it = android(t);
  it.phone.compose('ㅇ', '아', '안', '안ㄴ', '안녀', '안녕');
  for (const shorter of ['안녀', '안ㄴ', '안', '아', 'ㅇ', '']) {
    it.phone.compose(shorter);
    assertSame(it);
  }
  assert.equal(it.pcText(), '');
  it.phone.compose('ㅎ', '하', '하ㄴ', '하');
  assertSame(it);
  it.phone.compose('hel', 'he', 'h');
  assertSame(it);
});

test('a letter deleted before it was sent never reaches the computer', (t) => {
  const it = android(t);
  it.phone.compose('ㅎ', '');
  it.phone.pause();
  assert.deepEqual(it.sent, []);
});

test('Backspace after the word is finished is a key, also with nothing left in the field', (t) => {
  const it = android(t);
  it.phone.compose('하', '하나');
  it.phone.insert(' ');
  it.sent.length = 0;
  for (let i = 0; i < 200; i += 1) it.phone.backspace();
  assert.deepEqual(it.sent, Array(200).fill('Backspace'));
  assertSame(it);
});

test('typing, Backspace and Enter leave the field to the keyboard', (t) => {
  const it = android(t);
  // The keyboard breaks up the next syllable when the page changes the text or refuses a key.
  it.field.onScriptChange = () => assert.fail('the page changed the field');
  it.phone.backspace();
  it.phone.compose('하', '한');
  it.phone.enter();
  it.phone.compose('그', '글');
  it.phone.insert(' ');
  it.phone.backspace();
  it.phone.backspace();
  it.phone.backspace();
  it.phone.backspace();
  it.phone.backspace();
  it.phone.pause();
  assert.deepEqual(it.sent, ['Backspace', '한', 'Enter', '글 ', ...Array(5).fill('Backspace')]);
  assertSame(it);
});

test('a keyboard that deletes without asking still sends Backspace', (t) => {
  const it = android(t);
  for (let i = 0; i < 5; i += 1) {
    it.field.text = it.field.text.slice(0, -1);
    it.fire('input', 'deleteContentBackward', false);
  }
  assert.deepEqual(it.sent, Array(5).fill('Backspace'));
});

test('Enter and space come after the syllable being composed', (t) => {
  const it = android(t);
  it.phone.compose('하', '한');
  it.phone.enter();
  assert.deepEqual(it.sent, ['한', 'Enter']);
  it.phone.compose('그', '글');
  it.phone.insert(' ');
  assert.deepEqual(it.sent.slice(2), ['글 ']);
  it.phone.enter();
  assertSame(it);
});

test('Enter that arrives during the composition is sent once and leaves nothing behind', (t) => {
  const it = android(t);
  it.phone.compose('하', '한');
  assert.equal(it.fire('beforeinput', 'insertLineBreak', true), true);
  it.field.text += '\n';
  it.fire('input', 'insertLineBreak', true);
  it.phone.pause();
  assert.deepEqual(it.sent, ['한', 'Enter']);
});

test('leaving the field sends the waiting syllable and deletes nothing', (t) => {
  const it = android(t);
  it.phone.compose('아', '안', '안녀', '안녕');
  it.fire('blur');
  it.fire('compositionend');
  it.phone.pause();
  assert.deepEqual(it.sent, ['안', '녕']);
  it.fire('focus');
  it.phone.compose('ㅎ', '하');
  it.phone.blur();
  assertSame(it);
  assert.equal(it.pcText(), '안녕하');
});

test('a key or a click starts over, because the caret may have moved', (t) => {
  const it = android(t);
  it.phone.compose('ㄱ', '가');
  it.keyTap('ArrowLeft');
  assert.deepEqual(it.sent, ['가', 'ArrowLeft']);
  assert.equal(it.field.inputMode, 'text');
  it.phone.compose('ㄴ', '나');
  it.soft.commitText();
  assert.deepEqual(it.sent.slice(2), ['나']);
  assert.equal(it.field.inputMode, '');
  const { value } = it.field;
  it.soft.commitText();
  assert.equal(it.field.value, value);
});

test('Japanese is sent when it is converted, not before', (t) => {
  const it = android(t, { language: 'ja-JP' });
  it.phone.compose('ｋ', 'か', 'かｎ', 'かん', 'かんじ', '漢字');
  it.phone.pause();
  it.soft.commitText();
  assert.deepEqual(it.sent, []);
  it.phone.commit('漢字');
  it.phone.pause(0);
  assert.deepEqual(it.sent, ['漢字']);
  it.phone.compose('コー');
  assert.equal(it.sent.length, 1);
  it.phone.commit('コード');
  assertSame(it);
  it.phone.compose('ひら');
  it.phone.blur();
  it.phone.pause();
  it.fire('focus');
  it.phone.compose('ひら');
  it.fire('blur');
  it.fire('compositionend');
  it.phone.pause();
  assert.deepEqual(it.sent, ['漢字', 'コード']);
});

test('a converted word is sent even when the next one starts right behind it', (t) => {
  const it = android(t, { language: 'ja-JP' });
  it.phone.compose('に', 'にほ', '日本');
  it.phone.commit();
  it.phone.compose('ご');
  it.phone.pause();
  assert.deepEqual(it.sent, ['日本']);
});

test('Chinese is sent when it is converted, not before', (t) => {
  const it = android(t, { language: 'zh-CN' });
  it.phone.compose('n', 'ni', 'ni h', 'ni hao');
  it.phone.pause();
  assert.deepEqual(it.sent, []);
  it.phone.commit('你好');
  it.phone.pause(0);
  assert.deepEqual(it.sent, ['你好']);
  it.phone.compose('ㄋ', 'ㄋㄧ');
  assert.equal(it.sent.length, 1);
});

test('a phone in another language learns from the first converted word that letters are converted', (t) => {
  const it = android(t);
  it.phone.compose('n', 'ni');
  it.phone.commit('你');
  assertSame(it);
  it.sent.length = 0;
  it.phone.compose('h', 'hao');
  assert.deepEqual(it.sent, []);
  it.phone.commit('好');
  it.phone.pause(0);
  assert.deepEqual(it.sent, ['好']);
  it.phone.compose('ㅎ', '하', '한ㄱ');
  assert.deepEqual(it.sent, ['好', '한']);
  assertSame(it);
});

test('a held Ctrl and the first letter of a word make a shortcut at once', (t) => {
  const it = android(t);
  it.latched.add('ControlLeft');
  it.phone.compose('c');
  assert.deepEqual(it.sent, ['ControlLeft+KeyC']);
  assert.equal(it.latched.size, 0);
  assert.equal(it.field.inputMode, 'text');
  it.phone.compose('h', 'hi');
  assert.deepEqual(it.sent.slice(1), ['h', 'i']);
  it.latched.add('ControlLeft');
  it.soft.commitText();
  it.phone.insert('v');
  assert.deepEqual(it.sent.slice(3), ['ControlLeft+KeyV']);
});

test('swiped words, dictation and long pasted text arrive whole', (t) => {
  const it = android(t);
  it.phone.compose('hello');
  it.phone.insert(' ');
  it.phone.compose('안녕', '안녕하세요 오늘', '안녕하세요 오늘은 말', '안녕하세요. 오늘은 맑음');
  it.phone.commit();
  assertSame(it);
  const long = '긴 글 👨‍👩‍👧 '.repeat(400);
  it.sent.length = 0;
  it.phone.insert(long);
  assertSame(it);
  assert.equal(it.sent.join(''), long);
  assert.ok(it.sent.length > 1 && it.sent.every((text) => text.length <= 1024));
  assert.match(it.field.value, /^\u200b+$/);
  for (let i = 0; i < 400; i += 1) {
    it.phone.compose('하', '한');
    it.phone.enter();
  }
  assertSame(it);
  assert.ok(it.field.value.length < 700);
});

test('a keyboard that finishes every syllable, or every letter, gives the same text', (t) => {
  const it = android(t);
  it.phone.compose('ㅎ', '하', '한');
  it.phone.commit('하');
  it.phone.compose('나', '난');
  it.phone.commit('나');
  it.phone.compose('도');
  assertSame(it);
  assert.ok(!it.sent.includes('Backspace'));
  it.phone.commit();
  it.fire('compositionend');
  assertSame(it);
});

test('nothing changes on an iPhone: text goes out when the composition ends', (t) => {
  const it = android(t, { language: 'ja-JP', userAgent: 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X) Safari/604.1' });
  it.phone.compose('か', 'かん');
  it.phone.pause();
  assert.deepEqual(it.sent, []);
  it.phone.commit('漢');
  it.phone.pause();
  assert.deepEqual(it.sent, ['漢']);
  it.phone.insert('a');
  it.phone.backspace();
  assert.deepEqual(it.sent, ['漢', 'a', 'Backspace']);
  assert.equal(it.field.value, '\u200b');
  assert.equal(it.field.inputMode, '');
});

test('any mix of typing, correcting, deleting and pausing leaves both texts the same', (t) => {
  const it = android(t);
  let seed = 7;
  const random = (n) => { seed = (seed * 1103515245 + 12345) % 2147483648; return Math.floor(seed / 65536) % n; };
  const words = ['ㅎ', '하', '한', '하나', '하난', '한글', '달', '닭', '달가', '가ㆍ', '고', 'h', 'he', 'hte', 'the', 'the 3', '👍', '👍🏽', '하👨‍👩‍👧', ''];
  const actions = [
    () => it.phone.compose(words[random(words.length)]),
    () => it.phone.compose(words[random(words.length)]),
    () => it.phone.compose(words[random(words.length)]),
    () => it.phone.commit(words[random(words.length)]),
    () => it.phone.insert([' ', 'a', '. ', '😀'][random(4)]),
    () => it.phone.backspace(),
    () => it.phone.enter(),
    () => it.phone.pause(random(400)),
    () => { it.phone.blur(); it.fire('focus'); },
    () => it.soft.commitText(),
  ];
  for (let i = 0; i < 5000; i += 1) {
    actions[random(actions.length)]();
    if (i % 5 === 0) assertSame(it);
  }
  assertSame(it);
});
