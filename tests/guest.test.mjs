import test from 'node:test';
import assert from 'node:assert/strict';
import { codeFromHash, codeFromText, createGuest, endKey, groupCode, minutesLeft } from '../web/guest.js';
import { decodeHostMessage } from '../web/input-sender.js';

const tick = () => new Promise((resolve) => setImmediate(resolve));

function setup(answers = {}) {
  const calls = [];
  const shown = [];
  const timers = [];
  const guest = createGuest({
    api: async (path, method = 'GET', body) => {
      calls.push(body === undefined ? `${method} ${path}` : `${method} ${path} ${JSON.stringify(body)}`);
      const answer = answers[path];
      const value = typeof answer === 'function' ? answer() : answer;
      if (value instanceof Error) throw value;
      return value ?? {};
    },
    view: new Proxy({}, { get: (_, name) => (arg) => shown.push(arg === undefined ? name : [name, arg]) }),
    load: () => shown.push('LOAD'),
    showAuth: (code) => shown.push(['AUTH', code]),
    stop: () => shown.push('STOP'),
    now: () => 0,
    setTimer: (work) => timers.push(work),
    clearTimer: () => (timers.length = 0),
  });
  return { guest, calls, shown, last: () => shown.at(-1), runTimer: async () => { await timers.pop()?.(); await tick(); } };
}
const refused = (status, code) => Object.assign(new Error('refused'), { status, code });

test('reads a code the way people type it, and nothing else', () => {
  assert.equal(codeFromText(' 1234-5678 9012 '), '123456789012');
  assert.equal(codeFromText('１２３４５６７８９０１２'), '123456789012');
  for (const text of ['', null, 'ABC234', '12345678901', '1234567890123', '12345678901a']) assert.equal(codeFromText(text), '');
  assert.equal(codeFromHash('#share=123456789012'), '123456789012');
  assert.equal(codeFromHash('#share=nonsense'), '');
  assert.equal(codeFromHash('#other'), null);
  assert.equal(codeFromHash(''), null);
  assert.equal(groupCode('123456789012'), '1234-5678-9012');
});

test('opening a link asks for nothing until the guest presses the button', async () => {
  const { guest, calls, last, shown } = setup({ '/api/share/guest': { state: 'none' } });
  let cleared = false;
  assert.equal(await guest.start('#share=123456789012', () => (cleared = true)), true);
  assert.ok(cleared, 'the code must leave the address bar');
  assert.deepEqual(calls, ['GET /api/share/guest']);
  assert.deepEqual(last(), ['form', { code: '1234-5678-9012', error: '' }]);
  assert.ok(!shown.includes('LOAD'));

  await guest.submit({ name: '  ', code: '1234-5678-9012' });
  assert.equal(last()[1].error, 'guest.needName');
  await guest.submit({ name: 'Ann', code: '1234' });
  assert.equal(last()[1].error, 'guest.badCode');
  assert.equal(calls.length, 1, 'an unfinished form must not reach the host');

  await guest.submit({ name: ' Ann ', code: '1234-5678-9012' });
  assert.equal(calls[1], 'POST /api/share/request {"code":"123456789012","name":"Ann"}');
  assert.equal(last(), 'waiting');
});

test('an address without a share code is left alone', async () => {
  const { guest, calls } = setup();
  assert.equal(await guest.start('', () => assert.fail('nothing to clear')), false);
  assert.deepEqual(calls, []);
});

test('waits through a network gap, then starts when the owner allows it', async () => {
  let answer = { state: 'requested', remainingMs: 50000 };
  const { guest, last, shown, runTimer } = setup({ '/api/share/guest': () => answer });
  guest.open('123456789012');
  await guest.submit({ name: 'Ann', code: '123456789012' });
  await runTimer();
  answer = new Error('offline');
  await runTimer();
  assert.ok(!shown.includes('LOAD'));
  assert.equal(last(), 'waiting');
  answer = { state: 'active', remainingMs: 60000 };
  await runTimer();
  assert.equal(last(), 'LOAD');
});

test('a refused request says why, and the spent ticket is given back', async () => {
  let answer = { state: 'ended', end: 'denied' };
  const { guest, calls, last, runTimer } = setup({ '/api/share/guest': () => answer });
  guest.open('123456789012');
  await guest.submit({ name: 'Ann', code: '123456789012' });
  await runTimer();
  assert.deepEqual(last(), ['ended', 'guest.denied']);
  assert.equal(calls.at(-1), 'POST /api/share/leave');
});

test('host refusals become messages on the form', async () => {
  for (const [status, code, key] of [[401, 'share-code', 'guest.badCode'], [429, 'share-wait', 'guest.limited'], [400, 'share-name', 'guest.needName']]) {
    const { guest, last } = setup({ '/api/share/request': refused(status, code) });
    guest.open();
    await guest.submit({ name: 'Ann', code: '123456789012' });
    assert.equal(last()[0], 'form');
    assert.equal(last()[1].error, key);
  }
});

test('a page the host does not know goes back to where the guest was', async () => {
  let answer = { state: 'requested', remainingMs: 1000 };
  const { guest, last, shown } = setup({ '/api/share/guest': () => answer });
  await guest.authNeeded('x');
  assert.equal(last(), 'waiting');
  answer = { state: 'ended', end: 'time-up' };
  await guest.authNeeded('x');
  assert.deepEqual(last(), ['ended', 'guest.timeUp']);
  answer = { state: 'none' };
  await guest.authNeeded('x');
  assert.deepEqual(shown.slice(-2), [['AUTH', 'x'], 'offerForm']);
  answer = refused(401, 'password-required');
  await guest.authNeeded('password-required');
  assert.deepEqual(last(), ['AUTH', 'password-required'], 'no guest form where guests cannot come in');
});

test('guest mode follows the status and ends for good', async () => {
  let answer = { state: 'ended', end: 'owner-ended' };
  const { guest, last, shown } = setup({ '/api/share/guest': () => answer });
  guest.onStatus({ displays: [] });
  assert.equal(guest.active, false);
  guest.onStatus({ guest: { name: 'Ann', remainingMs: 28 * 60000 - 1 } });
  assert.equal(guest.active, true);
  assert.deepEqual(last(), ['active', { minutes: 28 }]);
  await guest.sessionEnded();
  assert.equal(guest.active, false);
  assert.ok(shown.includes('STOP'));
  assert.deepEqual(last(), ['ended', 'guest.ownerEnded']);
});

test('leaving tells the host', async () => {
  const { guest, calls, last } = setup();
  guest.onStatus({ guest: { name: 'Ann', remainingMs: 60000 } });
  await guest.leave();
  assert.deepEqual(calls, ['POST /api/share/leave']);
  assert.deepEqual(last(), ['ended', 'guest.left']);
});

test('small pieces', () => {
  assert.equal(minutesLeft(0), 1);
  assert.equal(minutesLeft(60000), 1);
  assert.equal(minutesLeft(60001), 2);
  assert.equal(endKey('window-gone'), 'guest.ended');
  assert.equal(endKey(undefined), 'guest.ended');
  assert.deepEqual(decodeHostMessage(new Uint8Array([0x20, 1])), { type: 'guest-paused', paused: true });
  assert.deepEqual(decodeHostMessage(new Uint8Array([0x20, 0]).buffer), { type: 'guest-paused', paused: false });
  assert.equal(decodeHostMessage(new Uint8Array([0x20])), null);
});
