// 실험: 왕복 시간이 길 때 web/codec.js가 거는 지터 버퍼 목표(30/50 ms)를 0으로 바꾼다.
// 중계기는 지연만 더하고 흔들림은 넣지 않는다. 흔들리는 망에서 끊기는지는 따로 재야 한다.
(() => {
  for (const name of ['jitterBufferTarget', 'playoutDelayHint']) {
    const d = Object.getOwnPropertyDescriptor(RTCRtpReceiver.prototype, name);
    if (d?.set) Object.defineProperty(RTCRtpReceiver.prototype, name, { ...d, set() { d.set.call(this, 0); } });
  }
})();
