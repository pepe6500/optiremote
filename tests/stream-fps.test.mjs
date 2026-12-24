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

// Gaps between frames, recorded from real page loads on a 75 Hz monitor: the page is busy, so many frames arrive
// late. Each list ends a few frames after the page asked for its stream.
const BUSY_75 = [
  [373.6, 13.4, 13.3, 693.9, 133.5, 53.3, 13.4, 13.3, 13.4],
  [146.8, 15.2, 38.1, 13.4, 627.1, 213.6, 13.3, 13.3, 13.4, 13.4],
  [120.1, 13.3, 13.4, 613.8, 120.1, 507.1, 13.4, 13.3, 13.4, 13.3, 13.3],
  [26.7, 13.5, 13.3, 13.4, 321.8, 638.9, 106.6, 53.5, 40.0, 507.1, 13.4, 13.3, 13.3, 13.4, 13.3],
  [40.0, 13.3, 13.3, 13.3, 894.1, 106.7, 547.2, 13.3, 13.3, 13.3, 13.4],
  [28.0, 13.3, 13.4, 13.3, 13.4, 347.0, 53.4, 13.2, 614.0, 93.3, 547.1, 13.5, 13.1, 13.4, 40.1],
  [146.8, 493.8, 106.8, 13.2, 53.4, 533.8, 26.6, 13.4, 13.4, 13.2, 13.4],
  [147.0, 13.1, 13.4, 733.8, 160.2, 53.4, 13.4, 13.3, 13.3, 13.3],
  [146.7, 13.4, 13.3, 493.8, 520.3, 13.4, 13.4, 13.3, 13.4, 13.2],
];

function measureWith(t, deltas, { hidden = false } = {}) {
  t.mock.timers.reset();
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

test('a busy page load still finds the real refresh rate, wherever the measuring starts', async (t) => {
  for (const [n, gaps] of BUSY_75.entries()) {
    for (let start = 0; start < gaps.length - 3; start++) {
      const { tier } = await measureWith(t, gaps.slice(start));
      assert.equal(tier, 75, `recording ${n} from ${start}`);
    }
  }
});

test('late frames never make a 60 Hz screen look faster', async (t) => {
  for (const gaps of BUSY_75) {
    const at60 = gaps.map((d) => Math.max(1, Math.round(d / 13.35)) * 16.7);
    for (let start = 0; start < gaps.length - 3; start++) assert.equal((await measureWith(t, at60.slice(start))).tier, 60);
  }
});

test('a slow screen is not mistaken for a fast one', async (t) => {
  assert.equal((await measureWith(t, Array(40).fill(33.3))).tier, 60);
  assert.equal((await measureWith(t, Array(40).fill(20))).tier, 60);
});

test('a screen that gives no frames settles on 60', async (t) => {
  const { tier, at } = await measureWith(t, []);
  assert.equal(tier, 60);
  assert.ok(at <= 3200, `took ${at} ms`);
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
