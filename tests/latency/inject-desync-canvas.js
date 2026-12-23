// 실험: <video> 대신 desynchronized 캔버스에 디코딩된 프레임을 바로 그린다. 제품에는 들어가지 않는다.
// 실제로 빨라지는지는 보는 모니터의 DDA 시각(--viewer)으로만 판단한다.
(() => {
  let started = false;
  const start = (video) => {
    if (started || !video.srcObject || !window.MediaStreamTrackProcessor) return;
    const track = video.srcObject.getVideoTracks()[0];
    if (!track) return;
    started = true;
    const canvas = document.createElement('canvas');
    canvas.id = 'latDesync';
    document.body.append(canvas);
    const ctx = canvas.getContext('2d', { desynchronized: true, alpha: false });
    window.__latDesync = () => ({ desync: ctx.getContextAttributes().desynchronized, frames: n });
    let n = 0;
    const reader = new MediaStreamTrackProcessor({ track, maxBufferSize: 1 }).readable.getReader();
    (async () => {
      for (;;) {
        const { value: frame, done } = await reader.read();
        if (done) return;
        const r = video.getBoundingClientRect(), d = devicePixelRatio;
        const k = Math.min(r.width / frame.displayWidth, r.height / frame.displayHeight);
        const w = Math.round(frame.displayWidth * k * d), h = Math.round(frame.displayHeight * k * d);
        if (canvas.width !== w || canvas.height !== h) {
          canvas.width = w; canvas.height = h;
          Object.assign(canvas.style, { position: 'fixed', zIndex: 2147483647, pointerEvents: 'none', width: `${w / d}px`, height: `${h / d}px`, left: `${r.left + (r.width - w / d) / 2}px`, top: `${r.top + (r.height - h / d) / 2}px` });
        }
        ctx.drawImage(frame, 0, 0, w, h);
        frame.close();
        n++;
      }
    })();
  };
  setInterval(() => { const v = document.getElementById('screen'); if (v) start(v); }, 200);
})();
