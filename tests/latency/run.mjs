// 같은 PC 안에서 입력부터 표시까지의 지연을 잰다. 사용법은 README.md.
import { spawn } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, writeFileSync, existsSync, rmSync } from 'node:fs';
import { createInterface } from 'node:readline';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const opt = Object.fromEntries(process.argv.slice(2).map((a) => a.replace(/^--/, '').split(/=(.*)/s).slice(0, 2)));
const need = (k) => { if (!opt[k]) throw new Error(`--${k}= 가 필요하다`); return opt[k]; };
const hostExe = path.resolve(need('host'));
const webDir = path.resolve(need('web'));
const outFile = path.resolve(need('out'));
const codec = opt.codec ?? 'auto';
const mode = opt.mode ?? 'static';
const relayMs = opt.relay ? Number(opt.relay) : 0;
const rounds = Number(opt.rounds ?? 3);
const roundMs = Math.min(18000, Number(opt.seconds ?? 16) * 1000); // 소유자가 쓰는 PC라 한 번에 20초를 넘기지 않는다.
const minIdleMs = Math.max(45000, Number(opt.idle ?? 45) * 1000);
const maxCpu = Number(opt.maxcpu ?? 40);
const maxWaitMs = Number(opt.maxwait ?? 900) * 1000;
const chromeExe = opt.chrome ?? 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const targetExe = path.join(here, 'out', 'target', 'target.exe');
const X = 40, Y = 40;
let SCREEN_W = Number(opt.screenw ?? 0); // 안 주면 호스트의 주 모니터 너비를 쓴다.

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const log = (...a) => console.error(...a);
const children = [];
const qpcMs = () => Number(process.hrtime.bigint()) / 1e6; // Windows의 hrtime은 QPC다.
mkdirSync(path.dirname(outFile), { recursive: true });
const temp = mkdtempSync(path.join(os.tmpdir(), 'opti-lat-'));

function start(exe, args, env) {
  const child = spawn(exe, args, { stdio: ['pipe', 'pipe', 'ignore'], env: { ...process.env, ...env }, windowsHide: true });
  children.push(child);
  const waiters = [], backlog = [], listeners = [];
  createInterface({ input: child.stdout }).on('line', (line) => {
    line = line.trim();
    for (const l of listeners) l(line);
    const i = waiters.findIndex((w) => line.startsWith(w.prefix));
    if (i >= 0) waiters.splice(i, 1)[0].resolve(line); else backlog.push(line);
    if (backlog.length > 50) backlog.shift();
  });
  child.expect = (prefix, ms = 8000) => {
    const i = backlog.findIndex((l) => l.startsWith(prefix));
    if (i >= 0) return Promise.resolve(backlog.splice(i, 1)[0]);
    return new Promise((resolve, reject) => {
      const w = { prefix, resolve: (v) => { clearTimeout(t); resolve(v); } };
      const t = setTimeout(() => { waiters.splice(waiters.indexOf(w), 1); reject(new Error(`응답 없음: ${prefix}`)); }, ms);
      waiters.push(w);
    });
  };
  child.say = (s) => child.stdin.write(s + '\n');
  child.onLine = (f) => listeners.push(f);
  return child;
}

class Cdp {
  static async open(url) {
    const c = new Cdp();
    c.ws = new WebSocket(url);
    c.id = 0; c.waiting = new Map(); c.handlers = [];
    await new Promise((res, rej) => { c.ws.onopen = res; c.ws.onerror = () => rej(new Error('CDP 연결 실패')); });
    c.ws.onmessage = ({ data }) => {
      const m = JSON.parse(data);
      if (m.id) { const w = c.waiting.get(m.id); c.waiting.delete(m.id); m.error ? w.rej(new Error(m.error.message)) : w.res(m.result); }
      else for (const h of c.handlers) h(m);
    };
    return c;
  }
  send(method, params = {}, sessionId) {
    const id = ++this.id;
    return new Promise((res, rej) => { this.waiting.set(id, { res, rej }); this.ws.send(JSON.stringify({ id, method, params, sessionId })); });
  }
}

const cpuSample = () => os.cpus().reduce((a, c) => { const t = Object.values(c.times).reduce((x, y) => x + y, 0); return { idle: a.idle + c.times.idle, total: a.total + t }; }, { idle: 0, total: 0 });
const cpuPct = (a, b) => Math.round((1 - (b.idle - a.idle) / (b.total - a.total)) * 1000) / 10;

let chrome, cdp;
async function main() {
  const tracePath = outFile.replace(/\.json$/, '') + '.trace.bin';
  const target = start(targetExe, ['window', String(X), String(Y), mode]);
  const [, freq, blockW, blockH, blocks] = (await target.expect('READY')).split(' ').map(Number);
  const waitIdle = async () => {
    const t0 = Date.now();
    for (;;) {
      target.say('idle');
      const idle = Number((await target.expect('IDLE')).split(' ')[1]);
      if (idle >= minIdleMs) {
        // 다른 프로그램이 CPU를 다 쓰고 있으면 비교가 되지 않으니 가라앉을 때까지 기다린다. 측정 중 사용률은 따로 적는다.
        const c = cpuSample(); await sleep(2000);
        if (cpuPct(c, cpuSample()) <= maxCpu) return idle;
      }
      if (Date.now() - t0 > maxWaitMs) throw new Error('소유자가 PC를 쓰고 있거나 CPU가 바빠서 재지 못했다');
      await sleep(Math.min(5000, Math.max(500, minIdleMs - idle + 200)));
    }
  };

  const transfer = path.join(temp, 'transfer');
  mkdirSync(transfer);
  // 호스트가 실행할 때마다 새로 만드는 로컬 관리 키다. 임시 폴더로 받아 메모리에서만 쓰고, 호스트가 끝나며 지운다.
  const keyPath = path.join(temp, 'local.key');
  const host = start(hostExe, [webDir, transfer, keyPath], { OPTI_LAT_TRACE: tracePath });
  const port = Number(await new Promise((res, rej) => { host.onLine(res); host.on('exit', () => rej(new Error('호스트가 바로 끝났다'))); }));
  const origin = `http://127.0.0.1:${port}`;
  const localHeader = { 'X-TailRemote-Local': readFileSync(keyPath, 'utf8').trim() };
  const device = await new Promise((resolve, reject) => http.get(origin + '/api/status', { headers: localHeader }, (res) => {
    let body = '';
    res.on('data', (d) => { body += d; }).on('end', () => (res.statusCode === 200 ? resolve(JSON.parse(body)) : reject(new Error('status ' + res.statusCode))));
  }).on('error', reject));
  const display = device.displays.find((d) => d.primary);
  SCREEN_W ||= display.pixelWidth || display.width;
  if (opt.hz && Math.abs(display.refreshRate - Number(opt.hz)) > 2) throw new Error(`주 모니터가 ${display.refreshRate}Hz라 ${opt.hz}Hz 측정을 할 수 없다`);
  log('host', port, 'codecs', device.codecs, 'display', display.width ?? '', display.height ?? '', display.refreshRate);

  let relay;
  if (relayMs > 0) relay = start(targetExe, ['relay', String(relayMs), String(opt.jitter ?? 0), String(opt.loss ?? 0), String(opt.sweep ?? 0)]);
  const relayPort = relay ? Number((await relay.expect('RELAY')).split(' ')[1]) : 0;

  await waitIdle(); // 크롬 창이 뜨는 동안 앞 창이 바뀔 수 있어 이것도 쉬는 때에만 한다.
  const profile = path.join(temp, 'chrome');
  chrome = spawn(chromeExe, [
    `--user-data-dir=${profile}`, '--remote-debugging-port=0', '--remote-debugging-address=127.0.0.1',
    '--no-first-run', '--no-default-browser-check', '--disable-sync', '--disable-background-networking', '--disable-component-update',
    '--disable-features=CalculateNativeWinOcclusion,Translate', '--disable-backgrounding-occluded-windows',
    '--disable-renderer-backgrounding', '--disable-background-timer-throttling', '--autoplay-policy=no-user-gesture-required',
    '--mute-audio', '--window-size=1600,900', '--window-position=2600,1500', ...(opt.chromeflags ? opt.chromeflags.split(' ') : []), 'about:blank',
  ], { stdio: 'ignore' });
  children.push(chrome);
  const portFile = path.join(profile, 'DevToolsActivePort');
  for (let i = 0; i < 100 && !existsSync(portFile); i++) await sleep(100);
  await sleep(200);
  const [dport, dpath] = readFileSync(portFile, 'utf8').trim().split('\n');
  cdp = await Cdp.open(`ws://127.0.0.1:${dport}${dpath}`);
  const version = await cdp.send('Browser.getVersion');
  const { targetInfos } = await cdp.send('Target.getTargets');
  const page = targetInfos.find((t) => t.type === 'page');
  const { sessionId } = await cdp.send('Target.attachToTarget', { targetId: page.targetId, flatten: true });
  const S = (m, p) => cdp.send(m, p, sessionId);
  const ev = async (expression) => {
    const r = await S('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
    return r.result.value;
  };
  // 보는 창을 모니터 밖에 둔다. 화면에 두면 캡처가 자기 자신을 다시 잡아 계속 바뀌고, 소유자의 화면도 가린다.
  const { windowId } = await cdp.send('Browser.getWindowForTarget', { targetId: page.targetId });
  await cdp.send('Browser.setWindowBounds', { windowId, bounds: { left: 2700, top: 1600, width: 1600, height: 900 } });
  const { bounds } = await cdp.send('Browser.getWindowForTarget', { targetId: page.targetId });
  await S('Page.enable'); await S('Runtime.enable'); await S('Performance.enable', { timeDomain: 'timeTicks' });
  await S('Emulation.setFocusEmulationEnabled', { enabled: true });
  if (relay) {
    await S('Runtime.addBinding', { name: '__latRelayAsk' });
    cdp.handlers.push(async (m) => {
      if (m.method !== 'Runtime.bindingCalled' || m.params.name !== '__latRelayAsk') return;
      relay.say('host ' + m.params.payload);
      await relay.expect('HOST');
      await ev(`window.__latRelayDone(${relayPort})`);
    });
    await S('Page.addScriptToEvaluateOnNewDocument', { source: 'window.__latRelay = (p) => new Promise((r) => { window.__latRelayDone = r; window.__latRelayAsk(String(p)); });' });
  }
  await S('Page.addScriptToEvaluateOnNewDocument', { source: readFileSync(path.join(here, 'page-probe.js'), 'utf8') });
  if (opt.inject) await S('Page.addScriptToEvaluateOnNewDocument', { source: readFileSync(path.resolve(opt.inject), 'utf8') });
  await S('Page.addScriptToEvaluateOnNewDocument', { source: `try{localStorage.setItem('tailremote.display.' + ${JSON.stringify(display.id)}, JSON.stringify({codec:${JSON.stringify(codec)},dataSaver:false,audio:false}))}catch{}` });
  await S('Network.enable'); await S('Network.setExtraHTTPHeaders', { headers: localHeader });
  await S('Page.navigate', { url: origin + '/' });
  let ready = false;
  for (let i = 0; i < 100 && !ready; i++) {
    await sleep(200);
    ready = await ev(`(() => { const v = document.getElementById('screen'); return !!v && v.videoWidth > 0 && window.__lat?.pcs.at(-1)?.connectionState === 'connected'; })()`).catch(() => false);
  }
  if (!ready) throw new Error('영상이 나오지 않았다: ' + await ev(`document.getElementById('connectionSub')?.textContent + ' / ' + document.getElementById('connectionTitle')?.textContent`));
  await ev(`(() => { __lat.region = { x: ${X}, y: ${Y}, blockW: ${blockW}, blockH: ${blockH}, blocks: ${blocks}, screenW: ${SCREEN_W} }; document.getElementById('stage').focus(); })()`);
  await sleep(6000); // 접속 직후의 대역폭 추정과 지터 버퍼가 자리를 잡게 둔다.

  // 브라우저 시계와 QPC를 맞춘다. 왕복이 가장 짧은 표본을 쓴다. 오차는 왕복의 절반보다 작다.
  let clock = { rtt: Infinity };
  for (let i = 0; i < 300; i++) {
    const a = qpcMs(); const p = await ev('performance.now()'); const b = qpcMs();
    if (b - a < clock.rtt) clock = { rtt: b - a, offset: (a + b) / 2 - p };
  }
  const metrics = Object.fromEntries((await S('Performance.getMetrics')).metrics.map((m) => [m.name, m.value]));
  clock.navigationStartMs = metrics.NavigationStart * 1000;

  // 실제 합성 시각: 호스트 모니터(--dda=장치)와 보는 모니터(--viewer=장치)
  const dda = {}, ddaLog = { host: [], viewer: [] };
  const startDda = async (who, dev) => {
    const p = start(targetExe, ['dda', dev]);
    const [, w, h] = (await p.expect('DDA')).split(' ').map(Number);
    p.onLine((l) => { if (l.startsWith('V ')) { const [, v, pres, got, done] = l.split(' ').map(Number); ddaLog[who].push({ v, pres: pres / freq * 1000, got: got / freq * 1000, done: done / freq * 1000 }); } });
    dda[who] = { p, w, h };
  };
  if (opt.dda) {
    await startDda('host', opt.dda);
    dda.host.p.say(`points ${X + blockW / 2} ${Y + blockH / 2} ${blockW} ${blocks}`);
  }
  if (opt.viewer) await startDda('viewer', opt.viewer);
  const showViewer = async () => {
    if (!opt.viewer) return;
    const [vx, vy] = opt.viewerat.split(',').map(Number);
    await cdp.send('Browser.setWindowBounds', { windowId, bounds: { left: vx, top: vy, width: 800, height: 800 } });
    await sleep(150);
    await cdp.send('Browser.setWindowBounds', { windowId, bounds: { windowState: 'fullscreen' } });
    await S('Page.bringToFront');
    await sleep(700);
    const g = await ev(`(() => { const v = document.getElementById('screen'), r = v.getBoundingClientRect(), d = devicePixelRatio; return { l: r.left * d, t: r.top * d, w: r.width * d, h: r.height * d, vw: v.videoWidth, vh: v.videoHeight, iw: innerWidth * d, ih: innerHeight * d, sx: screenX, sy: screenY }; })()`);
    const k = Math.min(g.w / g.vw, g.h / g.vh), ox = g.l + (g.w - g.vw * k) / 2, oy = g.t + (g.h - g.vh * k) / 2, z = k * g.vw / SCREEN_W;
    dda.viewer.p.say(`points ${ox + (X + blockW / 2) * z} ${oy + (Y + blockH / 2) * z} ${blockW * z} ${blocks}`);
    if (!result.viewerGeometry) { result.viewerGeometry = g; log('보는 창', JSON.stringify(g)); }
  };
  const hideViewer = async () => {
    if (!opt.viewer) return;
    await cdp.send('Browser.setWindowBounds', { windowId, bounds: { windowState: 'normal' } });
    await cdp.send('Browser.setWindowBounds', { windowId, bounds: { left: 2700, top: 1600, width: 1600, height: 900 } });
  };

  const keyLog = [];
  let userBack = null;
  target.onLine((l) => {
    if (l.startsWith('K ')) { const [, c, t0, t1] = l.split(' ').map(Number); keyLog.push({ counter: c, msg: t0 / freq * 1000, painted: t1 / freq * 1000 }); }
    else if (l.startsWith('U ')) userBack = l;
  });
  let counter = 0;
  const result = { label: opt.label ?? path.basename(outFile, '.json'), hostExe: path.basename(path.dirname(hostExe)), host: path.basename(path.dirname(path.dirname(path.dirname(hostExe)))), codec, mode, relayOneWayMs: relayMs, jitterMs: Number(opt.jitter ?? 0), lossPct: Number(opt.loss ?? 0), sweepMs: Number(opt.sweep ?? 0), inject: opt.inject ?? null, chrome: version.product, bounds: bounds, display: { hz: display.refreshRate }, clock, freq, rounds: [], tracePath };
  for (let r = 0; r < rounds; r++) {
    const idle = await waitIdle();
    userBack = null;
    const cpu0 = cpuSample();
    await showViewer();
    target.say('focus');
    if ((await target.expect('FOCUS')) !== 'FOCUS ok') { await hideViewer(); target.say('restore'); await target.expect('RESTORED'); log('시험 창을 앞으로 가져오지 못했다'); continue; }
    target.say('guard'); await target.expect('GUARD');
    const stats0 = await ev('__lat.stats()');
    await ev('void (__lat.on = true)');
    const gpu = spawn('nvidia-smi', ['--query-gpu=utilization.gpu,utilization.encoder,utilization.decoder,clocks.sm,power.draw', '--format=csv,noheader,nounits', '-l', '3'], { stdio: ['ignore', 'pipe', 'ignore'], windowsHide: true });
    const gpuRows = [];
    gpu.on('error', () => {});
    gpu.stdout?.on('data', (d) => { for (const l of String(d).trim().split('\n')) gpuRows.push(l.split(',').map(Number)); });
    const warm = opt.warm ? start(path.join(here, 'out/encbench/encbench.exe'), ['keep', opt.warm]) : null; // 실험: GPU 클럭 붙잡기
    if (warm) await sleep(1200);
    const t0 = Date.now();
    const round = { idleMs: idle, startQpcMs: qpcMs(), sent: 0, missed: 0 };
    await sleep(mode === 'motion' ? 1200 : 300);
    while (Date.now() - t0 < roundMs && !userBack) {
      const next = (counter + 1) & 127;
      const found = ev(`__lat.expect(${next}, 1500)`);
      target.say('arm');
      if ((await target.expect('ARM')) !== 'ARM ok' || userBack) { found.catch(() => {}); break; }
      const key = { code: 'F20', key: 'F20', windowsVirtualKeyCode: 0x83, nativeVirtualKeyCode: 0x83 };
      await S('Input.dispatchKeyEvent', { type: 'rawKeyDown', ...key });
      await S('Input.dispatchKeyEvent', { type: 'keyUp', ...key });
      counter = next; round.sent++;
      if (!(await found)) { round.missed++; log('놓침', next); if (round.sent === 3 && round.missed === 3) throw new Error('화면 변화를 하나도 찾지 못했다. 해상도나 시험 창 위치를 확인한다'); if (keyLog.at(-1)?.counter !== next) break; }
      await sleep(mode === 'motion' ? 120 + Math.random() * 180 : 250 + Math.random() * 450);
    }
    await ev('void (__lat.on = false)');
    await hideViewer();
    target.say('restore'); await target.expect('RESTORED');
    gpu.kill(); warm?.kill(); round.gpu = gpuRows;
    round.endQpcMs = qpcMs(); round.userBack = userBack; round.cpuPct = cpuPct(cpu0, cpuSample());
    round.stats0 = stats0; round.stats1 = await ev('__lat.stats()');
    result.rounds.push(round);
    log(`round ${r + 1}: sent ${round.sent} missed ${round.missed} cpu ${round.cpuPct}%`, userBack ?? '');
    if (userBack) break; // 사용자가 돌아왔다. 모은 것만 저장하고 끝낸다.
    if (r + 1 < rounds) await sleep(1000);
  }
  result.page = await ev('({ keys: __lat.keys, sends: __lat.sends, frames: __lat.frames, found: __lat.found, readMs: __lat.readMs, offerFps: __lat.offerFps, raf: __lat.raf })');
  result.keyLog = keyLog; result.dda = ddaLog;
  await cdp.send('Browser.close').catch(() => {});
  host.stdin.write('quit\n');
  await Promise.race([new Promise((r) => host.on('exit', r)), sleep(30000)]); // 호스트는 끝날 때 시각 기록을 쓴다.
  if (!existsSync(tracePath)) throw new Error('호스트가 시각 기록을 남기지 않았다');
  writeFileSync(outFile, JSON.stringify(result));
  log('saved', outFile);
}

let code = 0;
try { await main(); } catch (e) { log('실패:', e.message); code = 1; }
for (const c of children) if (c.exitCode === null) { try { c.stdin?.write('quit\n'); } catch {} }
await sleep(1500);
for (const c of children) if (c.exitCode === null) c.kill(); // 이 스크립트가 띄운 것만 끝낸다.
await sleep(500);
try { rmSync(temp, { recursive: true, force: true, maxRetries: 5, retryDelay: 300 }); } catch {}
process.exit(code);
