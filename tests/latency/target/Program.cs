// 지연 측정용 시험 창과 UDP 중계기.
//   target window <x> <y> [static|motion]  시험 창. 주 모니터를 단색으로 덮고(다른 앱의 움직임을 가린다)
//                                          F20을 받으면 색 막대로 된 번호를 하나 올려 그린다.
//   target relay <한쪽 지연 ms> [흔들림 ms] [손실 %] [쓸기 ms]             127.0.0.1에만 묶는 UDP 중계기. 왕복 지연을 흉내 낸다.
// 화면 내용이나 입력 값은 저장하지 않는다. 시각만 표준 출력으로 보낸다.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Threading;

static unsafe class Program
{
    static readonly object OutLock = new();
    static readonly StreamWriter Out = new(Console.OpenStandardOutput()) { AutoFlush = true, NewLine = "\n" };
    static void Say(string s) { lock (OutLock) Out.WriteLine(s); }

    static int Main(string[] args)
    {
        if (args.Length >= 3 && args[0] == "window")
            return TargetWindow.Run(int.Parse(args[1]), int.Parse(args[2]), args.Length > 3 && args[3] == "motion", Say);
        if (args.Length is >= 2 and <= 5 && args[0] == "relay")
        {
            double Arg(int i) => args.Length > i ? double.Parse(args[i], System.Globalization.CultureInfo.InvariantCulture) : 0;
            return Relay.Run(Arg(1), Arg(2), Arg(3), Arg(4), Say);
        }
        if (args.Length == 2 && args[0] == "dda") return Dda.Run(args[1], Say);
        Console.Error.WriteLine("usage: target window <x> <y> [static|motion] | target relay <one-way ms> [jitter ms] [loss %] [sweep ms]");
        return 2;
    }
}

static unsafe class TargetWindow
{
    const int BlockW = 40, BlockH = 64, Blocks = 10;            // 흰, 검, 번호 7비트, 짝수 맞춤 1비트
    const int MotionW = 960, MotionH = 540;
    const int VK_F20 = 0x83;
    delegate nint WndProc(nint h, uint m, nint w, nint l);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct WNDCLASSW { public uint style; public nint proc; public int a, b; public nint inst, icon, cursor, bg; public string menu, name; }
    [StructLayout(LayoutKind.Sequential)] struct POINT { public int x, y; }
    [StructLayout(LayoutKind.Sequential)] struct MSG { public nint h; public uint m; public nint w, l; public uint time; public POINT pt; }
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int l, t, r, b; }
    [StructLayout(LayoutKind.Sequential)] struct LASTINPUTINFO { public uint cb, time; }
    [StructLayout(LayoutKind.Sequential)] struct PAINTSTRUCT { public nint dc; public int erase; public RECT rc; public int a, b; public fixed byte r[32]; }
    [StructLayout(LayoutKind.Sequential)] struct BITMAPINFOHEADER { public uint size; public int w, h; public ushort planes, bits; public uint comp, img; public int xp, yp; public uint used, imp; }

    [DllImport("user32", CharSet = CharSet.Unicode)] static extern ushort RegisterClassW(ref WNDCLASSW c);
    [DllImport("user32", CharSet = CharSet.Unicode)] static extern nint CreateWindowExW(uint ex, string cls, string title, uint style, int x, int y, int w, int h, nint p, nint m, nint i, nint l);
    [DllImport("user32")] static extern nint DefWindowProcW(nint h, uint m, nint w, nint l);
    [DllImport("user32")] static extern int GetMessageW(out MSG m, nint h, uint a, uint b);
    [DllImport("user32")] static extern nint DispatchMessageW(ref MSG m);
    [DllImport("user32")] static extern bool PostMessageW(nint h, uint m, nint w, nint l);
    [DllImport("user32")] static extern bool ShowWindow(nint h, int c);
    [DllImport("user32")] static extern bool SetForegroundWindow(nint h);
    [DllImport("user32")] static extern nint GetForegroundWindow();
    [DllImport("user32")] static extern bool IsWindow(nint h);
    [DllImport("user32")] static extern uint GetWindowThreadProcessId(nint h, out uint pid);
    [DllImport("user32")] static extern bool AttachThreadInput(uint a, uint b, bool on);
    [DllImport("user32")] static extern bool GetLastInputInfo(ref LASTINPUTINFO l);
    [DllImport("user32")] static extern bool GetCursorPos(out POINT p);
    [DllImport("user32")] static extern nint GetDC(nint h);
    [DllImport("user32")] static extern int ReleaseDC(nint h, nint dc);
    [DllImport("user32")] static extern nint BeginPaint(nint h, out PAINTSTRUCT p);
    [DllImport("user32")] static extern bool EndPaint(nint h, ref PAINTSTRUCT p);
    [DllImport("user32")] static extern bool SetProcessDpiAwarenessContext(nint c);
    [DllImport("user32")] static extern void PostQuitMessage(int c);
    [DllImport("gdi32")] static extern bool PatBlt(nint dc, int x, int y, int w, int h, uint rop);
    [DllImport("gdi32")] static extern int SetDIBitsToDevice(nint dc, int x, int y, uint w, uint h, int sx, int sy, uint start, uint lines, void* bits, ref BITMAPINFOHEADER bi, uint use);
    [DllImport("gdi32")] static extern bool GdiFlush();
    [DllImport("gdi32")] static extern nint GetStockObject(int i);
    [DllImport("user32")] static extern int FillRect(nint dc, ref RECT r, nint brush);
    [DllImport("user32")] static extern int GetSystemMetrics(int i);
    [DllImport("kernel32")] static extern uint GetCurrentThreadId();
    [DllImport("dwmapi")] static extern int DwmFlush();

    static nint hwnd, previous;
    static int counter, ox, oy, screenW, screenH;
    static bool motion;
    static uint* pixels;
    static int phase;
    static volatile bool guarding;
    static uint ownInputTick;
    static WndProc keep;
    static Action<string> say;

    static void PaintBlocks(nint dc)
    {
        int parity = 0;
        for (int i = 0; i < Blocks; i++)
        {
            bool on;
            if (i == 0) on = true;
            else if (i == 1) on = false;
            else if (i < 9) { on = ((counter >> (i - 2)) & 1) != 0; if (on) parity ^= 1; }
            else on = parity != 0;
            PatBlt(dc, ox + i * BlockW, oy, BlockW, BlockH, on ? 0x00FF0062u : 0x00000042u);
        }
    }

    static void PaintMotion(nint dc)
    {
        // 글자처럼 가는 선이 섞인 무늬를 옆으로 민다. 움직임 부호화에 일감을 준다.
        phase += 7;
        for (int y = 0; y < MotionH; y++)
        {
            uint* row = pixels + y * MotionW;
            for (int x = 0; x < MotionW; x++)
            {
                int u = x + phase;
                uint v = (uint)(((u * 2654435761u) ^ (uint)((y >> 3) * 40503)) >> 24);
                uint g = ((u >> 2) & 3) == 0 && ((y >> 1) & 7) < 5 ? v : 235u;
                row[x] = g | (g << 8) | (g << 16);
            }
        }
        var bi = new BITMAPINFOHEADER { size = 40, w = MotionW, h = -MotionH, planes = 1, bits = 32 };
        SetDIBitsToDevice(dc, ox, oy + BlockH + 40, MotionW, MotionH, 0, 0, 0, MotionH, pixels, ref bi, 0);
    }

    static nint Proc(nint h, uint m, nint w, nint l)
    {
        switch (m)
        {
            case 0x100: // WM_KEYDOWN
                if ((int)w == VK_F20)
                {
                    long t0 = Stopwatch.GetTimestamp();
                    counter = (counter + 1) & 127;
                    nint dc = GetDC(h);
                    PaintBlocks(dc);
                    GdiFlush();
                    ReleaseDC(h, dc);
                    long t1 = Stopwatch.GetTimestamp();
                    say($"K {counter} {t0} {t1}");
                    return 0;
                }
                say("U key");  // 시험 키가 아닌 키가 들어왔다: 사용자가 돌아온 것으로 본다.
                return 0;
            case 0x101: return 0;
            case 0x201: case 0x204: case 0x20A: say("U mouse"); return 0;
            case 0x00F:
                BeginPaint(h, out var ps);
                { var all = new RECT { r = screenW, b = screenH }; FillRect(ps.dc, ref all, GetStockObject(3)); }
                PaintBlocks(ps.dc);
                if (motion) PaintMotion(ps.dc);
                EndPaint(h, ref ps);
                return 0;
            case 0x014: return 1;
            case 0x401: // 앞으로 가져오기
            {
                previous = GetForegroundWindow();
                uint fg = GetWindowThreadProcessId(previous, out _), me = GetCurrentThreadId();
                bool att = fg != 0 && fg != me && AttachThreadInput(me, fg, true);
                ShowWindow(h, 5);
                SetForegroundWindow(h);
                if (att) AttachThreadInput(me, fg, false);
                Thread.Sleep(30);
                say(GetForegroundWindow() == h ? "FOCUS ok" : "FOCUS fail");
                return 0;
            }
            case 0x402: // 앞 창 돌려주기
                guarding = false;
                if (previous != 0 && IsWindow(previous) && GetForegroundWindow() == h) SetForegroundWindow(previous);
                ShowWindow(h, 0);
                say("RESTORED");
                return 0;
            case 0x403:
                if (motion && guarding) { nint dc = GetDC(h); PaintMotion(dc); GdiFlush(); ReleaseDC(h, dc); }
                return 0;
            case 0x002: PostQuitMessage(0); return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }

    static uint LastInput() { var l = new LASTINPUTINFO { cb = 8 }; GetLastInputInfo(ref l); return l.time; }

    public static int Run(int x, int y, bool withMotion, Action<string> sayFn)
    {
        say = sayFn;
        motion = withMotion;
        pixels = (uint*)NativeMemory.AllocZeroed(MotionW * MotionH, 4);
        SetProcessDpiAwarenessContext(-4);
        keep = Proc;
        var cls = new WNDCLASSW { proc = Marshal.GetFunctionPointerForDelegate(keep), name = "OptiLatencyTarget" };
        RegisterClassW(ref cls);
        ox = x; oy = y; screenW = GetSystemMetrics(0); screenH = GetSystemMetrics(1);
        hwnd = CreateWindowExW(0x00000008 | 0x00000080, "OptiLatencyTarget", "OptiRemote latency test", 0x80000000, 0, 0, screenW, screenH, 0, 0, 0, 0);
        if (hwnd == 0) return 1;
        say($"READY {Stopwatch.Frequency} {BlockW} {BlockH} {Blocks}");

        // 시험 키를 넣기 직전마다 앞 창을 확인하고, 사용자가 돌아오면 바로 알린다.
        var guard = new Thread(() =>
        {
            GetCursorPos(out var p0);
            bool was = false;
            while (true)
            {
                Thread.Sleep(5);
                if (!guarding) { was = false; continue; }
                GetCursorPos(out var p);
                if (!was) { p0 = p; was = true; }
                if (GetForegroundWindow() != hwnd) { guarding = false; say("U foreground"); continue; }
                if (p.x != p0.x || p.y != p0.y) { guarding = false; say("U cursor"); continue; }
                uint last = LastInput();
                if ((int)(last - ownInputTick) > 200) { guarding = false; say("U input"); }
            }
        }) { IsBackground = true, Priority = ThreadPriority.AboveNormal };
        guard.Start();
        if (motion)
            new Thread(() => { while (true) { if (!guarding) { Thread.Sleep(5); continue; } DwmFlush(); PostMessageW(hwnd, 0x403, 0, 0); } }) { IsBackground = true }.Start();

        new Thread(() =>
        {
            string line;
            while ((line = Console.In.ReadLine()) != null)
            {
                if (line == "idle") say($"IDLE {unchecked((uint)Environment.TickCount - LastInput())}");
                else if (line == "focus") PostMessageW(hwnd, 0x401, 0, 0);
                else if (line == "guard") { ownInputTick = LastInput(); guarding = true; say("GUARD"); }
                else if (line == "arm")
                {
                    // 곧 시험 키가 들어온다. 앞 창이 시험 창일 때만 허락한다.
                    bool ok = guarding && GetForegroundWindow() == hwnd;
                    if (ok) ownInputTick = unchecked((uint)Environment.TickCount);
                    say(ok ? "ARM ok" : "ARM no");
                }
                else if (line == "restore") PostMessageW(hwnd, 0x402, 0, 0);
                else if (line == "clock") say($"CLOCK {Stopwatch.GetTimestamp()}");
                else if (line == "quit") break;
            }
            Environment.Exit(0);
        }) { IsBackground = true }.Start();

        while (GetMessageW(out var m, 0, 0, 0) > 0) DispatchMessageW(ref m);
        return 0;
    }
}

static class Relay
{
    [DllImport("winmm")] static extern uint timeBeginPeriod(uint ms);

    // 브라우저 쪽 소켓과 호스트 쪽 소켓 사이에서 패킷을 늦춰 넘긴다. 순서와 내용은 바꾸지 않는다.
    // 흔들림은 5 ms마다 새로 뽑는 추가 지연(평균이 jitterMs인 지수 분포, 최대 6배)이고, 손실은 호스트에서 브라우저로 가는 쪽에만 넣는다.
    // 쓸기는 호스트에서 브라우저로 가는 지연을 8초 주기로 0과 sweepMs 사이에서 천천히 오르내린다. 모니터 한 주기만큼 주면
    // 호스트와 접속기가 같은 모니터 주기에 묶이는 것을 풀어, 서로 다른 PC처럼 도착 시점이 주기 전체에 고르게 퍼진다.
    // 씨앗을 고정해 같은 조건을 다시 만들 수 있다.
    public static int Run(double oneWayMs, double jitterMs, double lossPct, double sweepMs, Action<string> say)
    {
        using var front = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
        using var back = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
        foreach (var s in new[] { front, back })
        {
            s.IOControl(unchecked((int)0x9800000C), new byte[4], null);
            s.ReceiveBufferSize = s.SendBufferSize = 4 << 20;
            s.Bind(new IPEndPoint(IPAddress.Loopback, 0));
        }
        timeBeginPeriod(1);
        SocketAddress viewer = null, host = null;
        long delay = (long)(oneWayMs * Stopwatch.Frequency / 1000.0);
        say($"RELAY {((IPEndPoint)front.LocalEndPoint).Port}");

        void Pump(Socket from, Socket to, bool fromViewer)
        {
            var q = new Queue<(long due, byte[] data, int len)>();
            var gate = new object();
            var rng = new Random(fromViewer ? 1 : 2);
            long nextDraw = 0, extra = 0;
            var rx = new Thread(() =>
            {
                while (true)
                {
                    var buf = new byte[2048];
                    var addr = new SocketAddress(AddressFamily.InterNetwork);
                    int n;
                    try { n = from.ReceiveFrom(buf, SocketFlags.None, addr); } catch (SocketException) { continue; } catch (ObjectDisposedException) { return; }
                    if (fromViewer) viewer = addr;
                    long now = Stopwatch.GetTimestamp();
                    if (jitterMs > 0 && now >= nextDraw)
                    {
                        extra = (long)(Math.Min(6, -Math.Log(1 - rng.NextDouble())) * jitterMs * Stopwatch.Frequency / 1000.0);
                        nextDraw = now + Stopwatch.Frequency / 200;
                    }
                    if (!fromViewer && lossPct > 0 && rng.NextDouble() * 100 < lossPct) continue;
                    lock (gate) { long sweep = 0;
                        if (!fromViewer && sweepMs > 0)
                        {
                            double phase = now / (double)Stopwatch.Frequency % 8 / 4;
                            sweep = (long)((phase < 1 ? phase : 2 - phase) * sweepMs * Stopwatch.Frequency / 1000.0);
                        }
                        q.Enqueue((now + delay + extra + sweep, buf, n)); Monitor.Pulse(gate); }
                }
            }) { IsBackground = true, Priority = ThreadPriority.Highest };
            var tx = new Thread(() =>
            {
                while (true)
                {
                    (long due, byte[] data, int len) item;
                    lock (gate) { while (q.Count == 0) Monitor.Wait(gate); item = q.Dequeue(); }
                    while (true)
                    {
                        long left = item.due - Stopwatch.GetTimestamp();
                        if (left <= 0) break;
                        if (left * 1000 / Stopwatch.Frequency > 3) Thread.Sleep(1); else Thread.SpinWait(20);
                    }
                    var dst = fromViewer ? host : viewer;
                    if (dst != null) try { to.SendTo(item.data.AsSpan(0, item.len), SocketFlags.None, dst); } catch (SocketException) { }
                }
            }) { IsBackground = true, Priority = ThreadPriority.Highest };
            rx.Start(); tx.Start();
        }
        Pump(front, back, true);
        Pump(back, front, false);
        string line;
        while ((line = Console.In.ReadLine()) != null)
        {
            if (line.StartsWith("host "))
            {
                host = new IPEndPoint(IPAddress.Loopback, int.Parse(line[5..])).Serialize();
                say("HOST ok");
            }
            else if (line == "quit") break;
        }
        return 0;
    }
}
