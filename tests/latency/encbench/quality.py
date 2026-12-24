# encbench로 같은 원본을 여러 설정으로 인코딩하고 ffmpeg로 PSNR/SSIM(밝기)을 비교한다.
# 사용: py quality.py <encbench.exe> <작업 폴더> [이름=값 ...]
#   codecs=hevc,h264  patterns=scroll,page,photo,settle  bitrates=13271040  frames=120  size=2560x1440  hdr=0|1
#   configs="mf;nv preset=1 pass=0;nv preset=1 pass=1"  (빈칸 뒤는 encbench 인자 그대로)
# 결과는 표로 찍고 <작업 폴더>/quality.csv에 덧붙인다. 원본(NV12)은 무늬마다 한 번만 만들고 끝나면 지운다.
import os, subprocess, sys

exe, work = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
opt = dict(a.split('=', 1) for a in sys.argv[3:])
codecs = opt.get('codecs', 'hevc').split(',')
patterns = opt.get('patterns', 'scroll,page,photo,settle').split(',')
bitrates = opt.get('bitrates', '13271040').split(',')
hdr = opt.get('hdr', '0')
frames, size, fps = opt.get('frames', '120'), opt.get('size', '2560x1440'), opt.get('fps', '60')
configs = [c.strip() for c in opt.get('configs', 'mf;nv preset=1;nv preset=2;nv preset=3;nv preset=4').split(';')]
os.makedirs(work, exist_ok=True)

def run(*args):
    r = subprocess.run([exe, *args], capture_output=True, encoding='utf-8')
    if r.returncode: sys.exit('encbench ' + ' '.join(args) + '\n' + r.stdout + r.stderr)
    return r.stdout.strip()

def column(path, key):
    with open(path, encoding='utf-8') as f:
        return [float(next(t for t in line.split() if t.startswith(key))[len(key):].replace('inf', '99')) for line in f]

def measure(stream, ref):
    # 스트림을 바로 필터에 넣으면 색 정보 태그가 있는 쪽(MF)에 맞춰 ffmpeg가 원본의 색을 변환해 버린다(PSNR이 27 dB로 잘못 나왔다).
    # 그래서 먼저 변환 없이 디코딩하고, 태그가 없는 날것끼리 비교한다.
    raw = ['-f', 'rawvideo', '-s', size, '-r', fps]
    graph = '[0:v]split[a][b];[1:v]split[c][d];[a][c]psnr=stats_file=psnr.log[x];[b][d]ssim=stats_file=ssim.log[y]'
    decode = subprocess.Popen(['ffmpeg', '-v', 'error', '-i', stream, '-fps_mode', 'passthrough', '-f', 'rawvideo', '-'], cwd=work, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    r = subprocess.run(['ffmpeg', '-v', 'verbose', *raw, '-pix_fmt', 'yuv420p10le' if hdr == '1' else 'yuv420p', '-i', '-', *raw, '-pix_fmt', 'p010le' if hdr == '1' else 'nv12', '-i', ref,
                        '-lavfi', graph, '-map', '[x]', '-f', 'null', '-', '-map', '[y]', '-f', 'null', '-'], cwd=work, stdin=decode.stdout, capture_output=True, encoding='utf-8', errors='replace')
    broken = decode.stderr.read().decode('utf-8', 'replace')
    if r.returncode or decode.wait(): sys.exit(r.stderr[-2000:])
    if broken: sys.exit('깨진 스트림: ' + broken[:500])
    for line in r.stderr.splitlines():  # nv12를 yuv420p로 푸는 것 말고 다른 변환이 끼면 멈춘다
        if 'auto_scale' in line and '->' in line and (line.count('csp:unknown') != 2 or line.count('range:unknown') != 2): sys.exit('색 변환이 끼었음: ' + line)
    return column(os.path.join(work, 'psnr.log'), 'psnr_y:'), column(os.path.join(work, 'ssim.log'), 'Y:')

sys.stdout.reconfigure(encoding='utf-8')
mean = lambda v: sum(v) / len(v)
log = open(os.path.join(work, 'quality.csv'), 'a', encoding='utf-8')
print('| 무늬 | 코덱 | Mbps | 설정 | PSNR 평균 | PSNR 하위 5% | SSIM 평균 | SSIM 하위 5% | 프레임 평균 바이트 | 최대 바이트 |')
print('|---|---|---|---|---|---|---|---|---|---|')
for pattern in patterns:
    ref = os.path.join(work, 'ref.nv12')
    run('enc=none', 'pattern=' + pattern, 'frames=' + frames, 'size=' + size, 'fps=' + fps, 'hdr=' + hdr, 'ref=' + ref)
    for codec in codecs:
        for bitrate in bitrates:
            for config in configs:
                name, *extra = config.split()
                stream = os.path.join(work, 'stream.' + ('h265' if codec == 'hevc' else 'h264'))
                line = run('enc=' + name, 'codec=' + codec, 'pattern=' + pattern, 'frames=' + frames, 'size=' + size, 'fps=' + fps, 'bitrate=' + bitrate, 'hdr=' + hdr, 'out=' + stream, 'sizes=1', *extra)
                sizes = [int(v) for v in line.splitlines()[-1].split()]
                p, s = measure('stream.' + stream.rsplit('.', 1)[1], 'ref.nv12')
                if len(p) != int(frames): sys.exit(f'프레임 수가 다름: {len(p)} != {frames}')
                rows = [(pattern, p[1:], s[1:], sizes[1:])]
                if pattern == 'settle':  # 바뀐 직후의 프레임과 멈춘 뒤 마지막 프레임을 따로 본다. 바이트는 바뀐 프레임과 멈춘 프레임을 나눈다
                    rows = [('settle 직후', p[10::10], s[10::10], sizes[10::10]), ('settle 끝', p[19::10], s[19::10], [v for i, v in enumerate(sizes) if i > 10 and i % 10])]
                for label, pp, ss, bb in rows:
                    low = max(0, len(pp) // 20 - 1)
                    cells = [label, codec, f'{int(bitrate) / 1e6:.1f}', config, f'{mean(pp):.2f}', f'{sorted(pp)[low]:.2f}', f'{mean(ss):.5f}', f'{sorted(ss)[low]:.5f}', f'{mean(bb):.0f}', str(max(bb))]
                    print('| ' + ' | '.join(cells) + ' |', flush=True)
                    log.write(','.join(cells) + '\n'); log.flush()
    os.remove(ref)
