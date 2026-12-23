// 실험: 호스트에 보내는 fps를 120으로 바꾼다. 75Hz 모니터에서 nativeRate 갈래(간격의 3/4만 막기)를 타게 한다.
// 프레임 수가 늘고 비트레이트 한도는 그대로라 화면이 계속 움직이면 프레임당 비트가 줄 수 있다. 결과는 따로 적는다.
(() => {
  const real = window.fetch;
  window.fetch = (url, init) => {
    if (init && typeof init.body === 'string' && String(url).includes('/api/sessions')) {
      init = { ...init, body: init.body.replace('"fps":60', '"fps":120') };
    }
    return real(url, init);
  };
})();
