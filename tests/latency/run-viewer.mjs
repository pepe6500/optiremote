// 윈도우 전용 접속 프로그램의 지연을 잰다. 크롬 대신 viewerbench를 쓰는 것 말고는 run.mjs와 같다. 사용법은 README.md.
import { spawn } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, statSync, writeFileSync } from 'node:fs';
import { createInterface } from 'node:readline';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const here = path.dirname(fileURLToPath(import.meta.url));
const opt = Object.fromEntries(process.argv.slice(2).map((a) => a.replace(/^--/, '').split(/=(.*)/s).slice(0, 2)));
const need = (k) => { if (!opt[k]) throw new Error(`--${k}= 가 필요하다`); return path.resolve(opt[k]); };
const hostExe = need('host'), webDir = need('web'), outFile = need('out'), benchExe = need('viewer');
const codec = opt.codec === 'h264' ? 'h264' : 'h265';
const mode = opt.mode ?? 'motion';
const rounds = Number(opt.rounds ?? 2);
const roundMs = Math.min(18000, Number(opt.seconds ?? 16) * 1000);
const minIdleMs = Math.max(45000, Number(opt.idle ?? 45) * 1000);
const maxCpu = Number(opt.maxcpu ?? 40);
const maxWaitMs = Number(opt.maxwait ?? 900) * 1000;
const [vx, vy, vw, vh] = (opt.at ?? '1100,300,1440,810').split(',');
const lockFile = opt.lock;
const relayMs = Number(opt.relay ?? 0), jitterMs = Number(opt.jitter ?? 0), lossPct = Number(opt.loss ?? 0), sweepMs = Number(opt.sweep ?? 0);
if (!relayMs && (jitterMs || lossPct || sweepMs)) throw new Error('--jitter, --loss, --sweep은 --relay와 함께 쓴다');
const X = 40, Y = 40;

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const log = (...a) => console.error(...a);
const children = [];
mkdirSync(path.dirname(outFile), { recursive: true });
const temp = mkdtempSync(path.join(os.tmpdir(), 'opti-view-'));

function start(exe, args, env) {
  const child = spawn(exe, args, { stdio: ['pipe', 'pipe', 'ignore'], env: { ...process.env, ...env }, windowsHide: true });
  children.push(child);
  child.stdin.on('error', () => {});
  child.lines = [];
  const waiters = new Set();
  const look = () => { for (const w of [...waiters]) w(); };
  createInterface({ input: child.stdout }).on('line', (l) => { child.lines.push(l.trim()); child.onLine?.(l.trim()); look(); });
  child.on('exit', () => { child.gone = true; look(); });
  child.on('error', () => { child.gone = true; look(); });
  child.expect = (prefix, ms = 8000) => new Promise((resolve, reject) => {
    const timer = setTimeout(() => finish(reject, new Error(`응답 없음: ${prefix}`)), ms);
    const finish = (f, v) => { clearTimeout(timer); waiters.delete(check); f(v); };
    const check = () => {
      const i = child.lines.findIndex((l) => l.startsWith(prefix) || l.startsWith('ERROR'));
      if (i >= 0) { const l = child.lines.splice(i, 1)[0]; finish(l.startsWith('ERROR') ? reject : resolve, l.startsWith('ERROR') ? new Error(l) : l); }
      else if (child.gone) finish(reject, new Error(`끝난 프로그램을 기다림: ${prefix}`));
    };
    waiters.add(check); check();
  });
  child.say = (s) => { if (!child.gone) child.stdin.write(s + '\n'); };
  return child;
}

const cpuSample = () => os.cpus().reduce((a, c) => ({ idle: a.idle + c.times.idle, total: a.total + Object.values(c.times).reduce((x, y) => x + y, 0) }), { idle: 0, total: 0 });
const cpuPct = (a, b) => Math.round((1 - (b.idle - a.idle) / (b.total - a.total)) * 1000) / 10;
const freePort = () => new Promise((res, rej) => { const s = net.createServer(); s.on('error', rej).listen(0, '127.0.0.1', () => { const { port } = s.address(); s.close(() => res(port)); }); });
const locked = () => lockFile && existsSync(lockFile) && Date.now() - statSync(lockFile).mtimeMs < 15 * 60000;
let holding = false;
const lock = () => { if (lockFile) { writeFileSync(lockFile, 'viewer-e2e'); holding = true; } };
const unlock = () => { if (holding) rmSync(lockFile, { force: true }); holding = false; };

async function main() {
  const target = start(path.join(here, 'out', 'target', 'target.exe'), ['window', String(X), String(Y), mode]);
  const [, freq, blockW, , blocks] = (await target.expect('READY')).split(' ').map(Number);
  const us = (t) => t / freq * 1e6;
  const keys = [];
  let userBack = null;
  target.onLine = (l) => {
    if (l.startsWith('K ')) { const [, n, t0, t1] = l.split(' ').map(Number); keys.push({ n, msg: us(t0), painted: us(t1) }); }
    else if (l.startsWith('U ')) userBack = l;
  };
  const waitIdle = async () => {
    for (const t0 = Date.now(); ;) {
      target.say('idle');
      const idle = Number((await target.expect('IDLE')).split(' ')[1]);
      if (idle >= minIdleMs && !locked()) {
        const c = cpuSample(); await sleep(2000);
        if (cpuPct(c, cpuSample()) <= maxCpu && !locked()) return idle;
      }
      if (Date.now() - t0 > maxWaitMs) throw new Error('소유자가 PC를 쓰고 있거나 CPU가 바빠서 재지 못했다');
      await sleep(Math.min(5000, Math.max(500, minIdleMs - idle + 200)));
    }
  };

  const transfer = path.join(temp, 'transfer'), keyPath = path.join(temp, 'local.key');
  mkdirSync(transfer);
  await waitIdle(); // 호스트가 처음 뜰 때 하는 코덱 확인도 남의 측정과 겹치지 않게 한다.
  const host = start(hostExe, [webDir, transfer, keyPath], { OPTI_LAT_TRACE: outFile.replace(/\.json$/, '') + '.trace.bin' });
  const origin = `http://127.0.0.1:${Number(await host.expect(''))}`;
  const localHeader = { 'X-TailRemote-Local': readFileSync(keyPath, 'utf8').trim() };
  // LAN 모드 서버를 켜고 6자리 코드를 받는다. 시험용 호스트는 이것도 127.0.0.1에만 열고 설정에 남기지 않는다.
  const directPort = await freePort();
  const direct = await fetch(origin + '/api/direct', { method: 'POST', headers: { ...localHeader, Origin: origin, 'Content-Type': 'application/json' }, body: JSON.stringify({ enabled: true, port: directPort }) });
  if (!direct.ok) throw new Error('LAN 모드를 켜지 못했다: ' + direct.status);
  // 코드는 한 번 쓰면 바뀐다. 접속기를 새로 띄울 때마다 지금 코드를 묻는다.
  const freshCode = async () => {
    const code = (await (await fetch(origin + '/api/status', { headers: localHeader })).json()).direct?.token;
    if (!code) throw new Error('코드를 받지 못했다');
    return code;
  };

  const result = { label: opt.label ?? path.basename(outFile, '.json'), host: path.basename(path.dirname(path.dirname(path.dirname(hostExe)))), codec, mode, at: [vx, vy, vw, vh], relayOneWayMs: relayMs, jitterMs, lossPct, sweepMs, rounds: [], keys, dda: { viewer: [] } };
  const relay = relayMs > 0 ? start(path.join(here, 'out', 'target', 'target.exe'), ['relay', relayMs, jitterMs, lossPct, sweepMs].map(String)) : null;
  const relayPort = relay ? (await relay.expect('RELAY')).split(' ')[1] : null;
  // 보는 모니터의 실제 합성 시각. 접속기 창이 그 모니터의 왼쪽 위부터 시작해야 한다.
  const dda = opt.dda ? start(path.join(here, 'out', 'target', 'target.exe'), ['dda', opt.dda]) : null;
  if (dda) {
    await dda.expect('DDA');
    dda.onLine = (l) => { if (l.startsWith('V ')) { const [, v, pres, got] = l.split(' ').map(Number); result.dda.viewer.push({ v, pres: pres / freq * 1000, got: got / freq * 1000 }); } };
  }
  for (let r = 0; r < rounds; r++) {
    const idle = await waitIdle();
    userBack = null;
    lock();
    const round = { idleMs: idle, presses: [], frames: [] };
    let bench;
    const gpu = [];
    try {
      const t0 = Date.now(), cpu0 = cpuSample();
      target.say('focus');
      if ((await target.expect('FOCUS')) !== 'FOCUS ok') { log('시험 창을 앞으로 가져오지 못했다'); continue; }
      target.say('guard'); await target.expect('GUARD');
      bench = start(benchExe, [`http://127.0.0.1:${directPort}`, vx, vy, vw, vh, codec, String(X), String(Y + 16), String(blockW), String(blocks), ...(relay || opt.fps ? [relayPort ?? '0'] : []), ...(opt.fps ? [opt.fps] : [])]);
      bench.onLine = (l) => { if (l.startsWith('PRESS ')) round.presses.push(Number(l.split(' ')[1])); };
      bench.say(await freshCode());
      if (relay) {
        relay.say('host ' + (await bench.expect('HOST ', 6000)).split(' ')[1]);
        await relay.expect('HOST ok');
        bench.say('go');
      }
      round.ready = await bench.expect('READY', 6000);
      if (dda) {
        const [w, h] = round.ready.split(' ')[2].split('x').map(Number), z = Math.min(vw / w, vh / h);
        dda.say(`points ${(vw - w * z) / 2 + (X + blockW / 2) * z} ${(vh - h * z) / 2 + (Y + 32) * z} ${blockW * z} ${blocks}`);
      }
      const smi = spawn('nvidia-smi', ['--query-gpu=utilization.gpu,utilization.encoder,utilization.decoder,clocks.sm', '--format=csv,noheader,nounits', '-l', '3'], { stdio: ['ignore', 'pipe', 'ignore'], windowsHide: true });
      children.push(smi);
      smi.on('error', () => {});
      smi.stdout?.on('data', (d) => { for (const l of String(d).trim().split('\n')) gpu.push(l.split(',').map(Number)); });
      for (const end = Date.now() + 3000; Date.now() < end && !userBack;) await sleep(20); // 접속 직후의 속도 조절이 자리를 잡게 둔다.
      while (Date.now() - t0 < roundMs && !userBack) {
        target.say('arm');
        if ((await target.expect('ARM')) !== 'ARM ok' || userBack) break;
        bench.say('press');
        await bench.expect('PRESS');
        await sleep(mode === 'motion' ? 180 + Math.random() * 180 : 300 + Math.random() * 450);
      }
      smi.kill();
      round.cpuPct = cpuPct(cpu0, cpuSample());
    } catch (e) { round.error = e.message; } finally {
      bench?.say('stop');
      target.say('restore'); await target.expect('RESTORED').catch(() => {});
      unlock();
    }
    if (bench) {
      await bench.expect('END', 5000).catch((e) => { round.error ??= e.message; });
      round.stats = bench.lines.find((l) => l.startsWith('STATS '))?.slice(6);
      round.above = bench.lines.find((l) => l.startsWith('ABOVE '))?.slice(6);
      round.frames = bench.lines.filter((l) => l.startsWith('FRAME ')).map((l) => l.split(' ').slice(1).map(Number));
    }
    round.gpu = gpu; round.userBack = userBack;
    result.rounds.push(round);
    log(`round ${r + 1}: ${round.ready ?? ''} press ${round.presses.length} frames ${round.frames.length} cpu ${round.cpuPct}%`, userBack ?? '', round.error ?? '');
    if (userBack || round.error) break;
  }
  host.say('quit');
  await Promise.race([new Promise((r) => host.on('exit', r)), sleep(30000)]);
  if (!result.rounds.some((r) => r.presses.length)) throw new Error('입력을 한 번도 보내지 못했다');
  writeFileSync(outFile, JSON.stringify(result));
  log('saved', outFile);
}

let exitCode = 0;
try { await main(); } catch (e) { log('실패:', e.message); exitCode = 1; }
unlock();
for (const c of children) if (c.exitCode === null) { try { c.stdin?.write('quit\n'); } catch {} }
await sleep(1500);
for (const c of children) if (c.exitCode === null) c.kill(); // 이 스크립트가 띄운 것만 끝낸다.
await sleep(500);
try { rmSync(temp, { recursive: true, force: true, maxRetries: 5, retryDelay: 300 }); } catch {}
process.exit(exitCode);
