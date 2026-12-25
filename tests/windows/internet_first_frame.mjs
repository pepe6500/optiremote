// Signs in over internet access in a real browser and waits for the first picture. Then a guest of a temporary
// share comes in at the same address with another browser profile, is let in, watches and is sent away.
// The host is tailremote-http-test.exe with its pretend Let's Encrypt and DuckDNS. Only this browser is told where
// the made-up name leads and to accept the made-up certificate. No picture is saved.
// With --control the guest also moves the real mouse of this PC, after waiting longer for his approval than a
// stranger's connection may last. That is meant for CI. Without it no input is sent.
//   node internet_first_frame.mjs --host=<tailremote-http-test.exe> --web=<web> [--chrome=<chrome.exe>] [--control]
import { spawn, spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createServer } from 'node:net';
import { createInterface } from 'node:readline';
import os from 'node:os';
import path from 'node:path';

const opt = Object.fromEntries(process.argv.slice(2).map((a) => a.replace(/^--/, '').split(/=(.*)/s).slice(0, 2)));
const control = 'control' in opt;
const chromeExe = opt.chrome ?? 'C:/Program Files/Google/Chrome/Application/chrome.exe';
const NAME = 'myhome.duckdns.org', PASSWORD = 'a password for tests';
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const temp = mkdtempSync(path.join(os.tmpdir(), 'opti-internet-'));
const children = [];

async function until(what, ms, probe) {
  const end = Date.now() + ms;
  for (let last; ; await sleep(100)) {
    try { const got = await probe(); if (got) return got; last = JSON.stringify(got); } catch (e) { last = e.message; }
    if (Date.now() > end) throw new Error(`${what}: not within ${ms} ms (${last})`);
  }
}
function check(ok, what) { if (!ok) throw new Error(what); console.log(`ok  ${what}`); }
const freePort = () => new Promise((resolve) => {
  const s = createServer().listen(0, '127.0.0.1', () => { const { port } = s.address(); s.close(() => resolve(port)); });
});

class Cdp {
  static async open(url) {
    const c = new Cdp();
    c.ws = new WebSocket(url); c.id = 0; c.waiting = new Map();
    await new Promise((res, rej) => { c.ws.onopen = res; c.ws.onerror = () => rej(new Error('no DevTools connection')); });
    c.ws.onmessage = ({ data }) => {
      const m = JSON.parse(data), w = c.waiting.get(m.id);
      if (!w) return;
      c.waiting.delete(m.id);
      if (m.error) w.rej(new Error(m.error.message)); else w.res(m.result);
    };
    return c;
  }
  send(method, params = {}, sessionId) {
    const id = ++this.id;
    return new Promise((res, rej) => { this.waiting.set(id, { res, rej }); this.ws.send(JSON.stringify({ id, method, params, sessionId })); });
  }
}

// A page with a browser profile of its own, watched through DevTools.
async function openPage(cdp) {
  const { browserContextId } = await cdp.send('Target.createBrowserContext');
  const { targetId } = await cdp.send('Target.createTarget', { url: 'about:blank', browserContextId, newWindow: true });
  const { sessionId } = await cdp.send('Target.attachToTarget', { targetId, flatten: true });
  const send = (method, params) => cdp.send(method, params, sessionId);
  await send('Page.enable');
  await send('Emulation.setFocusEmulationEnabled', { enabled: true });
  await send('Page.addScriptToEvaluateOnNewDocument', { source: `
    window.__peers = [];
    const Peer = RTCPeerConnection;
    window.RTCPeerConnection = class extends Peer { constructor(...a) { super(...a); window.__peers.push(this); } };
    const none = { readText: async () => '', writeText: async () => {}, read: async () => [], write: async () => {} };
    Object.defineProperty(navigator, 'clipboard', { value: none });` });
  return {
    send,
    go: (url) => send('Page.navigate', { url }),
    async ask(expression) {
      const r = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
      if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
      return r.result.value;
    },
    connected() { return this.ask(`window.__peers.at(-1)?.connectionState === 'connected'`); },
    async firstPicture() {
      try { await until('first picture', 15000, () => this.ask(`${byId('screen')}.videoWidth > 0`)); } catch (e) {
        throw new Error(`${e.message}. The page says: ${await this.ask(`JSON.stringify([${byId('connection')}.innerText,
          window.__peers.map((p) => [p.connectionState, p.iceConnectionState, p.signalingState])])`)}`);
      }
    },
    // Once pictures arrive: how many, and from which port of the PC.
    async picture() {
      await this.firstPicture();
      return until('decoded frames', 5000, () => this.ask(`(async () => {
        const all = [...(await window.__peers.at(-1).getStats()).values()];
        const video = all.find((s) => s.type === 'inbound-rtp' && s.kind === 'video');
        const pair = all.find((s) => s.type === 'candidate-pair' && s.nominated && s.state === 'succeeded');
        const remote = pair && all.find((s) => s.id === pair.remoteCandidateId);
        return video?.framesDecoded > 0 && remote && { frames: video.framesDecoded, address: remote.address, port: remote.port,
          size: ${byId('screen')}.videoWidth + 'x' + ${byId('screen')}.videoHeight };
      })()`));
    },
  };
}
const byId = (id) => `document.getElementById('${id}')`;

// Where the mouse of this PC is, as parts of the main screen.
function cursor() {
  const r = spawnSync('powershell', ['-NoProfile', '-Command', `Add-Type -AssemblyName System.Windows.Forms
    $p = [System.Windows.Forms.Cursor]::Position; $s = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
    "$($p.X / $s.Width) $($p.Y / $s.Height)"`], { encoding: 'utf8' });
  const [x, y] = r.stdout.trim().split(' ').map(Number);
  return { x, y };
}

// Someone else is let in for a while, at the same address, while the owner stays connected.
async function guestVisit({ cdp, call, owner, ownerPort, firstUdpPort }) {
  const made = await (await call('/api/share', { minutes: 15 })).json();
  const [link] = made.links;
  check(link.internet === true && link.url === `https://${NAME}/#share=${made.code.replaceAll('-', '')}`, 'the share has a link to the internet address');
  const share = () => call(`/api/share?window=${made.window}`).then((r) => r.json());
  const watching = setInterval(() => share().catch(() => {}), 1000);   // What the owner's window does
  try {
    const page = await openPage(cdp);
    await page.go(link.url);
    await until('guest form', 10000, () => page.ask(`!!${byId('guestForm')} && !${byId('guestForm')}.hidden`));
    check(await page.ask(`${byId('guestCode')}.value`) === made.code && await page.ask('location.hash') === '', 'the code moves from the address into the form');
    check((await share()).phase === 'waiting', 'opening the link asks for nothing');
    await page.ask(`${byId('guestName')}.value = 'Visitor'; ${byId('guestForm')}.requestSubmit()`);
    const asked = await until('request', 5000, async () => { const s = await share(); return s.phase === 'requested' && s; });
    check(asked.via === 'internet' && asked.guestName === 'Visitor', 'the owner is asked, and told that it comes from the internet');
    check(await page.ask(`fetch('/api/status').then((r) => r.status)`) === 401, 'nothing is told before the owner answers');
    if (control) {
      await sleep(35000);   // A stranger's connection ends after 30 seconds
      check((await share()).phase === 'requested' && await page.ask(`!${byId('guestCancel')}.hidden`), 'the guest still waits after 35 seconds');
    }
    check((await call('/api/share/decision', { window: made.window, request: asked.request, allow: true })).ok, 'the owner allows it');

    const seen = await page.picture();
    check(seen.address === '127.0.0.1' && seen.port !== ownerPort && seen.port >= firstUdpPort && seen.port < firstUdpPort + 4, `the guest sees the screen (${seen.size}, port ${seen.port})`);
    check(await page.ask(`Promise.all(['/api/clipboard', '/api/device', '/api/share', '/api/internet'].map((p) => fetch(p).then((r) => r.json()))).then((all) => all.every((r) => r.code === 'guest-not-allowed'))`), 'but gets nothing else');
    check((await call('/api/internet')).status === 423 && (await call('/api/internet', { signOutEveryone: true })).status === 423, 'the settings of this PC are locked meanwhile');
    if (control) {
      // The picture keeps its shape, so there may be empty bands beside it.
      const box = await page.ask(`((v, r) => {
        const scale = Math.min(r.width / v.videoWidth, r.height / v.videoHeight);
        const width = v.videoWidth * scale, height = v.videoHeight * scale;
        return { left: r.left + (r.width - width) / 2, top: r.top + (r.height - height) / 2, width, height };
      })(${byId('screen')}, ${byId('screen')}.getBoundingClientRect())`);
      for (const at of [0.3, 0.7]) {
        await until(`mouse at ${at}`, 10000, async () => {
          for (const nudge of [0.02, 0]) await page.send('Input.dispatchMouseEvent', { type: 'mouseMoved', x: box.left + box.width * (at + nudge), y: box.top + box.height * (at + nudge) });
          await sleep(200);
          const now = cursor();
          if (Math.abs(now.x - at) < 0.05 && Math.abs(now.y - at) < 0.05) return true;
          throw new Error(`it is at ${now.x.toFixed(2)}, ${now.y.toFixed(2)}`);
        });
      }
      check(true, 'the guest moves the mouse');
    }

    check((await call('/api/share/end', {})).ok, 'the owner ends it');
    await until('end', 10000, async () => !(await page.connected()) && await page.ask(`!${byId('guestAgain')}.hidden`));
    check(await page.ask(`fetch('/api/status').then((r) => r.status)`) === 401, 'the guest is out');
    check(await owner.connected() && (await call('/api/internet')).status === 200, 'the owner is still connected');
  } finally { clearInterval(watching); }
}

async function run() {
  // --- The host, with internet access turned on ---
  mkdirSync(path.join(temp, 'files'));
  const keyFile = path.join(temp, 'local.key');
  const host = spawn(opt.host, [path.resolve(opt.web), path.join(temp, 'files'), keyFile, '', PASSWORD], { stdio: ['pipe', 'pipe', 'inherit'], windowsHide: true });
  children.push(host);
  const localPort = await new Promise((resolve, reject) => {
    createInterface({ input: host.stdout }).once('line', (line) => resolve(Number(line)));
    host.once('exit', (code) => reject(new Error(`the host ended with ${code}`)));
  });
  const local = `http://127.0.0.1:${localPort}`;
  const headers = { 'X-TailRemote-Local': readFileSync(keyFile, 'utf8').trim(), Origin: local, 'Content-Type': 'application/json' };
  const insidePort = await freePort(), firstUdpPort = 28150;
  // What the PC's own windows ask the host.
  const call = (where, body) => fetch(local + where, body ? { method: 'POST', headers, body: JSON.stringify(body) } : { headers });
  const answer = await call('/api/internet', {
    enabled: true, provider: 'duckdns', domain: NAME, token: 'good-token', insidePort, firstUdpPort, acceptTerms: true, password: PASSWORD });
  check(answer.status === 200, 'internet access is accepted');
  const status = () => call('/api/internet').then((r) => r.json());
  await until('certificate and listener', 20000, async () => (await status()).state === 'on');
  check(true, 'certificate issued and listener open');

  // --- A browser that knows only the address and the password ---
  const profile = path.join(temp, 'chrome');
  children.push(spawn(chromeExe, ['--headless=new', `--user-data-dir=${profile}`, '--remote-debugging-port=0', '--remote-debugging-address=127.0.0.1',
    `--host-resolver-rules=MAP ${NAME} 127.0.0.1:${insidePort}`, '--ignore-certificate-errors', '--no-first-run', '--no-default-browser-check',
    '--disable-sync', '--disable-background-networking', '--disable-component-update', '--mute-audio',
    '--autoplay-policy=no-user-gesture-required', '--window-size=1280,720', 'about:blank'], { stdio: 'ignore' }));
  const portFile = path.join(profile, 'DevToolsActivePort');
  await until('browser', 15000, () => existsSync(portFile) && readFileSync(portFile, 'utf8').includes('\n'));
  const [port, where] = readFileSync(portFile, 'utf8').trim().split('\n');
  const cdp = await Cdp.open(`ws://127.0.0.1:${port}${where}`);
  const owner = await openPage(cdp);
  const { ask } = owner;
  await owner.go(`https://${NAME}/`);
  const signIn = (password) => ask(`${byId('authToken')}.value = ${JSON.stringify(password)}; ${byId('authForm')}.requestSubmit()`);
  await until('sign-in page', 10000, () => ask(`!!${byId('authForm')} && !${byId('authForm')}.hidden`));
  check(await ask(`location.protocol + isSecureContext`) === 'https:true', 'sign-in page over https');
  check(await ask(`fetch('/api/status').then((r) => r.status)`) === 401, 'nothing is told before signing in');
  await signIn('not the password');
  await until('refusal', 5000, () => ask(`!${byId('authError')}.hidden && ${byId('authError')}.textContent.trim()`));
  check(await ask(`window.__peers.length`) === 0, 'a wrong password gets no further');

  const begun = Date.now();
  await signIn(PASSWORD);
  await owner.firstPicture();
  const took = Date.now() - begun;
  const seen = await owner.picture();
  check(seen.frames > 0, `first picture ${took} ms after the password (${seen.size})`);
  check(seen.address === '127.0.0.1' && seen.port >= firstUdpPort && seen.port < firstUdpPort + 4, `video comes from port ${seen.port}, one of the four`);
  const now = await status();
  check(now.sessions === 1 && now.logins.some((l) => l.ok) && now.logins.some((l) => !l.ok), 'the window sees one connection and both sign-ins');

  await guestVisit({ cdp, call, owner, ownerPort: seen.port, firstUdpPort });

  // --- Turning it off ends the picture ---
  const off = await call('/api/internet', { enabled: false });
  check(off.status === 200 && (await off.json()).sessions === 0, 'turned off, no connection left');
  await until('disconnect', 15000, () => ask(`window.__peers.at(-1).connectionState !== 'connected'`));
  check(await ask(`fetch('/').then(() => true, () => false)`) === false, 'the address no longer answers');
  host.stdin.write('stop\n');
  await new Promise((r) => { host.once('exit', r); setTimeout(r, 8000); });
}

const begun = Date.now();
let failed = false;
try { await run(); } catch (e) { failed = true; console.error(`FAIL ${e.message}`); }
for (const c of children) if (c.exitCode === null) c.kill();
await sleep(500);
try { rmSync(temp, { recursive: true, force: true, maxRetries: 10, retryDelay: 200 }); } catch { /* The browser may still hold a file */ }
console.log(`${failed ? 'failed' : 'passed'} ${control ? 'with' : 'without'} control in ${((Date.now() - begun) / 1000).toFixed(1)} s`);
process.exit(failed ? 1 : 0);
