// 데스크톱 복제(DXGI)로 모니터에 실제로 합성된 시각을 잰다. 지정한 점 몇 개의 밝기만 읽고, 그림은 저장하지 않는다.
//   target dda <장치 이름 끝부분, 예: DISPLAY1>
//   표준 입력: points <x0> <y0> <dx> <개수>   모니터 왼쪽 위를 0,0으로 한 좌표
//   표준 출력: V <번호> <LastPresentTime> <프레임을 받은 QPC> <읽기를 마친 QPC>
using System;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Threading;

static unsafe class Dda
{
    [DllImport("dxgi")] static extern int CreateDXGIFactory1(Guid* iid, void** f);
    [DllImport("d3d11")] static extern int D3D11CreateDevice(void* adapter, int type, nint sw, uint flags, int* levels, uint nLevels, uint sdk, void** dev, int* level, void** ctx);
    [DllImport("user32")] static extern bool SetProcessDpiAwarenessContext(nint c);

    [StructLayout(LayoutKind.Sequential)] struct OUTPUT_DESC { public fixed char name[32]; public int l, t, r, b; public int attached, rotation; public nint mon; }
    [StructLayout(LayoutKind.Sequential)] struct FRAME_INFO { public long lastPresent, lastMouse; public uint accumulated; public int coalesced, masked; public int px, py, pv; public uint meta, shape; }
    [StructLayout(LayoutKind.Sequential)] struct TEX2D { public uint w, h, mips, arr, fmt, sc, sq, usage, bind, cpu, misc; }
    [StructLayout(LayoutKind.Sequential)] struct BOX { public uint l, t, f, r, b, k; }
    [StructLayout(LayoutKind.Sequential)] struct MAPPED { public byte* p; public uint row, depth; }

    static void* Fn(void* o, int i) => ((void**)*(void**)o)[i];
    static uint Release(void* o) => o == null ? 0 : ((delegate* unmanaged<void*, uint>)Fn(o, 2))(o);
    static void* Query(void* o, Guid g) { void* r = null; ((delegate* unmanaged<void*, Guid*, void**, int>)Fn(o, 0))(o, &g, &r); return r; }

    static volatile int[] pts;

    public static int Run(string device, Action<string> say)
    {
        SetProcessDpiAwarenessContext(-4);
        var iidFactory = new Guid("770aae78-f26f-4dba-a829-253c83d1b387");
        void* factory = null; CreateDXGIFactory1(&iidFactory, &factory);
        void* adapter = null, output = null; OUTPUT_DESC od = default;
        for (uint a = 0; output == null; a++)
        {
            void* ad = null;
            if (((delegate* unmanaged<void*, uint, void**, int>)Fn(factory, 12))(factory, a, &ad) != 0) break;
            for (uint i = 0; ; i++)
            {
                void* o = null;
                if (((delegate* unmanaged<void*, uint, void**, int>)Fn(ad, 7))(ad, i, &o) != 0) break;
                OUTPUT_DESC d; ((delegate* unmanaged<void*, OUTPUT_DESC*, int>)Fn(o, 7))(o, &d);
                if (new string(d.name).EndsWith(device)) { adapter = ad; output = o; od = d; break; }
                Release(o);
            }
        }
        if (output == null) { say("ERR no output"); return 1; }
        void* dev = null, ctx = null;
        int hr = D3D11CreateDevice(adapter, 0, 0, 0, null, 0, 7, &dev, null, &ctx);
        if (hr < 0) { say($"ERR device {hr:x}"); return 1; }
        void* out1 = Query(output, new Guid("00cddea8-939b-4b83-a340-a685226666cc"));
        void* dup = null;
        hr = ((delegate* unmanaged<void*, void*, void**, int>)Fn(out1, 22))(out1, dev, &dup);
        if (hr < 0) { say($"ERR duplicate {hr:x}"); return 1; }
        int W = od.r - od.l, H = od.b - od.t;
        say($"DDA {W} {H} {od.rotation}");
        var td = new TEX2D { w = 32, h = 1, mips = 1, arr = 1, fmt = 87, sc = 1, usage = 3, cpu = 0x20000 };
        void* staging = null;
        ((delegate* unmanaged<void*, TEX2D*, void*, void**, int>)Fn(dev, 5))(dev, &td, null, &staging);

        new Thread(() =>
        {
            string line;
            while ((line = Console.In.ReadLine()) != null)
            {
                if (line.StartsWith("points ")) { var p = line[7..].Split(' '); pts = Array.ConvertAll(p, s => (int)Math.Round(double.Parse(s, System.Globalization.CultureInfo.InvariantCulture))); say("POINTS ok"); }
                else if (line == "quit") break;
            }
            Environment.Exit(0);
        }) { IsBackground = true }.Start();

        Thread.CurrentThread.Priority = ThreadPriority.Highest;
        int last = int.MinValue; long presents = 0;
        while (true)
        {
            FRAME_INFO fi; void* res = null;
            hr = ((delegate* unmanaged<void*, uint, FRAME_INFO*, void**, int>)Fn(dup, 8))(dup, 100, &fi, &res);
            long got = Stopwatch.GetTimestamp();
            if (hr == unchecked((int)0x887A0027)) continue;
            if (hr < 0) { say($"ERR acquire {hr:x}"); return 1; }
            var p = pts;
            if (fi.lastPresent != 0) presents++;
            if (p == null || fi.lastPresent == 0) { Release(res); ((delegate* unmanaged<void*, int>)Fn(dup, 14))(dup); continue; }
            void* tex = Query(res, new Guid("6f15aaf2-d208-4e89-9ab4-489535d34f9c"));
            for (int i = 0; i < p[3]; i++)
            {
                int x = p[0] + p[2] * i, y = p[1];
                (int tx, int ty) = od.rotation switch { 2 => (y, W - 1 - x), 3 => (W - 1 - x, H - 1 - y), 4 => (H - 1 - y, x), _ => (x, y) };
                var box = new BOX { l = (uint)tx, t = (uint)ty, f = 0, r = (uint)tx + 1, b = (uint)ty + 1, k = 1 };
                ((delegate* unmanaged<void*, void*, uint, uint, uint, uint, void*, uint, BOX*, void>)Fn(ctx, 46))(ctx, staging, 0, (uint)i, 0, 0, tex, 0, &box);
            }
            Release(tex); Release(res);
            ((delegate* unmanaged<void*, int>)Fn(dup, 14))(dup);
            MAPPED m;
            if (((delegate* unmanaged<void*, void*, uint, int, uint, MAPPED*, int>)Fn(ctx, 14))(ctx, staging, 0, 1, 0, &m) < 0) continue;
            int v = 0, parity = 0; bool sync = m.p[1] > 127 && m.p[5] < 128;
            for (int i = 0; i < 7; i++) if (m.p[(i + 2) * 4 + 1] > 127) { v |= 1 << i; parity ^= 1; }
            if (!sync || parity != (m.p[9 * 4 + 1] > 127 ? 1 : 0)) v = -1;
            ((delegate* unmanaged<void*, void*, uint, void>)Fn(ctx, 15))(ctx, staging, 0);
            long done = Stopwatch.GetTimestamp();
            if (v != last) { last = v; say($"V {v} {fi.lastPresent} {got} {done} {presents}"); }
        }
    }
}
