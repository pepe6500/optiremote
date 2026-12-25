// Signs in over internet access in a real browser and waits for the first picture.
// The host is tailremote-http-test.exe with its pretend Let's Encrypt and DuckDNS. Only this browser is told where
// the made-up name leads and to accept the made-up certificate. No picture is saved and no input is sent.
//   node internet_first_frame.mjs --host=<tailremote-http-test.exe> --web=<web> [--chrome=<chrome.exe>]
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createServer } from 'node:net';
import { createInterface } from 'node:readline';
import os from 'node:os';
import path from 'node:path';

const opt = Object.fromEntries(process.argv.slice(2).map((a) => a.replace(/^--/, '').split(/=(.*)/s).slice(0, 2)));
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
  const answer = await fetch(`${local}/api/internet`, { method: 'POST', headers, body: JSON.stringify({
    enabled: true, provider: 'duckdns', domain: NAME, token: 'good-token', insidePort, firstUdpPort, acceptTerms: true, password: PASSWORD }) });
  check(answer.status === 200, 'internet access is accepted');
  const status = () => fetch(`${local}/api/internet`, { headers }).then((r) => r.json());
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
  const page = (await cdp.send('Target.getTargets')).targetInfos.find((t) => t.type === 'page');
  const { sessionId } = await cdp.send('Target.attachToTarget', { targetId: page.targetId, flatten: true });
  const send = (method, params) => cdp.send(method, params, sessionId);
  const ask = async (expression) => {
    const r = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
    if (r.exceptionDetails) throw new Error(r.exceptionDetails.exception?.description ?? r.exceptionDetails.text);
    return r.result.value;
  };
  await send('Page.enable');
  await send('Page.addScriptToEvaluateOnNewDocument', { source: `
    window.__peers = [];
    const Peer = RTCPeerConnection;
    window.RTCPeerConnection = class extends Peer { constructor(...a) { super(...a); window.__peers.push(this); } };
    const none = { readText: async () => '', writeText: async () => {}, read: async () => [], write: async () => {} };
    Object.defineProperty(navigator, 'clipboard', { value: none });` });
  await send('Page.navigate', { url: `https://${NAME}/` });
  const form = (id) => `document.getElementById('${id}')`;
  const signIn = (password) => ask(`${form('authToken')}.value = ${JSON.stringify(password)}; ${form('authForm')}.requestSubmit()`);
  await until('sign-in page', 10000, () => ask(`!!${form('authForm')} && !${form('authForm')}.hidden`));
  check(await ask(`location.protocol + isSecureContext`) === 'https:true', 'sign-in page over https');
  check(await ask(`fetch('/api/status').then((r) => r.status)`) === 401, 'nothing is told before signing in');
  await signIn('not the password');
  await until('refusal', 5000, () => ask(`!${form('authError')}.hidden && ${form('authError')}.textContent.trim()`));
  check(await ask(`window.__peers.length`) === 0, 'a wrong password gets no further');

  const begun = Date.now();
  await signIn(PASSWORD);
  await until('first picture', 15000, () => ask(`${form('screen')}.videoWidth > 0`));
  const took = Date.now() - begun;
  const seen = await until('decoded frames', 5000, () => ask(`(async () => {
    const all = [...(await window.__peers.at(-1).getStats()).values()];
    const video = all.find((s) => s.type === 'inbound-rtp' && s.kind === 'video');
    const pair = all.find((s) => s.type === 'candidate-pair' && s.nominated && s.state === 'succeeded');
    const remote = pair && all.find((s) => s.id === pair.remoteCandidateId);
    return video?.framesDecoded > 0 && remote && { frames: video.framesDecoded, address: remote.address, port: remote.port,
      size: ${form('screen')}.videoWidth + 'x' + ${form('screen')}.videoHeight };
  })()`));
  check(seen.frames > 0, `first picture ${took} ms after the password (${seen.size})`);
  check(seen.address === '127.0.0.1' && seen.port >= firstUdpPort && seen.port < firstUdpPort + 4, `video comes from port ${seen.port}, one of the four`);
  const now = await status();
  check(now.sessions === 1 && now.logins.some((l) => l.ok) && now.logins.some((l) => !l.ok), 'the window sees one connection and both sign-ins');

  // --- Turning it off ends the picture ---
  const off = await fetch(`${local}/api/internet`, { method: 'POST', headers, body: '{"enabled":false}' });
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
console.log(`${failed ? 'failed' : 'passed'} in ${((Date.now() - begun) / 1000).toFixed(1)} s`);
process.exit(failed ? 1 : 0);
