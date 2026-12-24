// encbench 전용: GPU 클럭과 전력 기록(NVML), 제품과 비슷한 GPU 작업, 클럭을 유지하는 방법들.
// 설정을 저장하거나 관리자 권한을 쓰는 방법은 넣지 않는다.
#pragma once
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

// NVML은 드라이버가 System32에 설치한다. 읽기 함수만 쓴다.
struct GpuMeter {
    struct Sample { unsigned gr, mem, video, pstate, enc; };
    using Dev = void*;
    int (*init)() = nullptr, (*byIndex)(unsigned, Dev*) = nullptr, (*clock)(Dev, int, unsigned*) = nullptr, (*state)(Dev, unsigned*) = nullptr,
        (*encUse)(Dev, unsigned*, unsigned*) = nullptr, (*energy)(Dev, unsigned long long*) = nullptr;
    Dev dev = nullptr;
    std::vector<Sample> samples; std::atomic<bool> run{false}; std::thread worker; unsigned long long e0 = 0; ULONGLONG t0 = 0;
    bool open() {
        HMODULE m = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return false;
        auto get = [&](auto& f, const char* n) { f = reinterpret_cast<std::remove_reference_t<decltype(f)>>(reinterpret_cast<void*>(GetProcAddress(m, n))); return f != nullptr; };
        return get(init, "nvmlInit_v2") && get(byIndex, "nvmlDeviceGetHandleByIndex_v2") && get(clock, "nvmlDeviceGetClockInfo") && get(state, "nvmlDeviceGetPerformanceState") &&
               get(encUse, "nvmlDeviceGetEncoderUtilization") && get(energy, "nvmlDeviceGetTotalEnergyConsumption") && init() == 0 && byIndex(0, &dev) == 0;
    }
    Sample read() { Sample s{}; unsigned period; clock(dev, 0, &s.gr); clock(dev, 2, &s.mem); clock(dev, 3, &s.video); state(dev, &s.pstate); encUse(dev, &s.enc, &period); return s; }
    void start() { samples.clear(); energy(dev, &e0); t0 = GetTickCount64(); run = true; worker = std::thread([this] { while (run) { samples.push_back(read()); Sleep(100); } }); }
    // "그래픽 클럭 중앙값/비디오 클럭 중앙값/메모리 클럭 중앙값/P상태/인코더 사용률 중앙값/평균 전력(W)"
    void stop(char* out, size_t n) {
        run = false; worker.join(); unsigned long long e1 = 0; energy(dev, &e1);
        const double watts = double(e1 - e0) / double(std::max<ULONGLONG>(1, GetTickCount64() - t0));
        auto mid = [&](unsigned Sample::*f) { std::vector<unsigned> v; for (auto& s : samples) v.push_back(s.*f); std::sort(v.begin(), v.end()); return v.empty() ? 0u : v[v.size() / 2]; };
        std::snprintf(out, n, "%u,%u,%u,P%u,%u,%.1f", mid(&Sample::gr), mid(&Sample::video), mid(&Sample::mem), mid(&Sample::pstate), mid(&Sample::enc), watts);
    }
};

// 전체 화면 픽셀 셰이더. 제품의 색 변환(Y, UV)과 임의 부하에 쓴다.
struct Shader {
    Microsoft::WRL::ComPtr<ID3D11VertexShader> vs; Microsoft::WRL::ComPtr<ID3D11PixelShader> y, uv, burn;
    bool open(ID3D11Device* dev) {
        static const char src[] = R"(Texture2D t:register(t0);
struct V{float4 p:SV_Position;};
V vs(uint id:SV_VertexID){V o;float2 u=float2((id<<1)&2,id&2);o.p=float4(u*float2(2,-2)+float2(-1,1),0,1);return o;}
float psY(V i):SV_Target{float3 c=t.Load(int3(i.p.xy,0)).rgb;return dot(c,float3(0.1826,0.6142,0.0620))+0.0627;}
float2 psUV(V i):SV_Target{int2 b=int2(i.p.xy)*2;float3 c=(t.Load(int3(b,0)).rgb+t.Load(int3(b+int2(1,0),0)).rgb+t.Load(int3(b+int2(0,1),0)).rgb+t.Load(int3(b+int2(1,1),0)).rgb)*0.25;
return float2(dot(c,float3(-0.1006,-0.3386,0.4392)),dot(c,float3(0.4392,-0.3989,-0.0403)))+0.502;}
float4 burn(V i):SV_Target{float3 c=t.Load(int3(i.p.xy,0)).rgb;[loop]for(int k=0;k<16;++k)c=frac(sin(c.yzx*12.9+k)*4.3);return float4(c,1);})";
        auto compile = [&](const char* entry, const char* target, ID3DBlob** out) { return SUCCEEDED(D3DCompile(src, sizeof(src) - 1, nullptr, nullptr, nullptr, entry, target, 0, 0, out, nullptr)); };
        Microsoft::WRL::ComPtr<ID3DBlob> a, b, c, d;
        return compile("vs", "vs_5_0", &a) && compile("psY", "ps_5_0", &b) && compile("psUV", "ps_5_0", &c) && compile("burn", "ps_5_0", &d) &&
               SUCCEEDED(dev->CreateVertexShader(a->GetBufferPointer(), a->GetBufferSize(), nullptr, &vs)) && SUCCEEDED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &y)) &&
               SUCCEEDED(dev->CreatePixelShader(c->GetBufferPointer(), c->GetBufferSize(), nullptr, &uv)) && SUCCEEDED(dev->CreatePixelShader(d->GetBufferPointer(), d->GetBufferSize(), nullptr, &burn));
    }
    void draw(ID3D11DeviceContext* ctx, ID3D11PixelShader* ps, ID3D11ShaderResourceView* in, ID3D11RenderTargetView* out, int w, int h) {
        const D3D11_VIEWPORT vp{0, 0, float(w), float(h), 0, 1};
        ctx->OMSetRenderTargets(1, &out, nullptr); ctx->RSSetViewports(1, &vp); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(ps, nullptr, 0); ctx->PSSetShaderResources(0, 1, &in); ctx->Draw(3, 0);
        ID3D11ShaderResourceView* none = nullptr; ID3D11RenderTargetView* noOut = nullptr; ctx->PSSetShaderResources(0, 1, &none); ctx->OMSetRenderTargets(1, &noOut, nullptr);
    }
};

// 따로 만든 장치로 일정한 간격마다 부하를 준다. 다른 창과 화면 합성, 디코딩이 쓰는 GPU 시간을 흉내 낸다.
struct Burner {
    Microsoft::WRL::ComPtr<ID3D11Device> dev; Microsoft::WRL::ComPtr<ID3D11DeviceContext> ctx; Microsoft::WRL::ComPtr<ID3D11Texture2D> a, b;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> in; Microsoft::WRL::ComPtr<ID3D11RenderTargetView> out; Shader shader; std::atomic<bool> run{false}; std::thread worker; int size = 0;
    bool open(int side) {
        size = side;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)) || !shader.open(dev.Get())) return false;
        D3D11_TEXTURE2D_DESC td{UINT(side), UINT(side), 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
        return SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &a)) && SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &b)) &&
               SUCCEEDED(dev->CreateShaderResourceView(a.Get(), nullptr, &in)) && SUCCEEDED(dev->CreateRenderTargetView(b.Get(), nullptr, &out));
    }
    void start(double hz, int passes) {
        run = true;
        worker = std::thread([this, hz, passes] {
            LARGE_INTEGER f, q; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&q); double next = double(q.QuadPart) / double(f.QuadPart);
            while (run) {
                for (int i = 0; i < passes; ++i) shader.draw(ctx.Get(), shader.burn.Get(), in.Get(), out.Get(), size, size);
                ctx->Flush(); next += 1.0 / hz;
                for (;;) { QueryPerformanceCounter(&q); const double left = next - double(q.QuadPart) / double(f.QuadPart); if (left <= 0) break; Sleep(left > 0.002 ? DWORD(left * 1000) - 1 : 0); }
            }
        });
    }
    void stop() { if (run.exchange(false)) worker.join(); }
};

// NVIDIA Reflex의 Boost. 이 프로세스의 장치에만 걸리고 저장되지 않는다. 0이면 성공.
inline int reflexBoost(ID3D11Device* dev, bool lowLatency, bool boost) {
    struct Params { uint32_t version; uint8_t low, boost; uint32_t interval; uint8_t markers, queue, rsvd[30]; } p{};
    static_assert(sizeof(Params) == 44);
    p.version = uint32_t(sizeof(p)) | (1u << 16); p.low = lowLatency; p.boost = boost;
    HMODULE m = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto query = m ? reinterpret_cast<void* (*)(uint32_t)>(reinterpret_cast<void*>(GetProcAddress(m, "nvapi_QueryInterface"))) : nullptr;
    if (!query) return -1;
    auto init = reinterpret_cast<int (*)()>(query(0x0150e828)); auto set = reinterpret_cast<int (*)(IUnknown*, Params*)>(query(0xac1ca9e0));
    if (!init || !set) return -2;
    const int s = init(); return s ? s : set(dev, &p);
}
