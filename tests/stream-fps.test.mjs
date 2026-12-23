import test from 'node:test';
import assert from 'node:assert/strict';
import { availableFps, measureViewerTier, refreshTier } from '../web/stream-fps.js';
import { fpsKeepingSize } from '../web/codec.js';

const qhd = (refreshRate) => ({ refreshRate, pixelWidth: 2560, pixelHeight: 1440 });
const best = (display, viewerTier, limit) => availableFps(display, viewerTier, limit).at(-1);

test('a 75 Hz host streams 75 fps when the viewer can show it', () => {
  for (const hz of [72, 74, 75, 76]) assert.equal(best(qhd(hz), 75), 75, `${hz} Hz`);
  assert.equal(best(qhd(75), 120), 75);
});

test('the other refresh rates keep the frame rate they had', () => {
  const before = (hz) => (hz >= 110 ? 120 : hz >= 82 ? 90 : 60);
  for (const host of [24, 30, 50, 59, 60, 85, 90, 100, 119, 120, 144, 165, 240]) {
    for (const viewer of [60, 85, 90, 100, 120, 144, 240]) {
      assert.equal(best(qhd(host), refreshTier(viewer)), Math.min(before(host), before(viewer)), `host ${host}, viewer ${viewer}`);
    }
  }
  assert.deepEqual(availableFps(qhd(144), 120), [30, 60, 90, 120]);
  assert.deepEqual(availableFps(undefined, 60), [30, 60]);
});

test('75 fps is never used where it would cost resolution or exceed the viewer', () => {
  assert.equal(best({ refreshRate: 75, pixelWidth: 3840, pixelHeight: 2160 }, 75), 60);
  assert.equal(best({ refreshRate: 75, pixelWidth: 3440, pixelHeight: 1440 }, 75), 75);
  assert.equal(best(qhd(75), 60), 60);
  assert.equal(best(qhd(75), 75, 60), 60);
});

test('a decoder that stops at a lower level gets 60 fps instead of a smaller picture', () => {
  const h264 = (level) => `a=fmtp:102 packetization-mode=1;profile-level-id=6400${level}\r\na=fmtp:108 packetization-mode=1;profile-level-id=42e01f\r\n`;
  const h265 = (level) => `a=rtpmap:49 H265/90000\r\na=fmtp:49 level-id=${level};profile-id=1\r\n`;
  const at = (sdp, codec, fps = 75) => fpsKeepingSize(sdp, { pixelWidth: 2560, pixelHeight: 1440 }, fps, codec);
  assert.equal(at(h264('34'), 'H264'), 75);
  assert.equal(at(h264('33'), 'H264'), 60);
  assert.equal(at(h265(180), 'H265'), 75);
  assert.equal(at(h265(153), 'H265'), 75);
  assert.equal(at(h265(150), 'H265'), 60);
  assert.equal(at(h264('33') + h265(180), 'H265'), 75);
  // Only 75 is new. The rates that were already there are left alone.
  for (const fps of [30, 60, 90, 120]) assert.equal(at(h264('33'), 'H264', fps), fps);
  assert.equal(at('', 'H264'), 60);
});

// Frame times recorded from a real page load on a 75 Hz monitor: the page is busy, so frames arrive late.
const BUSY_75 = [373.6, 13.4, 13.3, 693.9, 133.5, 53.3, 13.4, 13.3, 13.4, 13.3, 13.3, 13.4, 13.3, 13.4];

function measureWith(t, deltas, { hidden = false } = {}) {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  let callback = null;
  let now = 40;
  const result = { tier: null, at: null };
  measureViewerTier({ requestFrame: (fn) => { callback = fn; }, isHidden: () => hidden })
    .then((tier) => { result.tier = tier; result.at = now; });
  return (async () => {
    const settle = async () => { for (let i = 0; i < 5; i++) await Promise.resolve(); };
    if (deltas.length) callback(now);
    for (const delta of deltas) {
      now += delta;
      t.mock.timers.tick(delta);
      callback(now);
      await settle();
    }
    for (let i = 0; i < 50 && result.tier === null; i++) { now += 100; t.mock.timers.tick(100); await settle(); }
    return result;
  })();
}

test('a busy page load still finds the real refresh rate', async (t) => {
  const { tier, at } = await measureWith(t, BUSY_75);
  assert.equal(tier, 75);
  // The recorded page asked for its stream at 1318 ms, so this must be settled by then.
  assert.ok(at < 1318, `took ${at} ms`);
});

test('late frames never make a 60 Hz screen look faster', async (t) => {
  assert.equal((await measureWith(t, BUSY_75.map((d) => Math.max(1, Math.round(d / 16.7)) * 16.7))).tier, 60);
});

test('a screen that gives no frames settles on 60', async (t) => {
  const { tier, at } = await measureWith(t, []);
  assert.equal(tier, 60);
  assert.ok(at <= 1700, `took ${at} ms`);
});

test('smooth loads are measured as before', async (t) => {
  assert.equal((await measureWith(t, Array(20).fill(6.9))).tier, 120);
});

test('a hidden page does not hold the connection up', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  let tier = null;
  measureViewerTier({ requestFrame() {}, isHidden: () => true }).then((v) => { tier = v; });
  t.mock.timers.tick(400);
  for (let i = 0; i < 5; i++) await Promise.resolve();
  assert.equal(tier, 60);
});
