#define NOMINMAX
#define UNICODE
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_3.h>
#include <windows.h>
#include <windowsx.h>
#define GLASS_BUILD
#include "Blur.h"
#include "Compare.h"
#include <atomic>
#include <thread>
#include "Composite.h"
#include "Glass.h"
#include "Vertex.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <d2d1.h>
#include <dwrite.h>
#include <dwrite_3.h>
#include <memory>
#include <shellscalingapi.h>
#include <string>
#include <vector>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
extern "C" IMAGE_DOS_HEADER __ImageBase;
namespace
{
const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
struct Error
{
    HRESULT code;
    int line;
};
#define CHECK(expr)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        HRESULT result_ = (expr);                                                                                      \
        if (FAILED(result_))                                                                                           \
            throw Error{result_, __LINE__};                                                                            \
    } while (false)

// Exact underdamped oscillator. Retargeting preserves both position and velocity.
struct Spring
{
    float x = 0, v = 0;
    bool advance(float goal, float omega, float damping, float dt)
    {
        float old = x, y = x - goal, k = omega * damping;
        float w = sqrtf(omega * omega - k * k), decay = expf(-k * dt);
        float a = cosf(w * dt), b = sinf(w * dt) / w;
        x = goal + decay * (y * a + (v + k * y) * b);
        v = decay * (v * a - (k * v + omega * omega * y) * b);
        if (fabsf(x - goal) < .0006f && fabsf(v) < .018f)
        {
            x = goal;
            v = 0;
        }
        return old != x;
    }
};

static double seconds()
{
    static const double hz = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return double(f.QuadPart);
    }();
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return double(t.QuadPart) / hz;
}

struct ButtonMotion
{
    bool down = false;
    float center = 40, radius = 28;
    Spring lift, body, dx, dy, light;
    float aimX = 0, aimY = 0;
    double pressedAt = 0, last = 0, next = 0, interval = 1. / 60;
    bool active = false, dirty = false;

    void point(POINT p)
    {
        aimX = std::clamp((p.x - center) / radius, -1.f, 1.f);
        aimY = std::clamp((p.y - center) / radius, -1.f, 1.f);
        if (!active)
        {
            last = seconds();
            next = last;
            active = true;
        }
    }
    void press(POINT p)
    {
        point(p);
        pressedAt = seconds();
    }
    void release()
    {
        if (!active)
        {
            last = seconds();
            next = last;
            active = true;
        }
        aimX = aimY = 0;
    }
    void step()
    {
        double now = seconds();
        if (!active || now < next)
            return;
        float dt = float(std::min(now - last, .75));
        last = now;
        // Keep the display cadence across late input messages.
        next += interval;
        if (next <= now)
            next += interval * (1 + floor((now - next) / interval));
        // Keep short taps visible. Split at each deadline so frame pacing
        // cannot turn a quick press into a zero-length pulse.
        auto follow = [&](Spring &s, float hold, float attack, float release, float damping) {
            float rise = down ? dt : std::clamp(float(pressedAt + hold - now) + dt, 0.f, dt);
            bool changed = false;
            if (rise > 0)
                changed = s.advance(1.f, attack, damping, rise);
            if (dt > rise)
                changed |= s.advance(0.f, release, damping, dt - rise);
            return changed;
        };
        bool changed = follow(lift, .090f, 21.f, 16.f, .62f);
        changed |= follow(body, .090f, 16.f, 14.f, .69f);
        changed |= dx.advance(aimX, 22.f, .74f, dt);
        changed |= dy.advance(aimY, 23.f, .74f, dt);
        changed |= follow(light, .155f, 15.f, 11.f, .96f);
        dirty |= changed;
        active =
            now < pressedAt + .155 || changed || lift.v != 0 || light.v != 0 || body.v != 0 || dx.v != 0 || dy.v != 0;
    }
};

struct Fonts
{
    ComPtr<IDWriteFactory5> factory;
    ComPtr<IDWriteFontCollection1> collection;
    Fonts(const wchar_t *icons, const wchar_t *bold)
    {
        CHECK(DWriteCreateFactory(DWRITE_FACTORY_TYPE_ISOLATED, __uuidof(IDWriteFactory5),
                                  reinterpret_cast<IUnknown **>(factory.GetAddressOf())));
        ComPtr<IDWriteFontSetBuilder1> builder;
        CHECK(factory->CreateFontSetBuilder(&builder));
        for (bool icon : {true, false})
        {
            ComPtr<IDWriteFontFile> file;
            CHECK(factory->CreateFontFileReference(icon ? icons : bold, nullptr, &file));
            CHECK(builder->AddFontFile(file.Get()));
        }
        ComPtr<IDWriteFontSet> set;
        CHECK(builder->CreateFontSet(&set));
        if (set->GetFontCount() < 2)
            CHECK(DWRITE_E_FILEFORMAT);
        CHECK(factory->CreateFontCollectionFromFontSet(set.Get(), &collection));
    }
    ComPtr<IDWriteTextLayout> layout(const std::wstring &text, bool icon, float size, float width)
    {
        ComPtr<IDWriteTextFormat> format;
        CHECK(factory->CreateTextFormat(
            icon ? L"FluentSystemIcons-Resizable" : L"HarmonyOS Sans SC", collection.Get(),
            icon ? DWRITE_FONT_WEIGHT_NORMAL : DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL,
            icon ? DWRITE_FONT_STRETCH_NORMAL : DWRITE_FONT_STRETCH_EXPANDED, size, L"zh-CN", &format));
        CHECK(format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
        CHECK(format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER));
        CHECK(format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER));
        ComPtr<IDWriteTextLayout> result;
        CHECK(factory->CreateTextLayout(text.data(), UINT32(text.size()), format.Get(), width, size * 1.6f, &result));
        return result;
    }
};

static bool covered(HWND h, RECT area)
{
    DWORD cloak = 0;
    if (IsIconic(h) || !IsWindowVisible(h) ||
        (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloak, sizeof cloak)) && cloak))
        return true;
    HRGN rest = CreateRectRgnIndirect(&area), cut = CreateRectRgn(0, 0, 0, 0);
    bool hidden = false;
    for (HWND w = GetWindow(h, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV))
    {
        if (!IsWindowVisible(w) || IsIconic(w) ||
            (GetWindowLongPtrW(w, GWL_EXSTYLE) & (WS_EX_LAYERED | WS_EX_TRANSPARENT)))
            continue;
        RECT r{}, clip{};
        if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r)) ||
            !IntersectRect(&clip, &area, &r))
            continue;
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloak, sizeof cloak)) && cloak)
            continue;
        RECT bounds{};
        if (GetWindowRgn(w, cut) == ERROR)
            SetRectRgn(cut, r.left, r.top, r.right, r.bottom);
        else if (GetWindowRect(w, &bounds))
            OffsetRgn(cut, bounds.left, bounds.top);
        if (CombineRgn(rest, rest, cut, RGN_DIFF) == NULLREGION)
        {
            hidden = true;
            break;
        }
    }
    DeleteObject(rest);
    DeleteObject(cut);
    return hidden;
}

constexpr UINT frameReady = WM_APP + 21;
// Both windows consume the same duplication session on a monitor.
struct Desktop
{
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIOutputDuplication> dup;
    DXGI_OUTPUT_DESC output{};
    double interval = 1. / 60;
    std::vector<RECT> dirty;
    std::vector<DXGI_OUTDUPL_MOVE_RECT> moves;
    // Only AcquireNextFrame runs off the host thread. One outstanding lease per monitor.
    std::thread worker;
    std::atomic<bool> stop = false, ready = false;
    std::atomic<HWND> target = nullptr;
    HANDLE request = nullptr;
    bool busy = false;
    UINT timeout = 7;
    bool throttle = false, wakeOnly = false;
    HRESULT status = S_OK;
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> resource;
    double acquired = 0;
    bool lost = false;
    Desktop(HMONITOR monitor)
    {
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<IDXGIOutput1> selected;
        for (UINT i = 0; !selected; i++)
        {
            CHECK(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()));
            for (UINT j = 0;; j++)
            {
                ComPtr<IDXGIOutput> out;
                HRESULT hr = adapter->EnumOutputs(j, &out);
                if (hr == DXGI_ERROR_NOT_FOUND)
                    break;
                CHECK(hr);
                CHECK(out->GetDesc(&output));
                if (output.Monitor == monitor)
                {
                    CHECK(out.As(&selected));
                    break;
                }
            }
        }
        if (output.Rotation != DXGI_MODE_ROTATION_IDENTITY)
            CHECK(DXGI_ERROR_UNSUPPORTED);
        D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
        CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                &level, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
        CHECK(selected->DuplicateOutput(dev.Get(), &dup));

        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsW(output.DeviceName, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency >= 30)
            interval = 1. / mode.dmDisplayFrequency;
        request = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (!request)
            CHECK(HRESULT_FROM_WIN32(GetLastError()));
        try
        {
            worker = std::thread([this] {
                for (;;)
                {
                    WaitForSingleObject(request, INFINITE);
                    if (stop)
                        return;
                    if (throttle)
                        Sleep(1);
                    if (wakeOnly)
                    {
                        status = S_FALSE;
                        ready = true;
                        if (auto h = target.load())
                            PostMessage(h, frameReady, 0, 0);
                        continue;
                    }
                    info = {};
                    status = dup->AcquireNextFrame(timeout, &info, &resource);
                    acquired = seconds();
                    ready = true;
                    if (auto h = target.load())
                        PostMessage(h, frameReady, 0, 0);
                }
            });
        }
        catch (...)
        {
            CloseHandle(request);
            throw;
        }
    }
    void schedule(HWND h, UINT wait, bool pace, bool queryOnly = false)
    {
        target = h;
        if (busy)
            return;
        busy = true;
        timeout = wait;
        throttle = pace;
        wakeOnly = queryOnly;
        SetEvent(request);
    }
    void shutdown()
    {
        if (worker.joinable())
        {
            stop = true;
            SetEvent(request);
            worker.join();
            CloseHandle(request);
            if (ready && !wakeOnly && SUCCEEDED(status))
                dup->ReleaseFrame();
            resource.Reset();
            dup.Reset();
        }
    }
    ~Desktop()
    {
        shutdown();
    }
    void metadata()
    {
        dirty.clear();
        moves.clear();
        UINT bytes = info.TotalMetadataBufferSize, n = 0;
        if (!info.LastPresentTime.QuadPart || !bytes)
            return;
        dirty.resize(bytes / sizeof(RECT) + 1);
        moves.resize(bytes / sizeof(DXGI_OUTDUPL_MOVE_RECT) + 1);
        CHECK(dup->GetFrameDirtyRects(bytes, dirty.data(), &n));
        dirty.resize(n / sizeof(RECT));
        CHECK(dup->GetFrameMoveRects(bytes, moves.data(), &n));
        moves.resize(n / sizeof(DXGI_OUTDUPL_MOVE_RECT));
    }
    RECT damage(RECT crop)
    {
        if (!info.LastPresentTime.QuadPart)
            return {};
        if (!info.TotalMetadataBufferSize)
            return {0, 0, crop.right - crop.left, crop.bottom - crop.top};
        RECT result{};
        auto include = [&](RECT r) {
            RECT clip{};
            if (IntersectRect(&clip, &crop, &r))
            {
                OffsetRect(&clip, -crop.left, -crop.top);
                UnionRect(&result, &result, &clip);
            }
        };

        for (auto r : dirty)
            include(r);
        for (auto &m : moves)
            include(m.DestinationRect);
        return result;
    }
};

struct Image
{
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;
    void create(ID3D11Device *device, UINT W, UINT H, UINT extra = 0)
    {
        D3D11_TEXTURE2D_DESC d{W,
                               H,
                               1,
                               1,
                               extra == D3D11_BIND_UNORDERED_ACCESS ? DXGI_FORMAT_R8G8B8A8_UNORM
                                                                    : DXGI_FORMAT_B8G8R8A8_UNORM,
                               {1, 0},
                               D3D11_USAGE_DEFAULT,
                               D3D11_BIND_SHADER_RESOURCE | extra};
        CHECK(device->CreateTexture2D(&d, nullptr, &texture));
        CHECK(device->CreateShaderResourceView(texture.Get(), nullptr, &srv));
        if (extra == D3D11_BIND_UNORDERED_ACCESS)
            CHECK(device->CreateUnorderedAccessView(texture.Get(), nullptr, &uav));
    }
};

struct Renderer
{
    std::shared_ptr<Desktop> desktop;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    int W, H;
    RECT full;

    unsigned frames = 0, partial = 0, duplicates = 0, recrops = 0;
    double totalMs = 0, peakMs = 0, start = 0;
    ComPtr<ID3D11Predicate> query;
    ComPtr<ID3D11PixelShader> compare;
    ComPtr<ID3D11Texture2D> tile;
    RECT lastShape{}, origin{}, pending{}, cached{}, area{}, changed{};
    bool waiting = false, valid = false, moved = false, dragging = false, animate = false, paused = false;
    double lastFrame = seconds(), check = 0;
    float values[56]{};
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<IDCompositionDevice> composition;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    ComPtr<ID3D11RenderTargetView> back;
    ComPtr<ID3D11VertexShader> vertex;
    ComPtr<ID3D11PixelShader> glass;
    ComPtr<ID3D11ComputeShader> blur;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11RasterizerState> raster;
    ComPtr<ID3D11Buffer> params;

    Image current, previous, label, temp, soft;
    void makeLabel(Fonts &fonts, bool mini, bool enabled, float scale, const std::wstring &name, float textWidth)
    {
        label = {};
        label.create(dev, W, H, D3D11_BIND_RENDER_TARGET);
        ComPtr<IDXGISurface> surface;
        CHECK(label.texture.As(&surface));
        ComPtr<ID2D1Factory> factory;
        CHECK(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory.GetAddressOf()));
        ComPtr<ID2D1RenderTarget> rt;
        auto props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_HARDWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        CHECK(factory->CreateDxgiSurfaceRenderTarget(surface.Get(), &props, &rt));
        ComPtr<ID2D1SolidColorBrush> brush;
        CHECK(rt->CreateSolidColorBrush(D2D1::ColorF(1.f, 1.f, 1.f), &brush));
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.f, 0.f, 0.f, 0.f));

        auto drawText = [&](const std::wstring &text, bool icon, float size, float center, float width) {
            auto layout = fonts.layout(text, icon, size, width);
            rt->DrawTextLayout({center - width / 2, H * .5f - size * .8f}, layout.Get(), brush.Get());
        };
        float size = (mini ? 28 : 60) * scale;
        drawText(enabled ? L"\uECF8" : L"\uED08", true, size, mini ? W * .5f : (W - textWidth - 15 * scale) * .5f,
                 size);
        if (!mini)
            drawText(name, false, size, (W + 75 * scale) * .5f, textWidth);
        CHECK(rt->EndDraw());
    }
    Renderer(HWND h, std::shared_ptr<Desktop> d, int w, int height)
        : desktop(d), dev(d->dev.Get()), ctx(d->ctx.Get()), W(w), H(height), full{0, 0, w, height}
    {
        current.create(dev, W, H);
        previous.create(dev, W, H);
        CHECK(dev->CreatePixelShader(g_Compare, sizeof g_Compare, nullptr, &compare));
        D3D11_QUERY_DESC q{D3D11_QUERY_OCCLUSION_PREDICATE, 0};
        CHECK(dev->CreatePredicate(&q, &query));
        temp.create(dev, W, H, D3D11_BIND_UNORDERED_ACCESS);
        soft.create(dev, W, H, D3D11_BIND_UNORDERED_ACCESS);
        CHECK(dev->CreateVertexShader(g_Vertex, sizeof g_Vertex, nullptr, &vertex));
        CHECK(dev->CreateComputeShader(g_Blur, sizeof g_Blur, nullptr, &blur));
        CHECK(dev->CreatePixelShader(g_Composite, sizeof g_Composite, nullptr, &glass));
        D3D11_BUFFER_DESC b{224, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER};
        CHECK(dev->CreateBuffer(&b, nullptr, &params));
        D3D11_SAMPLER_DESC s{};
        s.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        s.ComparisonFunc = D3D11_COMPARISON_NEVER;
        CHECK(dev->CreateSamplerState(&s, &sampler));
        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = D3D11_CULL_NONE;
        rs.ScissorEnable = rs.DepthClipEnable = TRUE;
        CHECK(dev->CreateRasterizerState(&rs, &raster));

        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = W;
        desc.Height = H;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        CHECK(d->factory->CreateSwapChainForComposition(dev, &desc, nullptr, &chain));
        ComPtr<ID3D11Texture2D> buffer;
        CHECK(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)));
        CHECK(dev->CreateRenderTargetView(buffer.Get(), nullptr, &back));
        ComPtr<IDXGIDevice> dx;
        CHECK(d->dev.As(&dx));
        ComPtr<IDXGIDevice1> queue;
        CHECK(dx.As(&queue));
        CHECK(queue->SetMaximumFrameLatency(1));
        CHECK(DCompositionCreateDevice(dx.Get(), IID_PPV_ARGS(&composition)));
        CHECK(composition->CreateTargetForHwnd(h, TRUE, &target));
        CHECK(composition->CreateVisual(&visual));
        CHECK(visual->SetContent(chain.Get()));
        CHECK(target->SetRoot(visual.Get()));
        CHECK(composition->Commit());
    }
    ~Renderer()
    {
        if (frames)
        {
            wchar_t message[256];
            swprintf_s(message,
                       L"NativeGlass %dx%d Present1=%u partial=%u unchanged=%u cached=%u mean=%.3fms peak=%.3fms\n", W,
                       H, frames, partial, duplicates, recrops, totalMs / frames, peakMs);
            OutputDebugStringW(message);
        }
        target->SetRoot(nullptr);
        composition->Commit();
        ctx->ClearState();
        ctx->Flush();
    }

    void bind()
    {
        D3D11_VIEWPORT vp{0, 0, float(W), float(H), 0, 1};
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(raster.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vertex.Get(), nullptr, 0);
        ctx->CSSetShader(blur.Get(), nullptr, 0);
        ctx->CSSetSamplers(0, 1, sampler.GetAddressOf());
        ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
        ctx->CSSetConstantBuffers(0, 1, params.GetAddressOf());
        ctx->PSSetConstantBuffers(0, 1, params.GetAddressOf());
    }
    RECT expand(RECT r, int x, int y)
    {
        InflateRect(&r, x, y);
        IntersectRect(&r, &r, &full);
        return r;
    }
    void present(RECT delta)
    {
        RECT region{};
        if (IsRectEmpty(&delta) && !animate)
            return;
        bind();
        if (!IsRectEmpty(&delta))
        {
            RECT horizontal = expand(delta, 6, 0);
            RECT vertical = expand(horizontal, 0, 6);
            filter(current, temp, horizontal, true);
            filter(temp, soft, vertical, false);
            region = expand(vertical, 25, 25);
            // All glyphs share the seven luminance samples in Composite.hlsl.
            for (int i = -3; i <= 3; i++)
            {
                LONG x = LONG(floor(values[8] + i * .23f * values[10] - .5f));
                LONG y = LONG(floor(values[9] - .5f));
                RECT sample{x, y, x + 2, y + 2}, hit{};
                if (IntersectRect(&hit, &sample, &vertical))
                {
                    RECT glyph{LONG(floor(values[8] - values[10])), LONG(floor(values[9] - values[11])),
                               LONG(ceil(values[8] + values[10])), LONG(ceil(values[9] + values[11]))};
                    glyph = expand(glyph, 1, 1);
                    UnionRect(&region, &region, &glyph);
                    break;
                }
            }
            D3D11_BOX box{UINT(delta.left), UINT(delta.top), 0, UINT(delta.right), UINT(delta.bottom), 1};
            ctx->CopySubresourceRegion(previous.texture.Get(), 0, box.left, box.top, 0, current.texture.Get(), 0, &box);
        }
        // Include both silhouettes to clear the old shadow during motion.
        RECT shape{LONG(floor(values[8] - values[10])), LONG(floor(values[9] - values[11])),
                   LONG(ceil(values[8] + values[10])), LONG(ceil(values[9] + values[11]))};
        shape = expand(shape, 7, 7);
        if (animate)
        {
            UnionRect(&region, &region, &shape);
            UnionRect(&region, &region, &lastShape);
        }
        lastShape = shape;
        ctx->UpdateSubresource(params.Get(), 0, nullptr, values, 0, 0);
        draw(region, glass.Get(), soft);
        DXGI_PRESENT_PARAMETERS p{1, &region};
        CHECK(chain->Present1(0, 0, &p));
        ++frames;
        partial += !EqualRect(&region, &full);
        double elapsed = (seconds() - start) * 1000;
        totalMs += elapsed;
        peakMs = std::max(peakMs, elapsed);
        animate = false;
        valid = true;
    }
    static bool contains(RECT outer, RECT inner)
    {
        return outer.left <= inner.left && outer.top <= inner.top && outer.right >= inner.right &&
               outer.bottom >= inner.bottom;
    }

    void crop(ID3D11Texture2D *source, RECT local, RECT delta)
    {
        D3D11_BOX box{UINT(local.left + delta.left),  UINT(local.top + delta.top),    0,
                      UINT(local.left + delta.right), UINT(local.top + delta.bottom), 1};
        ctx->CopySubresourceRegion(current.texture.Get(), 0, delta.left, delta.top, 0, source, 0, &box);
    }

    void updateTile(ID3D11Texture2D *source, RECT bounds)
    {
        const LONG width = std::min<LONG>(W + 512, bounds.right);
        const LONG height = std::min<LONG>(H + 512, bounds.bottom);
        if (!tile)
        {
            D3D11_TEXTURE2D_DESC d{UINT(width), UINT(height),       1, 1, DXGI_FORMAT_B8G8R8A8_UNORM,
                                   {1, 0},      D3D11_USAGE_DEFAULT};
            CHECK(dev->CreateTexture2D(&d, nullptr, &tile));
        }
        RECT delta{};
        if (!contains(cached, area))
        {
            LONG x = std::clamp(area.left - 256, 0L, bounds.right - width);
            LONG y = std::clamp(area.top - 256, 0L, bounds.bottom - height);
            cached = {x, y, x + width, y + height};
            delta = {0, 0, width, height};
        }
        else
            delta = desktop->damage(cached);
        if (IsRectEmpty(&delta))
            return;
        D3D11_BOX box{UINT(cached.left + delta.left),  UINT(cached.top + delta.top),    0,
                      UINT(cached.left + delta.right), UINT(cached.top + delta.bottom), 1};
        ctx->CopySubresourceRegion(tile.Get(), 0, delta.left, delta.top, 0, source, 0, &box);
    }

    bool prepare(HWND h, bool drag)
    {
        RECT screen{};
        if (!GetWindowRect(h, &screen))
            return false;
        RECT local = screen;
        auto bounds = desktop->output.DesktopCoordinates;
        OffsetRect(&local, -bounds.left, -bounds.top);
        moved = !EqualRect(&origin, &local);
        if (seconds() >= check || (paused && moved))
        {
            bool hidden = covered(h, screen) || !contains(bounds, screen);
            check = seconds() + .15;
            if (hidden || paused)
            {
                valid = waiting = false;
                cached = {};
                lastFrame = seconds();
            }
            paused = hidden;
        }
        if (paused || !contains(bounds, screen))
            return false;
        area = local;
        dragging = drag;
        if (!drag && !moved)
            cached = {};
        if (moved && waiting)
        {
            // current may already contain unconfirmed pixels at the old position.
            valid = waiting = false;
        }
        return true;
    }
    void cropFrame(ID3D11Texture2D *texture)
    {
        changed = {};
        if (texture)
        {
            lastFrame = seconds();
            changed = (!valid || moved) ? full : desktop->damage(area);
            if (dragging || (moved && valid))
            {
                auto bounds = desktop->output.DesktopCoordinates;
                OffsetRect(&bounds, -bounds.left, -bounds.top);
                updateTile(texture, bounds);
            }
            if (!IsRectEmpty(&changed))
                crop(texture, area, changed);
        }
        else if (moved && tile && contains(cached, area))
        {
            RECT local = area;
            OffsetRect(&local, -cached.left, -cached.top);
            crop(tile.Get(), local, full);
            ++recrops;
            changed = full;
        }
        else if ((moved || !valid) && seconds() - lastFrame > 1)
            CHECK(DXGI_ERROR_ACCESS_LOST);
    }
    bool resolve()
    {
        if (!waiting)
            return true;
        BOOL different = FALSE;
        auto hr = ctx->GetData(query.Get(), &different, sizeof different, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr == S_FALSE)
            return false;
        CHECK(hr);
        waiting = false;
        if (!different)
            ++duplicates;
        present(different ? pending : RECT{});
        return true;
    }
    void finish()
    {
        start = desktop->acquired;
        if (IsRectEmpty(&changed))
        {
            if (valid && !moved)
                present({});
            return;
        }
        origin = area;
        if (!valid || moved)
        {
            present(full);
            return;
        }
        pending = changed;
        bind();
        ctx->Begin(query.Get());
        draw(changed, compare.Get(), previous);
        ctx->End(query.Get());
        ctx->Flush();
        waiting = true;
        double end = seconds() + .00025;
        while (!resolve())
        {
            if (seconds() >= end)
                break;
            SwitchToThread();
        }
    }
    void filter(Image &src, Image &dst, RECT r, bool horizontal)
    {
        float v[56] = {float(W), float(H), float(horizontal), float(!horizontal), 6, float(r.left), float(r.top)};
        float sum = 0;
        for (int i = 0; i <= 6; i++)
        {
            v[8 + i] = expf(-float(i * i) / 12.5f);
            sum += v[8 + i] * (i ? 2 : 1);
        }
        for (int i = 0; i <= 6; i++)
            v[8 + i] /= sum;
        ctx->UpdateSubresource(params.Get(), 0, nullptr, v, 0, 0);
        ctx->CSSetShaderResources(0, 1, src.srv.GetAddressOf());
        ctx->CSSetUnorderedAccessViews(0, 1, dst.uav.GetAddressOf(), nullptr);
        ctx->Dispatch((r.right - r.left + 7) / 8, (r.bottom - r.top + 7) / 8, 1);
        ID3D11UnorderedAccessView *empty = nullptr;
        ctx->CSSetUnorderedAccessViews(0, 1, &empty, nullptr);
        ID3D11ShaderResourceView *none = nullptr;
        ctx->CSSetShaderResources(0, 1, &none);
    }
    void draw(RECT r, ID3D11PixelShader *ps, Image &source)
    {
        ID3D11ShaderResourceView *views[] = {current.srv.Get(), source.srv.Get(), label.srv.Get()};
        ctx->PSSetShaderResources(0, 3, views);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->RSSetScissorRects(1, &r);
        ctx->OMSetRenderTargets(1, back.GetAddressOf(), nullptr);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView *empty[3]{};
        ctx->PSSetShaderResources(0, 3, empty);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    }
};

std::unique_ptr<Fonts> fonts;
struct Surface;
LRESULT CALLBACK proc(HWND, UINT, WPARAM, LPARAM);
constexpr auto className = L"IslandCaller.NativeGlass.Window";
std::unique_ptr<Surface> mini, shower;
std::shared_ptr<Desktop> getDesktop(HMONITOR monitor);

struct Surface
{
    HWND hwnd{};
    bool panel, enabled = true, drag = false, held = false, closing = false;
    POINT anchor{};
    GlassCallback callback{};
    ButtonMotion motion;
    Spring open;
    double last = 0, retry = 0, deadline = 0, delay = .25, nextPanel = 0;
    float scale = 1, textWidth = 0, userScale = 1;
    int width = 0, height = 0;
    std::wstring text;
    std::unique_ptr<Renderer> renderer;
    explicit Surface(bool isPanel) : panel(isPanel)
    {
        WNDCLASSW wc{};
        wc.hInstance = module;
        wc.lpfnWndProc = proc;
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            CHECK(E_FAIL);
        hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOREDIRECTIONBITMAP |
                                   (panel ? WS_EX_TRANSPARENT : 0),
                               className, panel ? L"LiquidShower" : L"Liquid Mini", WS_POPUP, 0, 0, 1, 1, nullptr,
                               nullptr, module, this);
        if (!hwnd)
            CHECK(E_FAIL);
    }
    ~Surface()
    {
        renderer.reset();
        DestroyWindow(hwnd);
    }
    void top()
    {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    void place(POINT p)
    {
        HMONITOR monitor = MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST);
        MONITORINFO m{sizeof(m)};
        if (!GetMonitorInfo(monitor, &m))
            CHECK(E_FAIL);
        RECT r = panel ? m.rcWork : m.rcMonitor;
        UINT dpi = 96, dy = 96;
        GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpi, &dy);
        scale = userScale * dpi / 96.f;
        if (panel)
        {
            DWRITE_TEXT_METRICS metrics{};
            CHECK(fonts->layout(text, false, 60, 100000)->GetMetrics(&metrics));
            float natural = 125 + ceilf(metrics.widthIncludingTrailingWhitespace);
            scale = std::min(scale, (r.right - r.left) / (natural * 1.15f));
            textWidth = (natural - 125) * scale;
            width = int(ceilf(natural * scale * 1.15f));
            height = int(ceilf(136 * scale));
            p = {(r.left + r.right - width) / 2, (r.top + r.bottom - height) / 2};
        }
        else
        {
            width = height = int(ceilf(80 * scale));
            motion.center = width * .5f;
            motion.radius = 28 * scale;
        }
        p.x = std::clamp(p.x, r.left, std::max(r.left, r.right - width));
        p.y = std::clamp(p.y, r.top, std::max(r.top, r.bottom - height));
        SetWindowPos(hwnd, HWND_TOPMOST, p.x, p.y, width, height, SWP_NOACTIVATE);
        renderer.reset();
        attach(monitor);
    }
    void attach(HMONITOR monitor)
    {
        auto d = getDesktop(monitor);
        renderer = std::make_unique<Renderer>(hwnd, d, width, height);
        renderer->makeLabel(*fonts, !panel, enabled, scale, text, textWidth);
        motion.interval = d->interval;
        last = seconds();
        deadline = last + 2;
        retry = 0;
        motion.dirty = true;
    }
    void show()
    {
        if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE))
            CHECK(HRESULT_FROM_WIN32(GetLastError()));
        if (!SetTimer(hwnd, 1, 150, nullptr) || (!panel && !SetTimer(hwnd, 2, 3000, nullptr)))
            CHECK(E_FAIL);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        PostMessage(hwnd, frameReady, 0, 0);
        top();
    }

    void tick();
    void advance(double now)
    {
        motion.step();
        if (panel && now < nextPanel && !motion.dirty)
            return;
        float dt = float(std::min(now - last, .05));
        last = now;
        float x = motion.dx.x, y = motion.dy.x;
        float lift = motion.lift.x, body = motion.body.x;
        float zoom = 1 - .12f * lift, alpha = 1;
        bool dirty = motion.dirty;
        if (panel)
        {
            if (nextPanel <= now)
                nextPanel += motion.interval * (1 + floor((now - nextPanel) / motion.interval));
            dirty |= open.advance(closing ? 0.f : 1.f, closing ? 24.f : 19.f, .56f, dt);
            if (closing && open.x <= 0)
            {
                PostMessage(hwnd, WM_CLOSE, 0, 0);
                return;
            }
            zoom = std::max(.01f, open.x);
            float fade = std::clamp((zoom - .08f) / .92f, 0.f, 1.f);
            alpha = fade * fade * (3.f - 2.f * fade);
        }
        float w = panel ? (textWidth + 125 * scale) * .5f * zoom : 28 * scale * zoom;
        float h = panel ? 55 * scale : 28 * scale * (1 - .12f * body);
        float v[56] = {float(width),
                       float(height),
                       x,
                       y,
                       panel ? 1.f : zoom,
                       alpha,
                       float(!panel),
                       float(enabled),
                       width * .5f + x * scale * 2,
                       height * .5f + y * scale * 2,
                       w,
                       h,
                       std::min(w, h),
                       lift,
                       body,
                       motion.light.x};
        std::copy_n(v, 56, renderer->values);
        renderer->animate |= dirty;
        motion.dirty = false;
    }
    UINT touchId = 0;
    void cancel()
    {
        touchId = 0;
        KillTimer(hwnd, 3);
        motion.down = false;
        motion.release();
        if (GetCapture() == hwnd)
            ReleaseCapture();
    }
    LRESULT event(UINT msg, WPARAM wp, LPARAM lp)
    {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        switch (msg)
        {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCHITTEST: {
            ScreenToClient(hwnd, &p);
            return panel || hypotf(p.x - motion.center, p.y - motion.center) > motion.radius ? HTTRANSPARENT : HTCLIENT;
        }
        case WM_CONTEXTMENU:
            return 0;
        case WM_ACTIVATE:
            if (!panel)
                top();
            return 0;
        case WM_POINTERDOWN:
        case WM_POINTERUPDATE:
        case WM_POINTERUP: {
            const UINT id = GET_POINTERID_WPARAM(wp);
            POINTER_INPUT_TYPE type{};
            if (panel || !GetPointerType(id, &type) || type != PT_TOUCH)
                return DefWindowProc(hwnd, msg, wp, lp);
            if (IS_POINTER_CANCELED_WPARAM(wp))
            {
                if (touchId == id)
                    cancel();
                return 0;
            }
            if (msg == WM_POINTERDOWN)
            {
                if (!enabled || motion.down || !IS_POINTER_PRIMARY_WPARAM(wp))
                    return 0;
                touchId = id;
                anchor = p;
                ScreenToClient(hwnd, &anchor);
                drag = held = false;
                motion.down = true;
                motion.press(anchor);
                SetTimer(hwnd, 3, 1200, nullptr);
                return 0;
            }
            if (touchId != id)
                return 0;
            ScreenToClient(hwnd, &p);
            msg = msg == WM_POINTERUP ? WM_LBUTTONUP : WM_MOUSEMOVE;
            break;
        }
        case WM_POINTERCAPTURECHANGED:
            if (touchId && touchId == GET_POINTERID_WPARAM(wp))
                cancel();
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_MOUSEMOVE:
            // Ignore compatibility mouse events synthesized for a touch contact.
            if (touchId || (GetMessageExtraInfo() & 0xffffff80) == 0xff515780)
                return 0;
            break;
        default:
            break;
        }
        switch (msg)
        {
        case WM_LBUTTONDOWN:
            if (panel || !enabled || motion.down)
                return 0;
            anchor = p;
            drag = held = false;
            SetCapture(hwnd);
            motion.down = true;
            motion.press(p);
            SetTimer(hwnd, 3, 1200, nullptr);
            return 0;
        case WM_MOUSEMOVE:
            if (!motion.down || held)
                return 0;
            motion.point(p);
            if (!drag && abs(p.x - anchor.x) < 10 && abs(p.y - anchor.y) < 10)
                return 0;
            drag = true;
            KillTimer(hwnd, 3);
            ClientToScreen(hwnd, &p);
            p.x -= anchor.x;
            p.y -= anchor.y;
            if (renderer && MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST) != renderer->desktop->output.Monitor)
                place(p);
            else
            {
                MONITORINFO m{sizeof(m)};
                if (GetMonitorInfo(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &m))
                {
                    auto r = m.rcMonitor;
                    SetWindowPos(hwnd, nullptr, std::clamp(p.x, r.left, std::max(r.left, r.right - width)),
                                 std::clamp(p.y, r.top, std::max(r.top, r.bottom - height)), 0, 0,
                                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
            }
            return 0;
        case WM_LBUTTONUP:
            if (motion.down)
            {
                cancel();
                if (enabled && !held && callback)
                {
                    RECT r{};
                    GetWindowRect(hwnd, &r);
                    double dpi = GetDpiForWindow(hwnd) / 96.;
                    callback(drag ? 3 : 1, r.left / dpi, r.top / dpi);
                }
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (touchId)
                return 0;
            [[fallthrough]];
        case WM_CANCELMODE:
            cancel();
            return 0;
        case frameReady:
            tick();
            return 0;
        case WM_TIMER:
            if (wp == 1)
            {
                tick();
            }
            if (wp == 2)
                top();
            if (wp == 3 && enabled && motion.down && !drag && !held && callback)
            {
                KillTimer(hwnd, 3);
                held = true;
                cancel();
                RECT r{};
                GetWindowRect(hwnd, &r);
                callback(2, r.left, r.top);
            }
            return 0;
        case WM_CLOSE:
            return 0;
        }
        return DefWindowProc(hwnd, msg, wp, lp);
    }
};

void Surface::tick()
{
    double now = seconds();
    if (closing && (now - last > .6 || now > deadline))
    {
        PostMessage(hwnd, WM_CLOSE, 0, 0);
        return;
    }
    if (now < retry)
        return;
    auto monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (renderer && renderer->desktop->output.Monitor != monitor)
    {
        RECT rect{};
        GetWindowRect(hwnd, &rect);
        place({rect.left, rect.top});
    }
    if (!renderer || renderer->desktop->lost)
    {
        renderer.reset();
        attach(monitor);
    }
    auto d = renderer->desktop;
    if (d->busy && !d->ready)
        return;
    if (d->busy && d->wakeOnly)
    {
        d->busy = false;
        d->ready = false;
    }
    try
    {
        Renderer *active[2]{};
        int count = 0;
        UINT wait = 7;
        bool blocked = false, pace = false;
        for (auto s : {mini.get(), shower.get()})
        {
            if (!s || !s->renderer || s->renderer->desktop != d)
                continue;
            auto &r = *s->renderer;
            if (!r.prepare(s->hwnd, s->drag))
            {
                if (s->closing)
                    PostMessage(s->hwnd, WM_CLOSE, 0, 0);
                continue;
            }
            s->advance(now);
            if (!r.resolve())
            {
                blocked = true;
                if (r.animate && r.valid)
                    r.present({});
            }
            if (r.valid)
                s->delay = .25;
            pace |= r.dragging || !r.valid;
            if (r.moved || r.dragging || r.animate)
                wait = 0;
            else if (s->motion.active || (s->panel && (s->open.v != 0 || s->closing)))
            {
                double next = s->panel ? s->nextPanel : s->motion.next;
                wait = std::min(wait, UINT(std::clamp(ceil((next - now) * 1000.), 0., 7.)));
            }
            active[count++] = &r;
        }
        // A pending comparison owns current until its result is consumed.
        if (blocked)
        {
            d->schedule(hwnd, 0, true, true);
            return;
        }
        if (d->busy)
        {
            ComPtr<ID3D11Texture2D> texture;
            bool acquired = d->status != DXGI_ERROR_WAIT_TIMEOUT;
            if (acquired)
            {
                CHECK(d->status);
                d->metadata();
                CHECK(d->resource.As(&texture));
            }
            for (int i = 0; i < count; i++)
                active[i]->cropFrame(texture.Get());
            d->ready = false;
            d->busy = false;
            d->resource.Reset();
            if (acquired)
                CHECK(d->dup->ReleaseFrame());
            for (int i = 0; i < count; i++)
            {
                active[i]->finish();
                blocked |= active[i]->waiting;
            }
        }
        if (!count)
            return;
        if (blocked)
            d->schedule(hwnd, 0, true, true);
        else
            d->schedule(hwnd, wait, pace);
    }
    catch (...)
    {
        d->lost = true;
        d->shutdown();
        for (auto s : {mini.get(), shower.get()})
        {
            if (!s || !s->renderer || s->renderer->desktop != d)
                continue;
            s->renderer.reset();
            s->retry = now + s->delay;
            s->delay = std::min(5., s->delay * 2);
        }
        throw;
    }
}
std::shared_ptr<Desktop> getDesktop(HMONITOR monitor)
{
    for (auto s : {mini.get(), shower.get()})
    {
        if (s && s->renderer)
        {
            auto d = s->renderer->desktop;
            if (!d->lost && d->output.Monitor == monitor)
                return d;
        }
    }
    return std::make_shared<Desktop>(monitor);
}
LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_NCCREATE)
        SetWindowLongPtr(h, GWLP_USERDATA, LONG_PTR(reinterpret_cast<CREATESTRUCT *>(lp)->lpCreateParams));
    auto s = reinterpret_cast<Surface *>(GetWindowLongPtr(h, GWLP_USERDATA));
    if (!s || !s->hwnd || msg == WM_NCDESTROY)
        return DefWindowProc(h, msg, wp, lp);
    if (msg == WM_CLOSE && s == shower.get() && s->closing)
    {
        shower.reset();
        return 0;
    }
    try
    {
        return s->event(msg, wp, lp);
    }
    catch (...)
    {
        s->renderer.reset();
        if (s->retry <= seconds())
        {
            s->retry = seconds() + s->delay;
            s->delay = std::min(5., s->delay * 2);
        }
        if (s->closing)
            PostMessage(h, WM_CLOSE, 0, 0);
        return 0;
    }
}
template <typename F> HRESULT invoke(F fn) noexcept
{
    try
    {
        fn();
        return S_OK;
    }
    catch (Error e)
    {
        return e.code;
    }
    catch (...)
    {
        return E_FAIL;
    }
}
} // namespace
HRESULT GlassFonts(const wchar_t *icons, const wchar_t *bold)
{
    return invoke([&] {
        if (!fonts)
            fonts = std::make_unique<Fonts>(icons, bold);
    });
}
HRESULT GlassMini(double x, double y, double scale, int enabled, GlassCallback callback)
{
    if (!fonts || !std::isfinite(scale) || scale <= 0)
        return E_INVALIDARG;
    return invoke([&] {
        if (mini && mini->renderer && mini->userScale == float(scale))
        {
            if (mini->enabled == (enabled != 0))
                return;
            mini->enabled = enabled != 0;
            if (!enabled)
                mini->cancel();
            mini->renderer->makeLabel(*fonts, true, mini->enabled, mini->scale, L"", 0);
            mini->motion.dirty = true;
            return;
        }
        auto s = std::make_unique<Surface>(false);
        s->enabled = enabled != 0;
        s->callback = callback;
        s->userScale = float(std::clamp(scale, .5, 2.));
        double dpi = GetDpiForSystem() / 96.;
        s->place({LONG(round(x * dpi)), LONG(round(y * dpi))});
        s->show();
        mini = std::move(s);
    });
}
HRESULT GlassShower(const wchar_t *name)
{
    if (!fonts || !name)
        return E_INVALIDARG;
    return invoke([&] {
        auto s = std::make_unique<Surface>(true);
        s->text = name;
        s->place({0, 0});
        s->show();
        shower = std::move(s);
    });
}
void GlassClose(int panel)
{
    if (!panel)
        mini.reset();
    else if (shower)
    {
        shower->closing = true;
        shower->deadline = seconds() + .55;
        shower->open.v = std::max(shower->open.v, 3.f);
    }
}
unsigned GlassFrames(int panel)
{
    auto s = panel ? shower.get() : mini.get();
    return s && s->renderer ? s->renderer->frames : 0;
}
void GlassShutdown()
{
    mini.reset();
    shower.reset();
    fonts.reset();
    UnregisterClass(className, module);
}
