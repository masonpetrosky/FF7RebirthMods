// Films the HDR desktop at an even rate as SDR video frames, for comparison videos (tools/compare_film.py starts it).
//
// screen_film SECONDS FPS GAIN TIMES.csv > raw NV12 frames, the display's own size, for ffmpeg's -f rawvideo -pix_fmt
// nv12.
//
// Windows' Desktop Duplication hands over the display's picture as scRGB floats; a compute shader maps it to SDR as
// noise_session.py's to_sdr does (GAIN times the light, white 203 nits, extended Reinhard to 1000 nits, sRGB) and
// writes BT.709 NV12, so a 4K frame crosses the bus in 12 MB instead of 66. The film's clock ticks FPS times a second
// and takes the newest picture at each tick: a game slower than that repeats pictures, as it does on the screen.
// TIMES.csv has per frame its index, the performance counter at its tick and the counter of the picture's own present.
// Late ticks are counted. SPDX-License-Identifier: MIT

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <fcntl.h>
#include <io.h>
#include <timeapi.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

constexpr char kShader[] = R"(
Texture2D<float4> picture : register(t0);
RWTexture2D<unorm float> luma : register(u0);
RWTexture2D<unorm float2> chroma : register(u1);
cbuffer Settings : register(b0) { float gain; };
float3 Sdr(uint2 at) {
  const float3 x = max(picture[at].rgb, 0) * gain * 80.0 / 203.0;
  const float white = 1000.0 / 203.0;
  const float3 m = saturate(x * (1 + x / (white * white)) / (1 + x));
  return m <= 0.0031308 ? 12.92 * m : 1.055 * pow(m, 1 / 2.4) - 0.055;
}
float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
[numthreads(8, 8, 1)] void main(uint2 id : SV_DispatchThreadID) {
  float3 sum = 0;
  for (uint i = 0; i < 4; ++i) {
    const uint2 at = id * 2 + uint2(i & 1, i >> 1);
    const float3 c = Sdr(at);
    luma[at] = (16 + 219 * Luma(c)) / 255;
    sum += c;
  }
  const float3 c = sum / 4;
  const float y = Luma(c);
  chroma[id] = (128 + 224 * float2((c.b - y) / 1.8556, (c.r - y) / 1.5748)) / 255;
}
)";

int64_t Now() {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return t.QuadPart;
}

int Fail(const char* what, HRESULT hr) {
  fprintf(stderr, "%s: 0x%08lx\n", what, static_cast<unsigned long>(hr));
  return 1;
}

struct Frame {
  ComPtr<ID3D11Texture2D> luma, chroma;
  int64_t tick = 0, present = 0;
  bool used = false;
};

bool WritePlane(ID3D11DeviceContext* context, ID3D11Texture2D* plane, UINT bytes, UINT rows, char* buffer) {
  D3D11_MAPPED_SUBRESOURCE map;
  if (FAILED(context->Map(plane, 0, D3D11_MAP_READ, 0, &map))) return false;
  for (UINT y = 0; y < rows; ++y)
    memcpy(buffer + static_cast<size_t>(y) * bytes, static_cast<const char*>(map.pData) + size_t{y} * map.RowPitch,
           bytes);
  context->Unmap(plane, 0);
  return fwrite(buffer, bytes, rows, stdout) == rows;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 5) return fprintf(stderr, "screen_film SECONDS FPS GAIN TIMES.csv\n"), 2;
  const double seconds = atof(argv[1]), fps = atof(argv[2]);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
  _setmode(_fileno(stdout), _O_BINARY);
  FILE* times = nullptr;
  if (fopen_s(&times, argv[4], "w") != 0) return Fail("times", E_FAIL);

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device,
                                 nullptr, &context);
  if (FAILED(hr)) return Fail("device", hr);
  ComPtr<IDXGIDevice> dxgi;
  ComPtr<IDXGIAdapter> adapter;
  ComPtr<IDXGIOutput> output;
  ComPtr<IDXGIOutput5> output5;
  if (FAILED(hr = device.As(&dxgi)) || FAILED(hr = dxgi->GetAdapter(&adapter)) ||
      FAILED(hr = adapter->EnumOutputs(0, &output)) || FAILED(hr = output.As(&output5)))
    return Fail("display", hr);
  ComPtr<IDXGIOutputDuplication> screen;
  const DXGI_FORMAT wanted = DXGI_FORMAT_R16G16B16A16_FLOAT;
  const auto open = [&] {
    for (int left = 20; left > 0; --left) {
      if (SUCCEEDED(hr = output5->DuplicateOutput1(device.Get(), 0, 1, &wanted, &screen))) return true;
      Sleep(100);
    }
    return false;
  };
  if (!open()) return Fail("duplication", hr);
  DXGI_OUTDUPL_DESC shown;
  screen->GetDesc(&shown);
  const UINT width = shown.ModeDesc.Width & ~1u, height = shown.ModeDesc.Height & ~1u;
  if (shown.ModeDesc.Format != wanted) return Fail("the display's picture is not in floats", E_FAIL);

  ComPtr<ID3DBlob> code, errors;
  if (FAILED(hr = D3DCompile(kShader, sizeof(kShader) - 1, nullptr, nullptr, nullptr, "main", "cs_5_0",
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors))) {
    if (errors) fputs(static_cast<const char*>(errors->GetBufferPointer()), stderr);
    return Fail("shader", hr);
  }
  ComPtr<ID3D11ComputeShader> shader;
  device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);

  const float settings[4] = {static_cast<float>(atof(argv[3]))};
  const D3D11_BUFFER_DESC room{sizeof(settings), D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
  const D3D11_SUBRESOURCE_DATA data{settings, 0, 0};
  ComPtr<ID3D11Buffer> constants;
  if (FAILED(hr = device->CreateBuffer(&room, &data, &constants))) return Fail("settings", hr);
  context->CSSetConstantBuffers(0, 1, constants.GetAddressOf());

  D3D11_TEXTURE2D_DESC desc{};
  desc.Width = shown.ModeDesc.Width;
  desc.Height = shown.ModeDesc.Height;
  desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
  desc.Format = wanted;
  desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> newest, luma, chroma;
  ComPtr<ID3D11ShaderResourceView> newest_view;
  ComPtr<ID3D11UnorderedAccessView> luma_view, chroma_view;
  if (FAILED(hr = device->CreateTexture2D(&desc, nullptr, &newest))) return Fail("picture", hr);
  device->CreateShaderResourceView(newest.Get(), nullptr, &newest_view);
  Frame ring[6];
  const auto plane = [&](UINT w, UINT h, DXGI_FORMAT format, ComPtr<ID3D11Texture2D>* target,
                         ComPtr<ID3D11UnorderedAccessView>* view, ComPtr<ID3D11Texture2D> Frame::* staged) {
    desc.Width = w;
    desc.Height = h;
    desc.Format = format;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.CPUAccessFlags = 0;
    if (FAILED(hr = device->CreateTexture2D(&desc, nullptr, target->GetAddressOf()))) return false;
    if (FAILED(hr = device->CreateUnorderedAccessView(target->Get(), nullptr, view->GetAddressOf()))) return false;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (Frame& f : ring)
      if (FAILED(hr = device->CreateTexture2D(&desc, nullptr, (f.*staged).GetAddressOf()))) return false;
    return true;
  };
  if (!plane(width, height, DXGI_FORMAT_R8_UNORM, &luma, &luma_view, &Frame::luma) ||
      !plane(width / 2, height / 2, DXGI_FORMAT_R8G8_UNORM, &chroma, &chroma_view, &Frame::chroma))
    return Fail("planes", hr);

  LARGE_INTEGER frequency;
  QueryPerformanceFrequency(&frequency);
  const double second = static_cast<double>(frequency.QuadPart);
  const int count = static_cast<int>(seconds * fps);
  char* const buffer = static_cast<char*>(malloc(size_t{width} * height));
  if (buffer == nullptr) return Fail("memory", E_OUTOFMEMORY);
  fprintf(times, "# %u x %u, %.3f fps, counter %lld a second\nframe,tick,present\n", width, height, fps,
          static_cast<long long>(frequency.QuadPart));
  timeBeginPeriod(1);
  int64_t start = 0, present = 0;
  int written = 0, late = 0, lost = 0;
  const auto flush = [&](Frame& f) {
    if (!f.used) return true;
    f.used = false;
    fprintf(times, "%d,%lld,%lld\n", written++, static_cast<long long>(f.tick), static_cast<long long>(f.present));
    return WritePlane(context.Get(), f.luma.Get(), width, height, buffer) &&
           WritePlane(context.Get(), f.chroma.Get(), width, height / 2, buffer);
  };
  for (int n = 0; n < count;) {
    const int64_t due = start + static_cast<int64_t>(n * second / fps);
    // Pictures until the tick (the first one starts the clock).
    for (;;) {
      const double left = start == 0 ? 1.0 : (due - Now()) / second;
      if (left <= 0) break;
      DXGI_OUTDUPL_FRAME_INFO info;
      ComPtr<IDXGIResource> resource;
      hr = screen->AcquireNextFrame(static_cast<UINT>(left * 1000), &info, &resource);
      if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        if (left < 0.001) break;
        continue;
      }
      if (hr == DXGI_ERROR_ACCESS_LOST) {
        ++lost;
        screen.Reset();
        if (!open()) return Fail("the display was lost", hr);
        continue;
      }
      if (FAILED(hr)) return Fail("picture", hr);
      if (info.LastPresentTime.QuadPart != 0) {
        ComPtr<ID3D11Texture2D> texture;
        resource.As(&texture);
        context->CopyResource(newest.Get(), texture.Get());
        present = info.LastPresentTime.QuadPart;
      }
      screen->ReleaseFrame();
      if (start == 0 && present != 0) {
        start = Now();
        break;
      }
    }
    Frame& f = ring[n % 6];
    if (!flush(f)) return Fail("writing", E_FAIL);  // (six ticks old: the GPU is long done with it)
    ID3D11UnorderedAccessView* views[] = {luma_view.Get(), chroma_view.Get()};
    context->CSSetShader(shader.Get(), nullptr, 0);
    context->CSSetShaderResources(0, 1, newest_view.GetAddressOf());
    context->CSSetUnorderedAccessViews(0, 2, views, nullptr);
    context->Dispatch((width / 2 + 7) / 8, (height / 2 + 7) / 8, 1);
    ID3D11UnorderedAccessView* none[] = {nullptr, nullptr};
    ID3D11ShaderResourceView* no_picture = nullptr;
    context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    context->CSSetShaderResources(0, 1, &no_picture);
    context->CopyResource(f.luma.Get(), luma.Get());
    context->CopyResource(f.chroma.Get(), chroma.Get());
    context->Flush();
    f.tick = start + static_cast<int64_t>(n * second / fps);
    f.present = present;
    f.used = true;
    late += (Now() - f.tick) / second > 1 / fps;
    ++n;
  }
  for (int i = 0; i < 6; ++i)
    if (!flush(ring[(count + i) % 6])) return Fail("writing", E_FAIL);
  fflush(stdout);
  fclose(times);
  fprintf(stderr, "%d frames, %d ticks late by a frame or more, the display lost %d times\n", written, late, lost);
  return 0;
}
