// Frame rates the host accepts. 75 exists because asking a 75 Hz host for 60 makes it hold frames back
// to keep an even 60, which costs about 5 ms on average and drops every fifth frame.
const TIERS = [30, 60, 75, 90, 120];

// The largest picture that H.264 level 5.2 carries at 75 fps, in macroblocks. Past it (4K, for example),
// asking for 75 would make the host shrink the picture, so those displays stay at 60.
const MAX_BLOCKS_AT_75 = Math.floor(2073600 / 75);

export function refreshTier(hz) {
  return hz >= 110 ? 120 : hz >= 82 ? 90 : hz >= 70 ? 75 : 60;
}

export function availableFps(display, viewerTier, limit = Infinity) {
  const cap = Math.min(refreshTier(Number(display?.refreshRate) || 60), viewerTier, limit);
  const blocks = Math.ceil((Number(display?.pixelWidth) || 0) / 16) * Math.ceil((Number(display?.pixelHeight) || 0) / 16);
  return TIERS.filter((fps) => fps <= cap && (fps !== 75 || (cap === 75 && blocks <= MAX_BLOCKS_AT_75)));
}

// Measures how often this screen refreshes. A page that is still loading gets its frames late, so after 400 ms
// it uses what arrived: late frames only make the gaps longer, and the shortest gaps are the real ones.
export function measureViewerTier({
  requestFrame = (fn) => requestAnimationFrame(fn),
  isHidden = () => document.hidden,
} = {}) {
  return new Promise((resolve) => {
    const deltas = [];
    let last = 0;
    let done = false;
    const finish = (delta) => {
      done = true;
      resolve(delta > 0 ? refreshTier(1000 / delta) : 60);
    };
    const giveUpEarly = (waitedMs) => setTimeout(() => {
      if (done) return;
      // The second shortest, so that one odd reading cannot decide.
      if (deltas.length >= 3) finish(deltas.sort((a, b) => a - b)[1]);
      else if (waitedMs >= 1500 || isHidden()) finish(0);
      else giveUpEarly(waitedMs + 100);
    }, waitedMs === 400 ? 400 : 100);
    giveUpEarly(400);
    const step = (now) => {
      if (done) return;
      if (last) deltas.push(now - last);
      last = now;
      if (deltas.length < 14) requestFrame(step);
      else finish(deltas.sort((a, b) => a - b)[7]);
    };
    requestFrame(step);
  });
}
