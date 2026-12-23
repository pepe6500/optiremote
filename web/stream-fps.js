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
