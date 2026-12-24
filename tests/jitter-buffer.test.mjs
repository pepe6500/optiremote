import test from 'node:test';
import assert from 'node:assert/strict';
import { createJitterBufferController, jitterBufferTargetMs } from '../web/codec.js';

test('a steady connection never waits, however far away the host is', () => {
  for (const rtt of [0, 1, 25, 60, 80, 200]) assert.equal(jitterBufferTargetMs(rtt, 0), 0, `rtt ${rtt}`);
  assert.equal(jitterBufferTargetMs(25, 2), 0);
});

test('an unsteady connection waits in proportion, up to the old fixed amounts', () => {
  assert.equal(jitterBufferTargetMs(25, 4), 10);
  assert.equal(jitterBufferTargetMs(25, 12), 30);
  assert.equal(jitterBufferTargetMs(25, 40), 30);
  assert.equal(jitterBufferTargetMs(80, 40), 50);
});

test('nearby hosts and unknown jitter behave as before', () => {
  assert.equal(jitterBufferTargetMs(2, 12), 0);
  assert.equal(jitterBufferTargetMs(10, 12), null);
  assert.equal(jitterBufferTargetMs(17, 12), undefined);
  assert.equal(jitterBufferTargetMs(25, undefined), 30);
  assert.equal(jitterBufferTargetMs(90, undefined), 50);
});

test('the controller waits as soon as jitter appears and lets go only after it stays away', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  let jitter = 0;
  const pc = {
    connectionState: 'connected',
    getStats: async () => new Map([
      ['pair', { type: 'candidate-pair', nominated: true, state: 'succeeded', currentRoundTripTime: 0.025 }],
      ['audio', { type: 'inbound-rtp', kind: 'audio', jitter: 0.5 }],
      ['video', { type: 'inbound-rtp', kind: 'video', jitter }],
    ]),
  };
  const receiver = { jitterBufferTarget: null, playoutDelayHint: null };
  const controller = createJitterBufferController(pc, () => true);
  controller.setReceiver(receiver);
  controller.start();
  const seen = [];
  const next = async (ms, value) => {
    jitter = value;
    t.mock.timers.tick(ms);
    for (let i = 0; i < 10; i++) await Promise.resolve();
    seen.push(receiver.jitterBufferTarget);
  };
  await next(200, 0);
  await next(400, 0.012);
  await next(900, 0);
  await next(5000, 0);
  await next(5000, 0);
  controller.stop();
  assert.deepEqual(seen, [0, 30, 30, 30, 0]);
  assert.equal(receiver.playoutDelayHint, 0);
});
