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

// Both windows consume the same duplication session on a monitor.
struct Desktop
{
    ComPtr<IDXGIFactory2> factory;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIOutputDuplication> dup;
    ComPtr<ID3D11Texture2D> snapshot;
    DXGI_OUTPUT_DESC output{};
    unsigned generation = 0;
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
    }
    void update()
    {
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        auto hr = dup->AcquireNextFrame(0, &info, &resource);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT)
            return;
        CHECK(hr);
        if (info.LastPresentTime.QuadPart || !snapshot)
        {
            ComPtr<ID3D11Texture2D> frame;
            CHECK(resource.As(&frame));
            if (!snapshot)
            {
                D3D11_TEXTURE2D_DESC d{};
                frame->GetDesc(&d);
                d.BindFlags = d.MiscFlags = 0;
                CHECK(dev->CreateTexture2D(&d, nullptr, &snapshot));
            }
            ctx->CopyResource(snapshot.Get(), frame.Get());
            ++generation;
        }
        CHECK(dup->ReleaseFrame());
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
    unsigned generation = 0, frames = 0;
    POINT last{};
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

    Image current, label, temp, soft;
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
        target->SetRoot(nullptr);
        composition->Commit();
        ctx->ClearState();
        ctx->Flush();
    }
    void render(HWND h, float *values, bool animate)
    {
        RECT r{};
        GetWindowRect(h, &r);
        auto bounds = desktop->output.DesktopCoordinates;
        int x = r.left - bounds.left, y = r.top - bounds.top;
        if (!desktop->snapshot || x < 0 || y < 0 || r.right > bounds.right || r.bottom > bounds.bottom)
            return;
        bool changed = generation != desktop->generation || x != last.x || y != last.y;
        if (!changed && !animate)
            return;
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

        if (changed)
        {
            D3D11_BOX box{UINT(x), UINT(y), 0, UINT(x + W), UINT(y + H), 1};
            ctx->CopySubresourceRegion(current.texture.Get(), 0, 0, 0, 0, desktop->snapshot.Get(), 0, &box);
            filter(current, temp, full, true);
            filter(temp, soft, full, false);
            generation = desktop->generation;
            last = {x, y};
        }
        ctx->UpdateSubresource(params.Get(), 0, nullptr, values, 0, 0);
        draw(full, glass.Get(), soft);
        CHECK(chain->Present(0, 0));
        ++frames;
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
    double last = 0, retry = 0, deadline = 0;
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
        last = seconds();
        deadline = last + 2;
        retry = 0;
        motion.dirty = true;
    }
    void show()
    {
        if (!SetWindowDisplayAffinity(hwnd, WDA_EXCLUDEFROMCAPTURE))
            CHECK(HRESULT_FROM_WIN32(GetLastError()));
        if (!SetTimer(hwnd, 1, 15, nullptr) || (!panel && !SetTimer(hwnd, 2, 3000, nullptr)))
            CHECK(E_FAIL);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        top();
    }
    void tick()
    {
        double now = seconds();
        if (closing && (now - last > .6 || now > deadline))
        {
            PostMessage(hwnd, WM_CLOSE, 0, 0);
            return;
        }
        if (now < retry)
            return;
        if (!renderer || renderer->desktop->lost)
        {
            renderer.reset();
            attach(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
        }
        auto d = renderer->desktop;
        try
        {
            d->update();
        }
        catch (...)
        {
            d->lost = true;
            d->dup.Reset();
            throw;
        }
        if (!d->snapshot)
        {
            if (now > deadline)
            {
                d->lost = true;
                d->dup.Reset();
                CHECK(E_FAIL);
            }
            last = now;
            return;
        }
        motion.step();
        float dt = float(std::min(now - last, .05));
        last = now;
        float x = motion.dx.x, y = motion.dy.x;
        float lift = motion.lift.x, body = motion.body.x;
        float zoom = 1 - .12f * lift, alpha = 1;
        bool dirty = motion.dirty;
        if (panel)
        {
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
        renderer->render(hwnd, v, dirty);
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
        case WM_POINTERUP:
        {
            const UINT id = GET_POINTERID_WPARAM(wp);
            POINTER_INPUT_TYPE type{};
            if (panel || !GetPointerType(id, &type) || type != PT_TOUCH)
                return DefWindowProc(hwnd, msg, wp, lp);
            if (IS_POINTER_CANCELED_WPARAM(wp))
            {
                if (touchId == id) cancel();
                return 0;
            }
            if (msg == WM_POINTERDOWN)
            {
                if (!enabled || motion.down || !IS_POINTER_PRIMARY_WPARAM(wp)) return 0;
                touchId = id;
                anchor = p;
                ScreenToClient(hwnd, &anchor);
                drag = held = false;
                motion.down = true;
                motion.press(anchor);
                SetTimer(hwnd, 3, 1200, nullptr);
                return 0;
            }
            if (touchId != id) return 0;
            ScreenToClient(hwnd, &p);
            msg = msg == WM_POINTERUP ? WM_LBUTTONUP : WM_MOUSEMOVE;
            break;
        }
        case WM_POINTERCAPTURECHANGED:
            if (touchId && touchId == GET_POINTERID_WPARAM(wp)) cancel();
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_MOUSEMOVE:
            // Ignore compatibility mouse events synthesized for a touch contact.
            if (touchId || (GetMessageExtraInfo() & 0xffffff80) == 0xff515780) return 0;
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
            if (touchId) return 0;
            [[fallthrough]];
        case WM_CANCELMODE:
            cancel();
            return 0;
        case WM_TIMER:
            if (wp == 1)
                tick();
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
        s->retry = seconds() + .5;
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
