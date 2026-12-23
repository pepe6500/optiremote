// 실험: 접속할 때 호스트에 요청하는 fps를 60에서 90으로 바꾼다. 75Hz 모니터에서 nativeRate 갈래(간격의 3/4만 막기)를 타게 한다.
// 적용됐는지는 호스트가 실제로 보낸 프레임 수로 확인한다(75Hz 모니터에서 60이 아니라 75 근처여야 한다).
(() => {
  const real = window.fetch;
  window.fetch = (url, init) => {
    if (init && typeof init.body === 'string' && String(url).includes('/api/offer')) {
      init = { ...init, body: init.body.replace('"fps":60', '"fps":90') };
    }
    return real(url, init);
  };
})();
