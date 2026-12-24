// 접속 화면에 끼워 넣는 측정 코드. web/ 의 제품 코드는 고치지 않는다.
// 화면 내용은 저장하지 않는다. 시험 창의 색 막대 10점만 읽는다.
(() => {
  const L = (window.__lat = { keys: [], frames: [], found: [], sends: [], pending: null, pcs: [], region: null, readMs: [] });
  // 소유자의 클립보드를 읽거나 덮어쓰지 않게 막는다. 호스트와 브라우저가 같은 PC에 있기 때문이다.
  if (navigator.clipboard) {
    const deny = () => Promise.reject(new DOMException('blocked by latency test', 'NotAllowedError'));
    for (const k of ['read', 'readText', 'write', 'writeText']) Object.defineProperty(navigator.clipboard, k, { value: deny });
  }
  document.execCommand = () => false;
  // 접속 화면이 고른 fps와 그 근거가 되는 화면 주기를 남긴다. 실험이나 변경이 실제로 켜졌는지 확인하는 데 쓴다.
  L.offerFps = [];
  const nativeFetch = window.fetch;
  window.fetch = (url, init) => {
    if (typeof init?.body === 'string' && /\/api\/(offer|sessions)/.test(String(url))) {
      const fps = /"fps":(\d+)/.exec(init.body)?.[1];
      if (fps) L.offerFps.push([Math.round(performance.now()), Number(fps)]);
    }
    return nativeFetch(url, init);
  };
  L.raf = [];
  const tick = (t) => { L.raf.push(Math.round(t * 10) / 10); if (L.raf.length < 120) requestAnimationFrame(tick); };
  requestAnimationFrame(tick);
  const NativePC = window.RTCPeerConnection;
  window.RTCPeerConnection = class extends NativePC {
    constructor(...a) { super(...a); L.pcs.push(this); }
    async setRemoteDescription(desc) {
      if (window.__latRelay && desc?.sdp) {
        // 중계기를 쓸 때는 호스트의 UDP 포트를 중계기 포트로 바꾼다. 둘 다 127.0.0.1이다.
        const port = /a=candidate:\S+ 1 udp \d+ 127\.0\.0\.1 (\d+)/i.exec(desc.sdp)?.[1];
        if (!port) throw new Error('relay: loopback candidate not found');
        const relayPort = await window.__latRelay(Number(port));
        desc = { type: desc.type, sdp: desc.sdp.replaceAll(` 127.0.0.1 ${port} `, ` 127.0.0.1 ${relayPort} `) };
      }
      return super.setRemoteDescription(desc);
    }
  };
  const nativeSend = RTCDataChannel.prototype.send;
  RTCDataChannel.prototype.send = function (data) {
    const r = nativeSend.call(this, data);
    const op = data instanceof ArrayBuffer ? new Uint8Array(data)[0] : ArrayBuffer.isView(data) ? data[0] : -1;
    if (op === 5) L.sends.push(performance.now());
    return r;
  };
  window.addEventListener('keydown', (e) => {
    if (e.code === 'F20') L.keys.push({ stamp: e.timeStamp, now: performance.now() });
  }, true);

  const canvas = new OffscreenCanvas(10, 1);
  const ctx = canvas.getContext('2d', { willReadFrequently: true });
  ctx.imageSmoothingEnabled = false;
  const readMarker = (video) => {
    const r = L.region;
    const t = performance.now();
    const k = video.videoWidth / r.screenW;
    ctx.drawImage(video, r.x * k, r.y * k, r.blockW * r.blocks * k, r.blockH * k, 0, 0, r.blocks, 1);
    const d = ctx.getImageData(0, 0, r.blocks, 1).data;
    L.readMs.push(performance.now() - t);
    const bit = (i) => (d[i * 4] > 127 ? 1 : 0);
    if (!bit(0) || bit(1)) return -1;
    let v = 0, parity = 0;
    for (let i = 0; i < 7; i++) if (bit(i + 2)) { v |= 1 << i; parity ^= 1; }
    return parity === bit(9) ? v : -2;
  };
  L.readMarker = readMarker;
  const arm = (video) => {
    const onFrame = (now, m) => {
      video.requestVideoFrameCallback(onFrame);
      const cb = performance.now();
      if (!L.on) return;
      const f = { cb, now, rtp: m.rtpTimestamp, recv: m.receiveTime, pres: m.presentationTime, exp: m.expectedDisplayTime, proc: m.processingDuration, n: m.presentedFrames, w: m.width, h: m.height };
      L.frames.push(f);
      if (L.pending !== null && readMarker(video) === L.pending) {
        L.found.push({ counter: L.pending, i: L.frames.length - 1 });
        L.pending = null;
        L.resolve?.(true);
      }
    };
    video.requestVideoFrameCallback(onFrame);
  };
  document.addEventListener('DOMContentLoaded', () => arm(document.getElementById('screen')));
  L.expect = (counter, timeoutMs) => new Promise((resolve) => {
    L.pending = counter;
    const t = setTimeout(() => { L.pending = null; L.resolve = null; resolve(false); }, timeoutMs);
    L.resolve = (v) => { clearTimeout(t); L.resolve = null; resolve(v); };
  });
  L.stats = async () => {
    const pc = L.pcs.at(-1);
    const report = await pc.getStats();
    const out = {};
    const codecs = new Map();
    for (const r of report.values()) if (r.type === 'codec') codecs.set(r.id, r);
    for (const r of report.values()) {
      if (r.type === 'inbound-rtp' && r.kind === 'video') {
        out.video = {};
        for (const k of ['framesDecoded', 'framesDropped', 'framesReceived', 'keyFramesDecoded', 'bytesReceived', 'packetsReceived', 'packetsLost', 'totalDecodeTime', 'jitterBufferDelay', 'jitterBufferTargetDelay', 'jitterBufferMinimumDelay', 'jitterBufferEmittedCount', 'totalProcessingDelay', 'totalAssemblyTime', 'framesAssembledFromMultiplePackets', 'decoderImplementation', 'powerEfficientDecoder', 'frameWidth', 'frameHeight', 'freezeCount', 'totalFreezesDuration', 'jitter', 'nackCount'])
          out.video[k] = r[k];
        const c = codecs.get(r.codecId);
        out.codec = c && { mime: c.mimeType, fmtp: c.sdpFmtpLine };
      }
      if (r.type === 'candidate-pair' && r.nominated) out.rttMs = r.currentRoundTripTime * 1000;
    }
    const rec = pc.getReceivers().find((x) => x.track?.kind === 'video');
    out.jitterBufferTarget = rec?.jitterBufferTarget ?? null;
    return out;
  };
})();
