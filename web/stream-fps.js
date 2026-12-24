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

// The refresh interval, once three gaps between frames agree. A page that is still loading gets most frames late,
// and a late frame can only make a gap longer, so a few long gaps say nothing about the screen.
function steadyGap(deltas) {
  const [shortest, ...rest] = [...deltas].sort((a, b) => a - b);
  return shortest <= 17.5 && rest.length >= 2 && rest[1] - shortest <= 0.6 ? rest[0] : 0;
}

// Measures how often this screen refreshes. The host is asked for a stream only after this settles.
export function measureViewerTier({
  requestFrame = (fn) => requestAnimationFrame(fn),
  isHidden = () => document.hidden,
} = {}) {
  return new Promise((resolve) => {
    const deltas = [];
    let last = 0;
    let done = false;
    const finish = (delta) => {
      if (done) return;
      done = true;
      resolve(delta > 0 ? refreshTier(1000 / delta) : 60);
    };
    // The second shortest, so that one odd reading cannot decide.
    const bestGuess = () => [...deltas].sort((a, b) => a - b)[1] ?? 0;
    // A hidden page gets no frames at all, so there is nothing to wait for.
    setTimeout(() => { if (isHidden()) finish(0); }, 400);
    setTimeout(() => finish(bestGuess()), 3000);
    const step = (now) => {
      if (done) return;
      if (last) deltas.push(now - last);
      last = now;
      const gap = steadyGap(deltas);
      if (gap) finish(gap);
      else if (deltas.length >= 30) finish(bestGuess());
      else requestFrame(step);
    };
    requestFrame(step);
  });
}
