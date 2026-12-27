#include "platform/graphics/d3d11_renderer.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwrite_2.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include "platform/win32/win32_utils.hpp"
#include "ui/icon_paths.hpp"

namespace wd::platform {

using Microsoft::WRL::ComPtr;

namespace {

const char* kFullscreenVs = R"(
struct VSOut {
  float4 pos : SV_POSITION;
  float2 uv  : TEXCOORD0;
};
VSOut main(uint id : SV_VertexID) {
  VSOut o;
  float2 p = float2((id << 1) & 2, id & 2);
  o.uv = p;
  o.pos = float4(p.x * 2.0f - 1.0f, 1.0f - p.y * 2.0f, 0.0f, 1.0f);
  return o;
}
)";

const char* kBlitPs = R"(
Texture2D srcTex : register(t0);
SamplerState samp : register(s0);
cbuffer Params : register(b0) {
  float isHdr;
  float uvScaleX;
  float uvScaleY;
  float cornerRadiusPx;
  float rectWidthPx;
  float rectHeightPx;
  float pad0;
  float pad1;
};
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_TARGET {
  float2 sampleUv = clamp(uv, 0.0f, 1.0f) * float2(uvScaleX, uvScaleY);
  float4 c = srcTex.Sample(samp, sampleUv);
  float3 rgb = c.rgb;
  if (isHdr > 0.5f) {
    rgb = max(rgb, 0.0f) * 0.35f;
    rgb = rgb / (1.0f + rgb);
    rgb = pow(rgb, 1.0f / 2.2f);
  }
  float2 p = (uv - 0.5f) * float2(rectWidthPx, rectHeightPx);
  float2 halfSize = 0.5f * float2(rectWidthPx, rectHeightPx);
  float rad = clamp(cornerRadiusPx, 0.0f, min(halfSize.x, halfSize.y));
  float2 q = abs(p) - (halfSize - rad);
  float dist = length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - rad;
  float alpha = (rad > 0.5f) ? (1.0f - smoothstep(-0.75f, 0.75f, dist)) : 1.0f;
  return float4(rgb * alpha, alpha);
}
)";

struct BlitParams {
  float isHdr;
  float uvScaleX;
  float uvScaleY;
  float cornerRadiusPx;
  float rectWidthPx;
  float rectHeightPx;
  float pad0;
  float pad1;
};
static_assert(sizeof(BlitParams) == 32, "BlitParams must be 32 bytes (16-byte aligned)");

D2D1_COLOR_F toD2DColor(const ui::Color& c) {
  return D2D1::ColorF(
      static_cast<float>(c.r) / 255.0f,
      static_cast<float>(c.g) / 255.0f,
      static_cast<float>(c.b) / 255.0f,
      static_cast<float>(c.a) / 255.0f);
}

ui::Color lerpColor(const ui::Color& a, const ui::Color& b, float t) {
  const float u = std::clamp(t, 0.0f, 1.0f);
  auto ch = [u](std::uint8_t ca, std::uint8_t cb) -> std::uint8_t {
    const float v = static_cast<float>(ca) + (static_cast<float>(cb) - static_cast<float>(ca)) * u;
    return static_cast<std::uint8_t>(std::clamp(std::lround(v), 0L, 255L));
  };
  return {ch(a.r, b.r), ch(a.g, b.g), ch(a.b, b.b), ch(a.a, b.a)};
}

struct CachedPanelTarget {
  ComPtr<ID3D11Texture2D> texture;
  ComPtr<ID3D11RenderTargetView> rtv;
  ComPtr<ID2D1Bitmap1> d2dBitmap;
  std::uint32_t width{0};
  std::uint32_t height{0};
};

struct GpuQuerySlot {
  ComPtr<ID3D11Query> disjoint;
  ComPtr<ID3D11Query> start;
  ComPtr<ID3D11Query> end;
  bool inFlight{false};
};

using TextFormatKey = std::tuple<int, bool, bool>;
using SquircleKey = std::tuple<int, int, int, int>;

bool isScalableStyle(ui::ItemStyle style) {
  switch (style) {
    case ui::ItemStyle::Glass:
    case ui::ItemStyle::Filled:
    case ui::ItemStyle::Plain:
    case ui::ItemStyle::Destructive:
    case ui::ItemStyle::DestructiveFilled:
    case ui::ItemStyle::Key:
    case ui::ItemStyle::KeyFunction:
    case ui::ItemStyle::Segment:
      return true;
    default:
      return false;
  }
}

bool hasSystemFontFamily(IDWriteFontCollection* collection, const wchar_t* familyName) {
  if (!collection || !familyName) return false;
  UINT32 index = 0;
  BOOL exists = FALSE;
  if (FAILED(collection->FindFamilyName(familyName, &index, &exists))) return false;
  return exists == TRUE;
}

ComPtr<ID2D1PathGeometry> buildContinuousRoundRect(
    ID2D1Factory1* factory, float w, float h, float r, float smoothing) {
  if (!factory || w <= 0.0f || h <= 0.0f) return nullptr;

  const float maxHalf = 0.5f * std::min(w, h);
  const float rad = std::clamp(r, 0.0f, maxHalf);
  const float s = std::clamp(smoothing, 0.0f, 1.0f);
  const float p = std::min(rad * (1.0f + s), maxHalf);

  // Symmetric C2-like continuous corner: two cubic Beziers meet at the 45-degree
  // midpoint (m, m) with exact tangent continuity and smooth curvature shoulder.
  constexpr float kInvSqrt2 = 0.70710678118654752f;
  const float m = rad * (1.0f - kInvSqrt2);
  const float t1 = 0.55228475f + 0.04f * s;
  const float d = rad * (0.26521649f + 0.08f * s) * kInvSqrt2;
  const float handleEdge = (p - m) * t1;

  ComPtr<ID2D1PathGeometry> geo;
  if (FAILED(factory->CreatePathGeometry(&geo))) return nullptr;
  ComPtr<ID2D1GeometrySink> sink;
  if (FAILED(geo->Open(&sink))) return nullptr;

  sink->BeginFigure(D2D1::Point2F(p, 0.0f), D2D1_FIGURE_BEGIN_FILLED);

  // Top edge -> top-right corner
  sink->AddLine(D2D1::Point2F(w - p, 0.0f));
  if (rad > 0.0f) {
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(w - p + handleEdge, 0.0f),
        D2D1::Point2F(w - m - d, m - d),
        D2D1::Point2F(w - m, m)));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(w - m + d, m + d),
        D2D1::Point2F(w, p - handleEdge),
        D2D1::Point2F(w, p)));
  }

  // Right edge -> bottom-right corner
  sink->AddLine(D2D1::Point2F(w, h - p));
  if (rad > 0.0f) {
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(w, h - p + handleEdge),
        D2D1::Point2F(w - m + d, h - m - d),
        D2D1::Point2F(w - m, h - m)));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(w - m - d, h - m + d),
        D2D1::Point2F(w - p + handleEdge, h),
        D2D1::Point2F(w - p, h)));
  }

  // Bottom edge -> bottom-left corner
  sink->AddLine(D2D1::Point2F(p, h));
  if (rad > 0.0f) {
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(p - handleEdge, h),
        D2D1::Point2F(m + d, h - m + d),
        D2D1::Point2F(m, h - m)));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(m - d, h - m - d),
        D2D1::Point2F(0.0f, h - p + handleEdge),
        D2D1::Point2F(0.0f, h - p)));
  }

  // Left edge -> top-left corner
  sink->AddLine(D2D1::Point2F(0.0f, p));
  if (rad > 0.0f) {
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(0.0f, p - handleEdge),
        D2D1::Point2F(m - d, m + d),
        D2D1::Point2F(m, m)));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(m + d, m - d),
        D2D1::Point2F(p - handleEdge, 0.0f),
        D2D1::Point2F(p, 0.0f)));
  }

  sink->EndFigure(D2D1_FIGURE_END_CLOSED);
  if (FAILED(sink->Close())) return nullptr;
  return geo;
}

}  // namespace

struct D3D11Renderer::Impl {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> context;
  ComPtr<IDXGIFactory4> dxgiFactory;
  ComPtr<ID2D1Factory1> d2dFactory;
  ComPtr<ID2D1Device> d2dDevice;
  ComPtr<ID2D1DeviceContext> d2dContext;
  ComPtr<IDWriteFactory> dwriteFactory;
  ComPtr<IDWriteFactory2> dwriteFactory2;
  ComPtr<IDWriteFontFallback> fontFallback;
  ComPtr<IDWriteTypography> tabularTypography;
  bool hasSegoeVarDisplay{false};
  bool hasSegoeVarText{false};

  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<ID2D1StrokeStyle> roundStrokeStyle;

  std::map<std::string, ComPtr<ID2D1PathGeometry>> iconGeoCache;
  std::map<SquircleKey, ComPtr<ID2D1PathGeometry>> squircleCache;
  std::map<TextFormatKey, ComPtr<IDWriteTextFormat>> textFormatCache;

  ComPtr<ID3D11VertexShader> blitVs;
  ComPtr<ID3D11PixelShader> blitPs;
  ComPtr<ID3D11SamplerState> sampler;
  ComPtr<ID3D11Buffer> psParams;
  ComPtr<ID3D11BlendState> premulBlendState;

  std::array<CachedPanelTarget, 7> uiTargets{};
  std::array<CachedPanelTarget, 2> desktopOutput{};
  std::size_t desktopWriteIdx{0};
  CachedPanelTarget testCardTarget{};
  CachedPanelTarget pointerIdleTarget{};
  CachedPanelTarget pointerPressedTarget{};

  // Persistent GPU desktop source cache tagged with epochs (fixes B02!)
  ComPtr<ID3D11Texture2D> sourceCopyTex;
  ComPtr<ID3D11ShaderResourceView> sourceSrv;
  std::uint32_t sourceCopyW{0};
  std::uint32_t sourceCopyH{0};
  std::uint32_t cachedContentW{0};
  std::uint32_t cachedContentH{0};
  DXGI_FORMAT sourceCopyFmt{DXGI_FORMAT_UNKNOWN};
  bool sourceCacheValid{false};
  domain::DeviceEpoch cachedDeviceEpoch{};
  domain::SourceEpoch cachedSourceEpoch{};
  domain::FrameId cachedFrameId{};
  bool cachedIsHdr{false};

  std::array<GpuQuerySlot, 4> queries{};
  std::size_t queryWriteIdx{0};
  std::size_t queryReadIdx{0};
  std::uint64_t luid{0};

  void clearSourceCache() {
    sourceCacheValid = false;
    cachedContentW = 0;
    cachedContentH = 0;
    cachedSourceEpoch = {};
    cachedFrameId = {};
    cachedIsHdr = false;
  }

  void initTypographyResources() {
    hasSegoeVarDisplay = false;
    hasSegoeVarText = false;
    fontFallback.Reset();
    tabularTypography.Reset();
    if (!dwriteFactory) return;

    ComPtr<IDWriteFontCollection> sysCollection;
    if (SUCCEEDED(dwriteFactory->GetSystemFontCollection(&sysCollection, FALSE)) && sysCollection) {
      hasSegoeVarDisplay = hasSystemFontFamily(sysCollection.Get(), L"Segoe UI Variable Display");
      hasSegoeVarText = hasSystemFontFamily(sysCollection.Get(), L"Segoe UI Variable Text");
    }

    if (dwriteFactory2) {
      ComPtr<IDWriteFontFallbackBuilder> builder;
      if (SUCCEEDED(dwriteFactory2->CreateFontFallbackBuilder(&builder)) && builder) {
        static constexpr DWRITE_UNICODE_RANGE kCjkRanges[] = {
            {0x2E80, 0x2EFF},
            {0x3000, 0x303F},
            {0x31C0, 0x31EF},
            {0x3200, 0x9FFF},
            {0xF900, 0xFAFF},
            {0xFE10, 0xFE6F},
            {0xFF00, 0xFFEF},
            {0x20000, 0x2FA1F},
        };
        const wchar_t* yaheiFamilies[] = {L"Microsoft YaHei UI", L"Microsoft JhengHei UI"};
        builder->AddMapping(
            kCjkRanges, static_cast<UINT32>(std::size(kCjkRanges)),
            yaheiFamilies, 2, nullptr, L"zh-CN");

        ComPtr<IDWriteFontFallback> sysFallback;
        if (SUCCEEDED(dwriteFactory2->GetSystemFontFallback(&sysFallback)) && sysFallback) {
          builder->AddMappings(sysFallback.Get());
        }
        builder->CreateFontFallback(&fontFallback);
      }
    }

    ComPtr<IDWriteTypography> typo;
    if (SUCCEEDED(dwriteFactory->CreateTypography(&typo)) && typo) {
      DWRITE_FONT_FEATURE tnum{};
      tnum.nameTag = DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES;
      tnum.parameter = 1;
      if (SUCCEEDED(typo->AddFontFeature(tnum))) {
        tabularTypography = std::move(typo);
      }
    }
  }

  bool ensureTarget(CachedPanelTarget& slot, std::uint32_t w, std::uint32_t h, bool needRtv = true) {
    w = std::max<std::uint32_t>(w, 16);
    h = std::max<std::uint32_t>(h, 16);
    if (slot.texture && slot.width == w && slot.height == h) return true;

    slot = {};
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (needRtv ? D3D11_BIND_RENDER_TARGET : 0);

    if (FAILED(device->CreateTexture2D(&desc, nullptr, &slot.texture))) return false;
    if (needRtv && FAILED(device->CreateRenderTargetView(slot.texture.Get(), nullptr, &slot.rtv))) {
      return false;
    }

    ComPtr<IDXGISurface> surf;
    if (FAILED(slot.texture.As(&surf))) return false;
    D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(d2dContext->CreateBitmapFromDxgiSurface(surf.Get(), &bp, &slot.d2dBitmap))) {
      return false;
    }
    slot.width = w;
    slot.height = h;
    return true;
  }

  ID2D1PathGeometry* getSquircleGeometry(float w, float h, float r, float smoothing = 0.6f) {
    if (!d2dFactory || w <= 0.0f || h <= 0.0f) return nullptr;
    const SquircleKey key{
        static_cast<int>(std::lround(w * 4.0f)),
        static_cast<int>(std::lround(h * 4.0f)),
        static_cast<int>(std::lround(r * 4.0f)),
        static_cast<int>(std::lround(smoothing * 100.0f)),
    };
    if (auto it = squircleCache.find(key); it != squircleCache.end()) {
      return it->second.Get();
    }
    if (squircleCache.size() >= 256) {
      squircleCache.clear();
    }
    ComPtr<ID2D1PathGeometry> geo = buildContinuousRoundRect(d2dFactory.Get(), w, h, r, smoothing);
    if (!geo) return nullptr;
    ID2D1PathGeometry* raw = geo.Get();
    squircleCache.emplace(key, std::move(geo));
    return raw;
  }

  void drawShape(
      const D2D1_RECT_F& rect,
      float r,
      bool useSquircle,
      ID2D1Brush* fillBrush,
      ID2D1Brush* strokeBrush = nullptr,
      float strokeWidth = 1.0f) {
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 0.0f || h <= 0.0f) return;

    const bool useContinuous = useSquircle && r > 1.0f && r < 0.48f * std::min(w, h);
    if (useContinuous) {
      if (auto* geo = getSquircleGeometry(w, h, r, 0.6f)) {
        D2D1_MATRIX_3X2_F saved{};
        d2dContext->GetTransform(&saved);
        d2dContext->SetTransform(D2D1::Matrix3x2F::Translation(rect.left, rect.top) * saved);
        if (fillBrush) d2dContext->FillGeometry(geo, fillBrush);
        if (strokeBrush && strokeWidth > 0.0f) d2dContext->DrawGeometry(geo, strokeBrush, strokeWidth);
        d2dContext->SetTransform(saved);
        return;
      }
    }

    const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(rect, r, r);
    if (fillBrush) d2dContext->FillRoundedRectangle(rr, fillBrush);
    if (strokeBrush && strokeWidth > 0.0f) {
      d2dContext->DrawRoundedRectangle(rr, strokeBrush, strokeWidth);
    }
  }

  ComPtr<ID2D1LinearGradientBrush> makeVerticalGradient(
      float yStart, float yEnd, const ui::Color& topColor, const ui::Color& bottomColor) {
    if (!d2dContext) return nullptr;
    D2D1_GRADIENT_STOP stops[2]{};
    stops[0].position = 0.0f;
    stops[0].color = toD2DColor(topColor);
    stops[1].position = 1.0f;
    stops[1].color = toD2DColor(bottomColor);

    ComPtr<ID2D1GradientStopCollection> stopCol;
    if (FAILED(d2dContext->CreateGradientStopCollection(stops, 2, &stopCol)) || !stopCol) {
      return nullptr;
    }
    ComPtr<ID2D1LinearGradientBrush> lgb;
    const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES props = D2D1::LinearGradientBrushProperties(
        D2D1::Point2F(0.0f, yStart), D2D1::Point2F(0.0f, yEnd));
    if (FAILED(d2dContext->CreateLinearGradientBrush(props, stopCol.Get(), &lgb))) {
      return nullptr;
    }
    return lgb;
  }

  // Four-layer pseudo-glass panel surface (spec §5.1, §5.5).
  void drawGlassPanel(
      const D2D1_RECT_F& rect,
      float r,
      bool useSquircle,
      const ui::Color& baseColor,
      float dragGlow = 0.0f) {
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 2.0f || h <= 2.0f) return;

    const D2D1_RECT_F innerRect = D2D1::RectF(
        rect.left + 0.5f, rect.top + 0.5f, rect.right - 0.5f, rect.bottom - 0.5f);
    const float innerR = std::max(0.0f, r - 0.5f);

    // 1. Outer shadow edge (1.0px inside outer bounds so texture edge never clips it)
    brush->SetColor(toD2DColor(ui::theme::kGlassEdgeShadow));
    drawShape(innerRect, innerR, useSquircle, nullptr, brush.Get(), 1.0f);

    // 2. Glass base fill
    brush->SetColor(toD2DColor(baseColor));
    drawShape(innerRect, innerR, useSquircle, brush.Get(), nullptr, 0.0f);

    // 3. Top sheen gradient (y=top -> top + 40% height)
    if (auto sheen = makeVerticalGradient(
            innerRect.top,
            innerRect.top + 0.40f * (innerRect.bottom - innerRect.top),
            ui::theme::kGlassSheenTop,
            ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x00))) {
      drawShape(innerRect, innerR, useSquircle, sheen.Get(), nullptr, 0.0f);
    }

    // 4. Inner edge highlight (1.0px vertical gradient from 22% to 6% white)
    if (auto edgeGrad = makeVerticalGradient(
            innerRect.top,
            innerRect.bottom,
            ui::theme::kGlassEdgeTop,
            ui::theme::kGlassEdgeBottom)) {
      const D2D1_RECT_F hiRect = D2D1::RectF(
          innerRect.left + 0.5f, innerRect.top + 0.5f,
          innerRect.right - 0.5f, innerRect.bottom - 0.5f);
      const float hiR = std::max(0.0f, innerR - 0.5f);
      drawShape(hiRect, hiR, useSquircle, nullptr, edgeGrad.Get(), 1.0f);
    }

    // 5. Subtle ambient perimeter glow when window is draggable-hovered or actively gripped.
    if (dragGlow > 0.005f) {
      const float g = std::clamp(dragGlow, 0.0f, 1.0f);
      if (auto* outerSquircle = getSquircleGeometry(w, h, r, 0.6f)) {
        const D2D1_LAYER_PARAMETERS layerParams = D2D1::LayerParameters(
            D2D1::InfiniteRect(),
            outerSquircle,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
            D2D1::Matrix3x2F::Translation(rect.left, rect.top),
            1.0f,
            nullptr,
            D2D1_LAYER_OPTIONS_NONE);
        d2dContext->PushLayer(layerParams, nullptr);

        D2D1_MATRIX_3X2_F saved{};
        d2dContext->GetTransform(&saved);
        d2dContext->SetTransform(D2D1::Matrix3x2F::Translation(rect.left, rect.top) * saved);

        brush->SetColor(D2D1::ColorF(0x3A / 255.0f, 0xA0 / 255.0f, 0xFF / 255.0f, 0.055f * g));
        d2dContext->DrawGeometry(outerSquircle, brush.Get(), 18.0f);

        brush->SetColor(D2D1::ColorF(0x3A / 255.0f, 0xA0 / 255.0f, 0xFF / 255.0f, 0.095f * g));
        d2dContext->DrawGeometry(outerSquircle, brush.Get(), 11.0f);

        brush->SetColor(D2D1::ColorF(0x4D / 255.0f, 0xB2 / 255.0f, 0xFF / 255.0f, 0.16f * g));
        d2dContext->DrawGeometry(outerSquircle, brush.Get(), 5.5f);

        d2dContext->SetTransform(saved);

        // Delicate luminous inner rim inset ~0.85f along the edge.
        const D2D1_RECT_F rimRect = D2D1::RectF(
            rect.left + 0.85f, rect.top + 0.85f, rect.right - 0.85f, rect.bottom - 0.85f);
        const float rimR = std::max(0.0f, r - 0.85f);
        brush->SetColor(D2D1::ColorF(0x7A / 255.0f, 0xC4 / 255.0f, 0xFF / 255.0f, 0.50f * g));
        drawShape(rimRect, rimR, useSquircle, nullptr, brush.Get(), 1.75f);

        d2dContext->PopLayer();
      }
    }
  }

  ID2D1PathGeometry* getIconGeometry(const std::string& name) {
    if (name.empty() || !d2dFactory) return nullptr;
    if (auto it = iconGeoCache.find(name); it != iconGeoCache.end()) {
      return it->second.Get();
    }
    const ui::icons::IconDef* def = ui::icons::findIcon(name);
    if (!def || !def->cmds || def->count == 0) {
      iconGeoCache.emplace(name, nullptr);
      return nullptr;
    }

    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(d2dFactory->CreatePathGeometry(&geo)) || !geo) {
      iconGeoCache.emplace(name, nullptr);
      return nullptr;
    }
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(geo->Open(&sink)) || !sink) {
      iconGeoCache.emplace(name, nullptr);
      return nullptr;
    }

    bool figureOpen = false;
    for (std::size_t i = 0; i < def->count; ++i) {
      const ui::icons::PathCmd& cmd = def->cmds[i];
      switch (cmd.op) {
        case ui::icons::PathOp::MoveTo:
          if (figureOpen) {
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
          }
          sink->BeginFigure(D2D1::Point2F(cmd.x1, cmd.y1), D2D1_FIGURE_BEGIN_HOLLOW);
          figureOpen = true;
          break;
        case ui::icons::PathOp::LineTo:
          if (!figureOpen) {
            sink->BeginFigure(D2D1::Point2F(cmd.x1, cmd.y1), D2D1_FIGURE_BEGIN_HOLLOW);
            figureOpen = true;
          } else {
            sink->AddLine(D2D1::Point2F(cmd.x1, cmd.y1));
          }
          break;
        case ui::icons::PathOp::CubicTo:
          if (figureOpen) {
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(cmd.x1, cmd.y1),
                D2D1::Point2F(cmd.x2, cmd.y2),
                D2D1::Point2F(cmd.x3, cmd.y3)));
          }
          break;
        case ui::icons::PathOp::Close:
          if (figureOpen) {
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            figureOpen = false;
          }
          break;
      }
    }
    if (figureOpen) {
      sink->EndFigure(D2D1_FIGURE_END_OPEN);
    }
    if (FAILED(sink->Close())) {
      iconGeoCache.emplace(name, nullptr);
      return nullptr;
    }

    ID2D1PathGeometry* raw = geo.Get();
    iconGeoCache.emplace(name, std::move(geo));
    return raw;
  }

  void drawVectorIcon(const std::string& name, float cx, float cy, float size, const ui::Color& color) {
    if (name.empty() || size <= 0.0f) return;
    ID2D1PathGeometry* geo = getIconGeometry(name);
    if (!geo) return;

    D2D1_MATRIX_3X2_F saved{};
    d2dContext->GetTransform(&saved);
    const float scale = size / 24.0f;
    d2dContext->SetTransform(
        D2D1::Matrix3x2F::Scale(scale, scale) *
        D2D1::Matrix3x2F::Translation(cx - size * 0.5f, cy - size * 0.5f) *
        saved);
    brush->SetColor(toD2DColor(color));
    d2dContext->DrawGeometry(geo, brush.Get(), 2.0f, roundStrokeStyle.Get());
    d2dContext->SetTransform(saved);
  }

  IDWriteTextFormat* getTextFormat(float sizePx, bool bold, bool centered) {
    const TextFormatKey key{static_cast<int>(std::lround(sizePx * 10.0f)), bold, centered};
    if (auto it = textFormatCache.find(key); it != textFormatCache.end()) {
      return it->second.Get();
    }

    const wchar_t* primaryFamily =
        (hasSegoeVarDisplay && sizePx >= 24.0f) ? L"Segoe UI Variable Display"
        : (hasSegoeVarText ? L"Segoe UI Variable Text" : L"Segoe UI");
    const wchar_t* locale = (std::wcscmp(primaryFamily, L"Segoe UI") == 0) ? L"en-US" : L"zh-CN";
    const auto weight = bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL;

    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = dwriteFactory->CreateTextFormat(
        primaryFamily, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL, sizePx, locale, &fmt);
    if (FAILED(hr) || !fmt) {
      hr = dwriteFactory->CreateTextFormat(
          L"Microsoft YaHei UI", nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
          DWRITE_FONT_STRETCH_NORMAL, sizePx, L"zh-CN", &fmt);
    }
    if (!fmt) return nullptr;

    fmt->SetTextAlignment(centered ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    DWRITE_TRIMMING trimming{};
    trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(dwriteFactory->CreateEllipsisTrimmingSign(fmt.Get(), &ellipsis)) && ellipsis) {
      fmt->SetTrimming(&trimming, ellipsis.Get());
    }

    if (fontFallback) {
      ComPtr<IDWriteTextFormat1> fmt1;
      if (SUCCEEDED(fmt.As(&fmt1)) && fmt1) {
        fmt1->SetFontFallback(fontFallback.Get());
      }
    }

    IDWriteTextFormat* raw = fmt.Get();
    textFormatCache.emplace(key, std::move(fmt));
    return raw;
  }

  float measureTextWidth(const std::wstring& text, IDWriteTextFormat* fmt) const {
    if (text.empty() || !fmt || !dwriteFactory) return 0.0f;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwriteFactory->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()), fmt, 4096.0f, 512.0f, &layout)) ||
        !layout) {
      return 0.0f;
    }
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) return 0.0f;
    return metrics.widthIncludingTrailingWhitespace;
  }

  void drawTextAligned(
      const std::wstring& text,
      const D2D1_RECT_F& rect,
      float sizePx,
      bool bold,
      DWRITE_TEXT_ALIGNMENT align,
      const ui::Color& color,
      bool useTabular = false) {
    if (text.empty()) return;
    auto* fmt = getTextFormat(sizePx, bold, align == DWRITE_TEXT_ALIGNMENT_CENTER);
    if (!fmt) return;

    const float boxW = std::max(1.0f, rect.right - rect.left);
    const float boxH = std::max(1.0f, rect.bottom - rect.top);
    ComPtr<IDWriteTextLayout> tl;
    if (SUCCEEDED(dwriteFactory->CreateTextLayout(
            text.c_str(), static_cast<UINT32>(text.size()), fmt, boxW, boxH, &tl)) &&
        tl) {
      tl->SetTextAlignment(align);
      tl->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
      if (useTabular && tabularTypography) {
        tl->SetTypography(tabularTypography.Get(), {0, static_cast<UINT32>(text.size())});
      }
      brush->SetColor(toD2DColor(color));
      d2dContext->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), tl.Get(), brush.Get());
      return;
    }

    brush->SetColor(toD2DColor(color));
    d2dContext->DrawText(text.c_str(), static_cast<UINT32>(text.size()), fmt, rect, brush.Get());
  }

  void drawItemIconAndLabel(
      const ui::LayoutItem& it,
      const D2D1_RECT_F& rect,
      const ui::Color& fgColor) {
    const float midX = 0.5f * (rect.left + rect.right);
    const float midY = 0.5f * (rect.top + rect.bottom);
    const bool hasIcon = !it.iconName.empty();
    const bool hasLabel = !it.label.empty();
    const float iconSize = it.iconSize > 0.0f ? it.iconSize : 22.0f;

    if (it.iconPlacement == ui::IconPlacement::IconOnly) {
      if (hasIcon) {
        drawVectorIcon(it.iconName, midX, midY, iconSize, fgColor);
      }
      return;
    }

    if (it.iconPlacement == ui::IconPlacement::TopCentered) {
      if (hasIcon) {
        drawVectorIcon(it.iconName, midX, rect.top + 13.0f + iconSize * 0.5f, iconSize, fgColor);
      }
      if (hasLabel) {
        const std::wstring wLabel = utf8ToWide(it.label);
        const D2D1_RECT_F tr = D2D1::RectF(rect.left + 6.0f, rect.top + 42.0f, rect.right - 6.0f, rect.bottom - 6.0f);
        drawTextAligned(wLabel, tr, it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_CENTER, fgColor);
      }
      return;
    }

    if (it.iconPlacement == ui::IconPlacement::LeadingCentered) {
      if (hasIcon && hasLabel) {
        const std::wstring wLabel = utf8ToWide(it.label);
        auto* fmt = getTextFormat(it.fontSize, it.bold, false);
        const float textW = measureTextWidth(wLabel, fmt);
        const float gap = (iconSize >= 28.0f) ? 10.0f : 6.0f;
        const float totalW = iconSize + gap + textW;
        const float startX = midX - totalW * 0.5f;
        drawVectorIcon(it.iconName, startX + iconSize * 0.5f, midY, iconSize, fgColor);
        const D2D1_RECT_F tr = D2D1::RectF(
            startX + iconSize + gap, rect.top, std::max(startX + iconSize + gap + 1.0f, rect.right - 4.0f), rect.bottom);
        drawTextAligned(wLabel, tr, it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_LEADING, fgColor);
      } else if (hasIcon) {
        drawVectorIcon(it.iconName, midX, midY, iconSize, fgColor);
      } else if (hasLabel) {
        const std::wstring wLabel = utf8ToWide(it.label);
        const D2D1_RECT_F tr = D2D1::RectF(rect.left + 8.0f, rect.top, rect.right - 8.0f, rect.bottom);
        drawTextAligned(wLabel, tr, it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_CENTER, fgColor);
      }
      return;
    }

    // Leading placement
    float textLeft = rect.left + 16.0f;
    float textRight = rect.right - 16.0f;
    if (hasIcon) {
      const float ix = rect.left + 16.0f + iconSize * 0.5f;
      const ui::Color iconColor = (it.style == ui::ItemStyle::TextLabel && it.iconName == "triangle-alert")
                                      ? ui::theme::kOrange
                                      : fgColor;
      drawVectorIcon(it.iconName, ix, midY, iconSize, iconColor);
      textLeft = rect.left + 16.0f + iconSize + 10.0f;
    }
    if (!it.trailingIconName.empty()) {
      const float tx = rect.right - 16.0f - 10.0f;
      drawVectorIcon(it.trailingIconName, tx, midY, 20.0f, ui::theme::kLabelSecondary);
      textRight = rect.right - 44.0f;
    }
    if (!it.secondaryLabel.empty()) {
      const std::wstring wSec = utf8ToWide(it.secondaryLabel);
      auto* secFmt = getTextFormat(it.fontSize > 16.0f ? it.fontSize - 2.0f : it.fontSize, false, false);
      const float secW = std::min(280.0f, measureTextWidth(wSec, secFmt) + 8.0f);
      const D2D1_RECT_F sr = D2D1::RectF(
          std::max(textLeft, textRight - secW), rect.top, textRight, rect.bottom);
      drawTextAligned(
          wSec, sr, it.fontSize > 16.0f ? it.fontSize - 2.0f : it.fontSize, false,
          DWRITE_TEXT_ALIGNMENT_TRAILING, ui::theme::kLabelSecondary);
      textRight = std::max(textLeft + 1.0f, sr.left - 10.0f);
    }
    if (hasLabel) {
      const std::wstring wLabel = utf8ToWide(it.label);
      const D2D1_RECT_F tr = D2D1::RectF(textLeft, rect.top, std::max(textLeft + 1.0f, textRight), rect.bottom);
      drawTextAligned(
          wLabel, tr, it.fontSize, it.bold,
          it.centered ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING, fgColor);
    }
  }

  void drawLayoutItem(const ui::LayoutItem& it, const ui::PanelAnimSnapshot* anim = nullptr) {
    if (it.kind == domain::ControlKind::DesktopContent) return;

    const D2D1_RECT_F rect = D2D1::RectF(
        it.rect.x, it.rect.y, it.rect.right(), it.rect.bottom());
    const float midX = 0.5f * (rect.left + rect.right);
    const float midY = 0.5f * (rect.top + rect.bottom);
    const ui::ControlAnimValue av = anim ? anim->lookup(it) : ui::ControlAnimValue{};

    // Compact Grabber capsule centered inside its larger hit rect
    if (it.style == ui::ItemStyle::Grabber || it.kind == domain::ControlKind::GrabHandle) {
      const float vw = (it.visualWidth > 0.0f) ? it.visualWidth : it.rect.width;
      const float vh = (it.visualHeight > 0.0f) ? it.visualHeight : 8.0f;
      const float vr = vh * 0.5f;
      const D2D1_RECT_F gr = D2D1::RectF(
          midX - vw * 0.5f, midY - vh * 0.5f, midX + vw * 0.5f, midY + vh * 0.5f);
      const ui::Color col = anim
                                ? lerpColor(lerpColor(ui::theme::kGrabberIdle, ui::theme::kGrabberHover, av.hoverT),
                                            ui::theme::kGrabberActive, av.pressT)
                                : (it.active ? ui::theme::kGrabberActive
                                             : (it.hovered ? ui::theme::kGrabberHover : ui::theme::kGrabberIdle));
      brush->SetColor(toD2DColor(col));
      d2dContext->FillRoundedRectangle(D2D1::RoundedRect(gr, vr, vr), brush.Get());
      return;
    }

    if (it.style == ui::ItemStyle::Separator) {
      brush->SetColor(toD2DColor(ui::theme::kSeparator));
      d2dContext->FillRectangle(rect, brush.Get());
      return;
    }

    if (it.style == ui::ItemStyle::GroupCard) {
      brush->SetColor(toD2DColor(ui::theme::kFillControl));
      drawShape(rect, it.cornerRadius, it.useSquircle, brush.Get(), nullptr, 0.0f);
      brush->SetColor(toD2DColor(ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x0F)));
      const D2D1_RECT_F br = D2D1::RectF(rect.left + 0.5f, rect.top + 0.5f, rect.right - 0.5f, rect.bottom - 0.5f);
      drawShape(br, std::max(0.0f, it.cornerRadius - 0.5f), it.useSquircle, nullptr, brush.Get(), 1.0f);
      return;
    }

    if (it.style == ui::ItemStyle::SegmentTrack) {
      brush->SetColor(toD2DColor(ui::theme::kFillTrack));
      drawShape(rect, it.cornerRadius, false, brush.Get(), nullptr, 0.0f);
      return;
    }

    if (it.style == ui::ItemStyle::AlertBackdrop) {
      brush->SetColor(toD2DColor(ui::theme::kGlassDim));
      drawShape(rect, it.cornerRadius, it.useSquircle, brush.Get(), nullptr, 0.0f);
      return;
    }

    if (it.style == ui::ItemStyle::AlertCard) {
      drawGlassPanel(rect, it.cornerRadius, it.useSquircle, ui::theme::kGlassOverlay);
      return;
    }

    if (it.style == ui::ItemStyle::Toast) {
      brush->SetColor(toD2DColor(ui::theme::kGlassOverlay));
      drawShape(rect, it.cornerRadius, false, brush.Get(), nullptr, 0.0f);
      brush->SetColor(toD2DColor(ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x1F)));
      const D2D1_RECT_F br = D2D1::RectF(rect.left + 0.5f, rect.top + 0.5f, rect.right - 0.5f, rect.bottom - 0.5f);
      drawShape(br, std::max(0.0f, it.cornerRadius - 0.5f), false, nullptr, brush.Get(), 1.0f);
      if (!it.iconName.empty() && !it.label.empty()) {
        const std::wstring wLabel = utf8ToWide(it.label);
        auto* fmt = getTextFormat(it.fontSize, it.bold, false);
        const float textW = measureTextWidth(wLabel, fmt);
        const float iconSz = it.iconSize > 0.0f ? it.iconSize : 20.0f;
        const float gap = 8.0f;
        const float totalW = iconSz + gap + textW;
        const float startX = midX - totalW * 0.5f;
        drawVectorIcon(it.iconName, startX + iconSz * 0.5f, midY, iconSz, it.fg);
        const D2D1_RECT_F tr = D2D1::RectF(
            startX + iconSz + gap, rect.top, std::max(startX + iconSz + gap + 1.0f, rect.right - 12.0f), rect.bottom);
        drawTextAligned(wLabel, tr, it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelPrimary);
      } else if (!it.label.empty()) {
        drawTextAligned(
            utf8ToWide(it.label), D2D1::RectF(rect.left + 14.0f, rect.top, rect.right - 14.0f, rect.bottom),
            it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_CENTER, ui::theme::kLabelPrimary);
      }
      return;
    }

    if (it.style == ui::ItemStyle::StatusPill) {
      brush->SetColor(toD2DColor(ui::theme::kFillTrack));
      drawShape(rect, it.cornerRadius, false, brush.Get(), nullptr, 0.0f);
      float textLeft = rect.left + 12.0f;
      if (it.hasStatusDot) {
        brush->SetColor(toD2DColor(it.statusDotColor));
        d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rect.left + 18.0f, midY), 4.0f, 4.0f), brush.Get());
        textLeft = rect.left + 28.0f;
      }
      if (!it.label.empty()) {
        const D2D1_RECT_F tr = D2D1::RectF(textLeft, rect.top, rect.right - 10.0f, rect.bottom);
        drawTextAligned(utf8ToWide(it.label), tr, it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_CENTER, it.fg);
      }
      return;
    }

    if (it.style == ui::ItemStyle::TextLabel) {
      drawItemIconAndLabel(it, rect, it.fg);
      return;
    }

    if (it.style == ui::ItemStyle::VoiceIslandMicRow) {
      const ui::Color idleBg = it.selected ? ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x1E) : ui::theme::kTransparent;
      const ui::Color hoverBg = it.selected ? ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x29) : ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x14);
      const ui::Color pressBg = it.selected ? ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x36) : ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x24);
      const ui::Color rowBg = anim
                                  ? lerpColor(lerpColor(idleBg, hoverBg, av.hoverT), pressBg, av.pressT)
                                  : (it.pressed ? pressBg : (it.hovered ? hoverBg : idleBg));
      if (rowBg.a > 0) {
        brush->SetColor(toD2DColor(rowBg));
        drawShape(rect, it.cornerRadius, it.useSquircle, brush.Get(), nullptr, 0.0f);
      }

      float textLeft = rect.left + 16.0f;
      float textRight = rect.right - 16.0f;
      if (it.hasStatusDot) {
        brush->SetColor(toD2DColor(it.statusDotColor));
        d2dContext->FillEllipse(
            D2D1::Ellipse(D2D1::Point2F(rect.left + 18.0f, midY), 4.0f, 4.0f), brush.Get());
        textLeft = rect.left + 32.0f;
      }
      if (!it.trailingIconName.empty()) {
        const ui::Color checkColor = (it.selected && it.trailingIconName == "check")
                                         ? ui::theme::kGreen
                                         : ui::theme::kLabelSecondary;
        drawVectorIcon(it.trailingIconName, rect.right - 22.0f, midY, 18.0f, checkColor);
        textRight = rect.right - 44.0f;
      }
      if (!it.secondaryLabel.empty()) {
        const std::wstring wSec = utf8ToWide(it.secondaryLabel);
        auto* secFmt = getTextFormat(13.5f, false, false);
        const float secW = std::min(140.0f, measureTextWidth(wSec, secFmt) + 8.0f);
        const D2D1_RECT_F sr = D2D1::RectF(
            std::max(textLeft, textRight - secW), rect.top, textRight, rect.bottom);
        drawTextAligned(wSec, sr, 13.5f, false, DWRITE_TEXT_ALIGNMENT_TRAILING, ui::theme::kLabelSecondary);
        textRight = std::max(textLeft + 1.0f, sr.left - 10.0f);
      }
      if (!it.label.empty()) {
        const D2D1_RECT_F tr = D2D1::RectF(textLeft, rect.top, std::max(textLeft + 1.0f, textRight), rect.bottom);
        drawTextAligned(
            utf8ToWide(it.label), tr, it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_LEADING, it.fg);
      }
      return;
    }

    if (it.style == ui::ItemStyle::Toggle) {
      if (anim) {
        const ui::Color rowBg = lerpColor(
            lerpColor(ui::theme::kTransparent, ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x0F), av.hoverT),
            ui::theme::kFillControl, av.pressT);
        if (rowBg.a > 0) {
          brush->SetColor(toD2DColor(rowBg));
          d2dContext->FillRoundedRectangle(D2D1::RoundedRect(rect, it.cornerRadius, it.cornerRadius), brush.Get());
        }
      } else if (it.pressed) {
        brush->SetColor(toD2DColor(ui::theme::kFillControl));
        d2dContext->FillRoundedRectangle(D2D1::RoundedRect(rect, it.cornerRadius, it.cornerRadius), brush.Get());
      } else if (it.hovered) {
        brush->SetColor(toD2DColor(ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x0F)));
        d2dContext->FillRoundedRectangle(D2D1::RoundedRect(rect, it.cornerRadius, it.cornerRadius), brush.Get());
      }

      const float rowH = rect.bottom - rect.top;
      const bool compact = rowH < 48.0f;
      const float swW = compact ? 54.0f : 64.0f;
      const float swH = compact ? 30.0f : 38.0f;
      const float halfH = swH * 0.5f;
      const float knobR = compact ? 12.0f : 16.0f;
      const float knobPad = 3.0f;

      const float swRight = rect.right - 16.0f;
      const float swLeft = swRight - swW;
      const float swTop = midY - halfH;
      const float swBottom = midY + halfH;
      const D2D1_RECT_F swRect = D2D1::RectF(swLeft, swTop, swRight, swBottom);
      brush->SetColor(toD2DColor(it.toggleOn ? ui::theme::kGreen : ui::theme::kFillTrack));
      d2dContext->FillRoundedRectangle(D2D1::RoundedRect(swRect, halfH, halfH), brush.Get());

      const float knobX = it.toggleOn ? (swRight - knobPad - knobR) : (swLeft + knobPad + knobR);
      brush->SetColor(toD2DColor(ui::theme::kLabelPrimary));
      d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knobX, midY), knobR, knobR), brush.Get());

      float textRight = swLeft - 14.0f;
      if (!it.secondaryLabel.empty()) {
        const std::wstring wSec = utf8ToWide(it.secondaryLabel);
        auto* secFmt = getTextFormat(16.0f, false, false);
        const float secW = std::min(220.0f, measureTextWidth(wSec, secFmt) + 6.0f);
        const D2D1_RECT_F sr = D2D1::RectF(std::max(rect.left + 16.0f, textRight - secW), rect.top, textRight, rect.bottom);
        drawTextAligned(wSec, sr, 16.0f, false, DWRITE_TEXT_ALIGNMENT_TRAILING, ui::theme::kLabelSecondary);
        textRight = sr.left - 10.0f;
      }
      if (!it.label.empty()) {
        const ui::Color fg = it.enabled ? it.fg : ui::theme::kLabelDisabled;
        const D2D1_RECT_F tr = D2D1::RectF(rect.left + 16.0f, rect.top, std::max(rect.left + 17.0f, textRight), rect.bottom);
        drawTextAligned(utf8ToWide(it.label), tr, it.fontSize, it.bold, DWRITE_TEXT_ALIGNMENT_LEADING, fg);
      }
      return;
    }

    // Standard interactive controls (Glass, Filled, Plain, Destructive, DestructiveFilled, Key, KeyFunction, Segment)
    const bool applyScale = it.enabled && isScalableStyle(it.style) && it.rect.width < 580.0f;
    const float sc = anim ? av.scale : (it.pressed ? 0.97f : (it.hovered ? 1.03f : 1.0f));
    const bool needsScale = applyScale && (anim ? (std::fabs(sc - 1.0f) > 1e-4f) : (it.pressed || it.hovered));
    D2D1_MATRIX_3X2_F savedTransform{};
    if (needsScale) {
      d2dContext->GetTransform(&savedTransform);
      d2dContext->SetTransform(
          D2D1::Matrix3x2F::Scale(sc, sc, D2D1::Point2F(midX, midY)) * savedTransform);
    }

    auto stateColor = [&](const ui::Color& idle, const ui::Color& hover, const ui::Color& press) {
      if (anim) return lerpColor(lerpColor(idle, hover, av.hoverT), press, av.pressT);
      return it.pressed ? press : (it.hovered ? hover : idle);
    };

    ui::Color fillColor = ui::theme::kTransparent;
    switch (it.style) {
      case ui::ItemStyle::Glass:
        fillColor = stateColor(
            it.bg.a > 0 ? it.bg : ui::theme::kFillControl,
            ui::theme::kFillControlHover,
            ui::theme::kFillControlPressed);
        break;
      case ui::ItemStyle::Filled:
        fillColor = stateColor(
            ui::theme::kAccent,
            ui::Color::rgba(0x24, 0x92, 0xFF, 0xFF),
            ui::Color::rgba(0x00, 0x71, 0xE3, 0xFF));
        break;
      case ui::ItemStyle::Plain:
      case ui::ItemStyle::Destructive:
        fillColor = stateColor(
            ui::theme::kTransparent,
            ui::theme::kFillControl,
            ui::theme::kFillControlHover);
        break;
      case ui::ItemStyle::DestructiveFilled:
        fillColor = stateColor(
            ui::theme::kRed,
            ui::Color::rgba(0xFF, 0x5B, 0x52, 0xFF),
            ui::Color::rgba(0xE0, 0x3A, 0x30, 0xFF));
        break;
      case ui::ItemStyle::Key:
        fillColor = stateColor(
            ui::theme::kFillKey,
            ui::theme::kFillKeyHover,
            ui::theme::kFillKeyPressed);
        break;
      case ui::ItemStyle::KeyFunction:
        fillColor = stateColor(
            ui::theme::kFillKeyFunction,
            ui::theme::kFillControlHover,
            ui::theme::kFillControlPressed);
        break;
      case ui::ItemStyle::Segment:
        fillColor = it.selected ? ui::theme::kFillSegmentActive
                                : stateColor(
                                      ui::theme::kTransparent,
                                      ui::theme::kFillControl,
                                      ui::theme::kFillControlPressed);
        break;
      default:
        fillColor = it.bg;
        break;
    }

    if (fillColor.a > 0) {
      brush->SetColor(toD2DColor(fillColor));
      drawShape(rect, it.cornerRadius, it.useSquircle, brush.Get(), nullptr, 0.0f);
    }

    const bool isInteractiveControl =
        it.kind == domain::ControlKind::Button ||
        it.kind == domain::ControlKind::KeyButton ||
        it.kind == domain::ControlKind::CandidateItem;
    const ui::Color fgColor = (isInteractiveControl && !it.enabled) ? ui::theme::kLabelDisabled : it.fg;
    drawItemIconAndLabel(it, rect, fgColor);

    if (needsScale) {
      d2dContext->SetTransform(savedTransform);
    }
  }

  // Apple Dynamic Island obsidian material with reactive ambient rim.
  void drawDynamicIslandSurface(const D2D1_RECT_F& rect, float r, bool speechDetected, bool waveActive) {
    const float w = rect.right - rect.left;
    const float h = rect.bottom - rect.top;
    if (w <= 2.0f || h <= 2.0f) return;

    const D2D1_RECT_F innerRect = D2D1::RectF(
        rect.left + 1.0f, rect.top + 1.0f, rect.right - 1.0f, rect.bottom - 1.0f);
    const float innerR = std::max(0.0f, r - 1.0f);

    // 1. Soft ambient glow/shadow halo
    if (speechDetected || waveActive) {
      const ui::Color glowCol = speechDetected
                                    ? ui::Color::rgba(0x30, 0xD1, 0x58, 0x38)
                                    : ui::Color::rgba(0x0A, 0x84, 0xFF, 0x2E);
      brush->SetColor(toD2DColor(glowCol));
      drawShape(innerRect, innerR, true, nullptr, brush.Get(), 3.0f);
    } else {
      brush->SetColor(toD2DColor(ui::Color::rgba(0x00, 0x00, 0x00, 0x7A)));
      drawShape(innerRect, innerR, true, nullptr, brush.Get(), 1.5f);
    }

    // 2. Deep obsidian fill (#0A0A0D, alpha 0xF2)
    brush->SetColor(toD2DColor(ui::Color::rgba(0x0A, 0x0A, 0x0D, 0xF2)));
    drawShape(innerRect, innerR, true, brush.Get(), nullptr, 0.0f);

    // 3. Subtle vertical top sheen
    if (auto sheen = makeVerticalGradient(
            innerRect.top,
            innerRect.top + 0.38f * (innerRect.bottom - innerRect.top),
            ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x10),
            ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x00))) {
      drawShape(innerRect, innerR, true, sheen.Get(), nullptr, 0.0f);
    }

    // 4. Crisp specular hairline border
    const D2D1_RECT_F hiRect = D2D1::RectF(
        innerRect.left + 0.5f, innerRect.top + 0.5f,
        innerRect.right - 0.5f, innerRect.bottom - 0.5f);
    const float hiR = std::max(0.0f, innerR - 0.5f);
    if (speechDetected) {
      brush->SetColor(toD2DColor(ui::Color::rgba(0x30, 0xD1, 0x58, 0x8C)));
      drawShape(hiRect, hiR, true, nullptr, brush.Get(), 1.25f);
    } else if (waveActive) {
      brush->SetColor(toD2DColor(ui::Color::rgba(0x0A, 0x84, 0xFF, 0x7A)));
      drawShape(hiRect, hiR, true, nullptr, brush.Get(), 1.25f);
    } else if (auto rim = makeVerticalGradient(
                   hiRect.top,
                   hiRect.bottom,
                   ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x2E),
                   ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x12))) {
      drawShape(hiRect, hiR, true, nullptr, rim.Get(), 1.0f);
    }
  }

  void drawVoiceWaveform(
      const domain::RectF& rect,
      const std::array<float, 7>& bars,
      bool speechDetected) {
    if (!rect.valid()) return;
    constexpr float kBarW = 2.6f;
    constexpr float kGap = 2.1f;
    constexpr float kTotalW = 7.0f * kBarW + 6.0f * kGap;
    const float startX = rect.x + 0.5f * (rect.width - kTotalW);
    const float midY = rect.y + 0.5f * rect.height;
    const float minH = 4.5f;
    const float maxH = std::min(24.0f, rect.height - 16.0f);

    const ui::Color barColor = speechDetected ? ui::theme::kGreen : ui::theme::kAccent;
    brush->SetColor(toD2DColor(barColor));
    for (std::size_t i = 0; i < bars.size(); ++i) {
      const float amp = std::clamp(bars[i], 0.0f, 1.0f);
      const float h = minH + amp * (maxH - minH);
      const float x = startX + static_cast<float>(i) * (kBarW + kGap);
      const D2D1_RECT_F br = D2D1::RectF(x, midY - 0.5f * h, x + kBarW, midY + 0.5f * h);
      d2dContext->FillRoundedRectangle(D2D1::RoundedRect(br, kBarW * 0.5f, kBarW * 0.5f), brush.Get());
    }
  }

  HRESULT drawLayoutToBitmap(
      CachedPanelTarget& target,
      const ui::PanelLayout& layout,
      const std::string& preeditUtf8,
      bool deferToasts,
      const ui::PanelAnimSnapshot* anim = nullptr) {
    const float sx = static_cast<float>(target.width) / std::max(layout.logicalSize.x, 1.0f);
    const float sy = static_cast<float>(target.height) / std::max(layout.logicalSize.y, 1.0f);

    d2dContext->SetTarget(target.d2dBitmap.Get());
    d2dContext->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    d2dContext->BeginDraw();
    d2dContext->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2dContext->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy));

    // Four-layer pseudo-glass panel surface or obsidian Dynamic Island material
    const D2D1_RECT_F panelRect = D2D1::RectF(
        0.0f, 0.0f, layout.logicalSize.x, layout.logicalSize.y);
    if (layout.isDynamicIsland) {
      drawDynamicIslandSurface(panelRect, layout.cornerRadius, layout.voiceSpeechDetected, layout.voiceWaveActive);
    } else {
      const float dragGlow =
          anim ? anim->dragGlowT : (layout.grabbing ? 1.0f : (layout.draggableHover ? 0.65f : 0.0f));
      drawGlassPanel(panelRect, layout.cornerRadius, true, ui::theme::kGlassBase, dragGlow);
    }

    // Header text (Watch clock with tnum, Settings title)
    if (!layout.headerText.empty()) {
      const std::wstring wHeader = utf8ToWide(layout.headerText);
      if (layout.panel == domain::PanelKind::Watch) {
        drawTextAligned(
            wHeader, D2D1::RectF(20.0f, 18.0f, 200.0f, 70.0f),
            44.0f, true, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelPrimary, true);
      } else if (layout.panel == domain::PanelKind::Settings) {
        drawTextAligned(
            wHeader, D2D1::RectF(24.0f, 22.0f, 620.0f, 60.0f),
            28.0f, true, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelPrimary, false);
      } else {
        drawTextAligned(
            wHeader, D2D1::RectF(24.0f, 18.0f, 400.0f, 56.0f),
            20.0f, true, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelPrimary, false);
      }
    }

    // Keyboard preedit text
    if (layout.panel == domain::PanelKind::Keyboard && !preeditUtf8.empty()) {
      const D2D1_RECT_F pr = D2D1::RectF(
          layout.preeditRect.x,
          layout.preeditRect.y,
          layout.preeditRect.right(),
          layout.preeditRect.bottom());
      drawTextAligned(
          utf8ToWide(preeditUtf8), pr,
          22.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelSecondary, false);
    }

    for (const auto& it : layout.items) {
      if (deferToasts && it.style == ui::ItemStyle::Toast) continue;
      drawLayoutItem(it, anim);
    }

    // Dynamic Island overlays: reactive waveform, progress bar, micro status/preview subline
    if (layout.isDynamicIsland) {
      if (layout.voiceWaveActive && layout.voiceWaveRect.valid()) {
        drawVoiceWaveform(layout.voiceWaveRect, layout.voiceWaveBars, layout.voiceSpeechDetected);
      }

      if (layout.voiceProgressBarValue >= 0.0f && layout.voiceProgressRect.valid()) {
        const float pr = 0.5f * layout.voiceProgressRect.height;
        const D2D1_RECT_F trackRect = D2D1::RectF(
            layout.voiceProgressRect.x,
            layout.voiceProgressRect.y,
            layout.voiceProgressRect.right(),
            layout.voiceProgressRect.bottom());
        brush->SetColor(toD2DColor(ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x24)));
        d2dContext->FillRoundedRectangle(D2D1::RoundedRect(trackRect, pr, pr), brush.Get());

        const float frac = std::clamp(layout.voiceProgressBarValue, 0.0f, 1.0f);
        if (frac > 0.005f) {
          const float fillW = std::max(layout.voiceProgressRect.height, layout.voiceProgressRect.width * frac);
          const D2D1_RECT_F fillRect = D2D1::RectF(
              trackRect.left, trackRect.top,
              std::min(trackRect.right, trackRect.left + fillW), trackRect.bottom);
          brush->SetColor(toD2DColor(ui::theme::kAccent));
          d2dContext->FillRoundedRectangle(D2D1::RoundedRect(fillRect, pr, pr), brush.Get());
        }

        if (!layout.voiceSublineUtf8.empty() && layout.voiceSublineRect.valid()) {
          const D2D1_RECT_F sr = D2D1::RectF(
              layout.voiceProgressRect.right() + 10.0f,
              layout.voiceSublineRect.y,
              layout.voiceSublineRect.right(),
              layout.voiceSublineRect.bottom());
          drawTextAligned(
              utf8ToWide(layout.voiceSublineUtf8), sr,
              12.5f, false, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelSecondary, true);
        }
      } else if (!layout.voiceSublineUtf8.empty() && layout.voiceSublineRect.valid()) {
        const ui::Color subColor = layout.statusIsError
                                       ? ui::theme::kOrange
                                       : (layout.voiceSpeechDetected
                                              ? ui::theme::kGreen
                                              : ui::theme::kLabelSecondary);
        const D2D1_RECT_F sr = D2D1::RectF(
            layout.voiceSublineRect.x,
            layout.voiceSublineRect.y,
            layout.voiceSublineRect.right(),
            layout.voiceSublineRect.bottom());
        drawTextAligned(
            utf8ToWide(layout.voiceSublineUtf8), sr,
            13.5f, false, DWRITE_TEXT_ALIGNMENT_CENTER, subColor, false);
      }
    }

    // VRC Chatbox draft text (drawn after layout.items so it sits cleanly on top of the GroupCard)
    if (layout.panel == domain::PanelKind::Keyboard && layout.vrcDraftRect.valid()) {
      const D2D1_RECT_F dr = D2D1::RectF(
          layout.vrcDraftRect.x,
          layout.vrcDraftRect.y,
          layout.vrcDraftRect.right(),
          layout.vrcDraftRect.bottom());
      if (!layout.vrcDraftDisplayUtf8.empty()) {
        drawTextAligned(
            utf8ToWide(layout.vrcDraftDisplayUtf8), dr,
            20.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelPrimary, false);
      } else if (!layout.vrcDraftPlaceholderUtf8.empty()) {
        drawTextAligned(
            utf8ToWide(layout.vrcDraftPlaceholderUtf8), dr,
            17.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelTertiary, false);
      }
    }

    // Settings footer status
    if (layout.panel == domain::PanelKind::Settings && !layout.statusText.empty()) {
      const std::wstring ws = utf8ToWide(layout.statusText);
      if (layout.statusIsError) {
        drawVectorIcon("triangle-alert", 33.0f, 417.0f, 18.0f, ui::theme::kOrange);
        drawTextAligned(
            ws, D2D1::RectF(50.0f, 396.0f, 696.0f, 438.0f),
            16.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelPrimary, false);
      } else {
        brush->SetColor(toD2DColor(ui::theme::kGreen));
        d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(32.0f, 417.0f), 4.0f, 4.0f), brush.Get());
        drawTextAligned(
            ws, D2D1::RectF(46.0f, 396.0f, 696.0f, 438.0f),
            16.0f, false, DWRITE_TEXT_ALIGNMENT_LEADING, ui::theme::kLabelSecondary, false);
      }
    }

    d2dContext->SetTransform(D2D1::Matrix3x2F::Identity());
    const HRESULT hr = d2dContext->EndDraw();
    d2dContext->SetTarget(nullptr);
    return hr;
  }
};

D3D11Renderer::D3D11Renderer() : impl_(std::make_unique<Impl>()) {}
D3D11Renderer::~D3D11Renderer() { shutdown(); }

domain::VoidResult D3D11Renderer::initialize(std::optional<std::int32_t> adapterIndex) {
  shutdown();

  HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&impl_->dxgiFactory));
  if (FAILED(hr)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.factory_failed", hr);
  }

  ComPtr<IDXGIAdapter> adapter;
  D3D_DRIVER_TYPE driverType = D3D_DRIVER_TYPE_HARDWARE;
  if (adapterIndex && *adapterIndex >= 0) {
    if (SUCCEEDED(impl_->dxgiFactory->EnumAdapters(static_cast<UINT>(*adapterIndex), &adapter))) {
      driverType = D3D_DRIVER_TYPE_UNKNOWN;
    }
  }
  if (adapter) {
    DXGI_ADAPTER_DESC ad{};
    if (SUCCEEDED(adapter->GetDesc(&ad))) {
      std::memcpy(&impl_->luid, &ad.AdapterLuid, sizeof(impl_->luid));
    }
  }

  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
  flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
  const D3D_FEATURE_LEVEL levels[] = {
      D3D_FEATURE_LEVEL_11_1,
      D3D_FEATURE_LEVEL_11_0,
  };
  D3D_FEATURE_LEVEL chosen{};
  hr = D3D11CreateDevice(
      adapter.Get(), driverType, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
      &impl_->device, &chosen, &impl_->context);
#ifdef _DEBUG
  if (FAILED(hr)) {
    flags &= ~D3D11_CREATE_DEVICE_DEBUG;
    hr = D3D11CreateDevice(
        adapter.Get(), driverType, nullptr, flags, levels, 2, D3D11_SDK_VERSION,
        &impl_->device, &chosen, &impl_->context);
  }
#endif
  if (FAILED(hr)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.device_failed", hr);
  }

  if (impl_->luid == 0) {
    ComPtr<IDXGIDevice> dxgiDev;
    if (SUCCEEDED(impl_->device.As(&dxgiDev))) {
      ComPtr<IDXGIAdapter> curAdapter;
      if (SUCCEEDED(dxgiDev->GetAdapter(&curAdapter))) {
        DXGI_ADAPTER_DESC ad{};
        if (SUCCEEDED(curAdapter->GetDesc(&ad))) {
          std::memcpy(&impl_->luid, &ad.AdapterLuid, sizeof(impl_->luid));
        }
      }
    }
  }

  D2D1_FACTORY_OPTIONS fo{};
  hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo,
                         reinterpret_cast<void**>(impl_->d2dFactory.GetAddressOf()));
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.factory_failed", hr);
  }

  ComPtr<IDXGIDevice> dxgiDev;
  impl_->device.As(&dxgiDev);
  hr = impl_->d2dFactory->CreateDevice(dxgiDev.Get(), &impl_->d2dDevice);
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.device_failed", hr);
  }
  hr = impl_->d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &impl_->d2dContext);
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.context_failed", hr);
  }
  hr = impl_->d2dContext->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &impl_->brush);
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.brush_failed", hr);
  }

  D2D1_STROKE_STYLE_PROPERTIES ssp = D2D1::StrokeStyleProperties(
      D2D1_CAP_STYLE_ROUND,
      D2D1_CAP_STYLE_ROUND,
      D2D1_CAP_STYLE_ROUND,
      D2D1_LINE_JOIN_ROUND);
  hr = impl_->d2dFactory->CreateStrokeStyle(&ssp, nullptr, 0, &impl_->roundStrokeStyle);
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.stroke_style_failed", hr);
  }

  hr = DWriteCreateFactory(
      DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
      reinterpret_cast<IUnknown**>(impl_->dwriteFactory2.GetAddressOf()));
  if (SUCCEEDED(hr) && impl_->dwriteFactory2) {
    impl_->dwriteFactory2.As(&impl_->dwriteFactory);
  } else {
    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(impl_->dwriteFactory.GetAddressOf()));
  }
  if (FAILED(hr) || !impl_->dwriteFactory) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "dwrite.factory_failed", hr);
  }
  impl_->initTypographyResources();

  ComPtr<ID3DBlob> vsBlob, psBlob, errBlob;
  if (FAILED(D3DCompile(kFullscreenVs, std::strlen(kFullscreenVs), "blit_vs", nullptr, nullptr,
                        "main", "vs_5_0", 0, 0, &vsBlob, &errBlob)) ||
      FAILED(impl_->device->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(),
                                               nullptr, &impl_->blitVs))) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.vs_compile_failed");
  }
  if (FAILED(D3DCompile(kBlitPs, std::strlen(kBlitPs), "blit_ps", nullptr, nullptr,
                        "main", "ps_5_0", 0, 0, &psBlob, &errBlob)) ||
      FAILED(impl_->device->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(),
                                              nullptr, &impl_->blitPs))) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.ps_compile_failed");
  }

  D3D11_SAMPLER_DESC sd{};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  hr = impl_->device->CreateSamplerState(&sd, &impl_->sampler);
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.sampler_failed", hr);
  }

  D3D11_BUFFER_DESC cbd{};
  cbd.ByteWidth = sizeof(BlitParams);
  cbd.Usage = D3D11_USAGE_DYNAMIC;
  cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  hr = impl_->device->CreateBuffer(&cbd, nullptr, &impl_->psParams);
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.cbuffer_failed", hr);
  }

  D3D11_BLEND_DESC bd{};
  bd.RenderTarget[0].BlendEnable = TRUE;
  bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
  bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
  bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  hr = impl_->device->CreateBlendState(&bd, &impl_->premulBlendState);
  if (FAILED(hr)) {
    shutdown();
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.blend_state_failed", hr);
  }

  // Optional GPU queries (failure disables GPU timing stats only, never blocks rendering).
  for (auto& q : impl_->queries) {
    D3D11_QUERY_DESC qd{};
    qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
    if (FAILED(impl_->device->CreateQuery(&qd, &q.disjoint))) {
      q = {};
      continue;
    }
    qd.Query = D3D11_QUERY_TIMESTAMP;
    if (FAILED(impl_->device->CreateQuery(&qd, &q.start)) ||
        FAILED(impl_->device->CreateQuery(&qd, &q.end))) {
      q = {};
    }
  }

  deviceEpoch_ = domain::DeviceEpoch{nextEpoch_++};
  impl_->clearSourceCache();
  return domain::okVoid();
}

void D3D11Renderer::shutdown() {
  if (!impl_) return;
  impl_->clearSourceCache();
  impl_->iconGeoCache.clear();
  impl_->squircleCache.clear();
  impl_->textFormatCache.clear();
  impl_->queries = {};
  impl_->sourceSrv.Reset();
  impl_->sourceCopyTex.Reset();
  impl_->uiTargets = {};
  impl_->desktopOutput = {};
  impl_->testCardTarget = {};
  impl_->pointerIdleTarget = {};
  impl_->pointerPressedTarget = {};
  impl_->premulBlendState.Reset();
  impl_->psParams.Reset();
  impl_->sampler.Reset();
  impl_->blitPs.Reset();
  impl_->blitVs.Reset();
  impl_->roundStrokeStyle.Reset();
  impl_->brush.Reset();
  impl_->tabularTypography.Reset();
  impl_->fontFallback.Reset();
  impl_->dwriteFactory2.Reset();
  impl_->dwriteFactory.Reset();
  impl_->d2dContext.Reset();
  impl_->d2dDevice.Reset();
  impl_->d2dFactory.Reset();
  impl_->context.Reset();
  impl_->device.Reset();
  impl_->dxgiFactory.Reset();
  impl_->hasSegoeVarDisplay = false;
  impl_->hasSegoeVarText = false;
  impl_->luid = 0;
}

bool D3D11Renderer::isHealthy() const {
  return impl_ && impl_->device && impl_->context && impl_->d2dContext;
}

bool D3D11Renderer::checkDeviceRemoved(std::int32_t& outReason) const {
  if (!impl_ || !impl_->device) return true;
  const HRESULT hr = impl_->device->GetDeviceRemovedReason();
  outReason = static_cast<std::int32_t>(hr);
  return FAILED(hr);
}

std::uint64_t D3D11Renderer::adapterLuid() const {
  return impl_ ? impl_->luid : 0;
}

ID3D11Device* D3D11Renderer::d3dDevice() const {
  return impl_ ? impl_->device.Get() : nullptr;
}

ID3D11DeviceContext* D3D11Renderer::d3dContext() const {
  return impl_ ? impl_->context.Get() : nullptr;
}

void D3D11Renderer::invalidateDesktopSourceCache() {
  if (impl_) impl_->clearSourceCache();
}

bool D3D11Renderer::hasValidDesktopCache(domain::SourceEpoch expectedEpoch) const {
  return impl_ && impl_->sourceCacheValid && impl_->sourceSrv &&
         impl_->cachedDeviceEpoch == deviceEpoch_ &&
         impl_->cachedSourceEpoch == expectedEpoch;
}

std::uint64_t D3D11Renderer::desktopCacheFrameId() const {
  return (impl_ && impl_->sourceCacheValid) ? impl_->cachedFrameId.value : 0;
}

domain::Result<RenderSurface, domain::Error> D3D11Renderer::renderLayout(
    app::OverlaySlot slot,
    const ui::PanelLayout& layout,
    std::uint32_t targetWidthPx,
    std::uint32_t targetHeightPx,
    const std::string& preeditUtf8,
    const ui::PanelAnimSnapshot* anim) {
  if (!isHealthy()) return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.not_ready");
  const auto slotIdx = static_cast<std::size_t>(slot);
  if (slotIdx >= impl_->uiTargets.size()) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.invalid_slot");
  }
  auto& target = impl_->uiTargets[slotIdx];
  if (!impl_->ensureTarget(target, targetWidthPx, targetHeightPx, true)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.target_alloc_failed");
  }
  const HRESULT hr = impl_->drawLayoutToBitmap(target, layout, preeditUtf8, false, anim);
  if (FAILED(hr)) {
    if (hr == D2DERR_RECREATE_TARGET) {
      target = {};
      return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.recreate_target", hr,
                                domain::RecoveryKind::RebuildResource);
    }
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.end_draw_failed", hr);
  }
  return RenderSurface{target.texture.Get(), target.width, target.height};
}

domain::Result<RenderSurface, domain::Error> D3D11Renderer::renderTestCard(
    std::uint32_t widthPx, std::uint32_t heightPx, std::uint64_t frameIndex) {
  if (!isHealthy()) return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.not_ready");
  if (!impl_->ensureTarget(impl_->testCardTarget, widthPx, heightPx, true)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.testcard_alloc_failed");
  }

  auto& ctx = impl_->d2dContext;
  auto& b = impl_->brush;
  const float w = static_cast<float>(widthPx);
  const float h = static_cast<float>(heightPx);
  const float hw = w * 0.5f;
  const float hh = h * 0.5f;

  ctx->SetTarget(impl_->testCardTarget.d2dBitmap.Get());
  ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  ctx->BeginDraw();

  b->SetColor(D2D1::ColorF(0.82f, 0.22f, 0.22f, 1.0f));
  ctx->FillRectangle(D2D1::RectF(0, 0, hw, hh), b.Get());
  b->SetColor(D2D1::ColorF(0.18f, 0.68f, 0.34f, 1.0f));
  ctx->FillRectangle(D2D1::RectF(hw, 0, w, hh), b.Get());
  b->SetColor(D2D1::ColorF(0.18f, 0.38f, 0.85f, 1.0f));
  ctx->FillRectangle(D2D1::RectF(0, hh, hw, h), b.Get());
  b->SetColor(D2D1::ColorF(0.88f, 0.72f, 0.16f, 1.0f));
  ctx->FillRectangle(D2D1::RectF(hw, hh, w, h), b.Get());

  b->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 1.0f));
  ctx->DrawLine(D2D1::Point2F(hw - 48, hh), D2D1::Point2F(hw + 48, hh), b.Get(), 4.0f);
  ctx->DrawLine(D2D1::Point2F(hw, hh - 48), D2D1::Point2F(hw, hh + 48), b.Get(), 4.0f);

  if (auto* fmt = impl_->getTextFormat(36.0f, true, true)) {
    ctx->DrawText(L"A 左上", 4, fmt, D2D1::RectF(0, 0, hw, hh), b.Get());
    ctx->DrawText(L"B 右上", 4, fmt, D2D1::RectF(hw, 0, w, hh), b.Get());
    ctx->DrawText(L"C 左下", 4, fmt, D2D1::RectF(0, hh, hw, h), b.Get());
    b->SetColor(D2D1::ColorF(0.05f, 0.08f, 0.12f, 1.0f));
    ctx->DrawText(L"D 右下", 4, fmt, D2D1::RectF(hw, hh, w, h), b.Get());

    const std::wstring centerText = L"WristDesk P0-A  #" + std::to_wstring(frameIndex);
    b->SetColor(D2D1::ColorF(0.04f, 0.07f, 0.12f, 0.85f));
    ctx->FillRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(hw - 220, hh - 32, hw + 220, hh + 32), 12, 12), b.Get());
    b->SetColor(toD2DColor(ui::theme::kAccent));
    ctx->DrawText(centerText.c_str(), static_cast<UINT32>(centerText.size()), fmt,
                  D2D1::RectF(hw - 220, hh - 32, hw + 220, hh + 32), b.Get());
  }

  const HRESULT hr = ctx->EndDraw();
  ctx->SetTarget(nullptr);
  if (FAILED(hr)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.testcard_end_draw_failed", hr);
  }
  return RenderSurface{impl_->testCardTarget.texture.Get(), widthPx, heightPx};
}

// VR pointer dot texture (32x32, spec §6.12).
domain::Result<RenderSurface, domain::Error> D3D11Renderer::renderPointerTexture(bool pressed) {
  if (!isHealthy()) return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.not_ready");
  auto& slot = pressed ? impl_->pointerPressedTarget : impl_->pointerIdleTarget;
  if (slot.texture) {
    return RenderSurface{slot.texture.Get(), slot.width, slot.height};
  }
  if (!impl_->ensureTarget(slot, 32, 32, true)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.pointer_alloc_failed");
  }

  auto& ctx = impl_->d2dContext;
  auto& b = impl_->brush;
  ctx->SetTarget(slot.d2dBitmap.Get());
  ctx->BeginDraw();
  ctx->Clear(D2D1::ColorF(0, 0, 0, 0));

  const float radius = pressed ? 5.0f : 7.0f;
  const float strokeW = pressed ? 1.2f : 1.5f;
  const D2D1_ELLIPSE dot = D2D1::Ellipse(D2D1::Point2F(16.0f, 16.0f), radius, radius);
  b->SetColor(toD2DColor(pressed ? ui::theme::kAccent : ui::Color::rgba(0xFF, 0xFF, 0xFF, 217)));
  ctx->FillEllipse(dot, b.Get());
  b->SetColor(toD2DColor(ui::Color::rgba(0x00, 0x00, 0x00, 102)));
  ctx->DrawEllipse(dot, b.Get(), strokeW);

  const HRESULT hr = ctx->EndDraw();
  ctx->SetTarget(nullptr);
  if (FAILED(hr)) {
    slot = {};
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.pointer_end_draw_failed", hr);
  }
  return RenderSurface{slot.texture.Get(), 32, 32};
}

std::optional<double> D3D11Renderer::pollLastGpuComposeMs() {
  if (!impl_ || !impl_->context) return std::nullopt;
  auto& q = impl_->queries[impl_->queryReadIdx];
  if (!q.inFlight || !q.disjoint || !q.start || !q.end) return std::nullopt;

  D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disj{};
  if (impl_->context->GetData(q.disjoint.Get(), &disj, sizeof(disj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
    return std::nullopt;
  }
  UINT64 tsStart = 0, tsEnd = 0;
  if (impl_->context->GetData(q.start.Get(), &tsStart, sizeof(tsStart), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
      impl_->context->GetData(q.end.Get(), &tsEnd, sizeof(tsEnd), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
    return std::nullopt;
  }
  q.inFlight = false;
  impl_->queryReadIdx = (impl_->queryReadIdx + 1) % impl_->queries.size();
  if (disj.Disjoint || disj.Frequency == 0 || tsEnd < tsStart) return std::nullopt;
  return static_cast<double>(tsEnd - tsStart) * 1000.0 / static_cast<double>(disj.Frequency);
}

domain::Result<RenderSurface, domain::Error> D3D11Renderer::composeDesktop(
    const app::FrameLease* latestFrame,
    domain::SourceEpoch expectedSourceEpoch,
    const ui::PanelLayout& layout,
    std::uint32_t outputWidthPx,
    std::uint32_t outputHeightPx,
    bool sourceLost,
    std::optional<double>& outGpuComposeMs,
    const ui::PanelAnimSnapshot* anim) {
  if (!isHealthy()) return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.not_ready");

  outGpuComposeMs = pollLastGpuComposeMs();

  if (sourceLost) {
    impl_->clearSourceCache();
  }

  // Begin GPU query BEFORE source texture copy so timing reflects total GPU cost (fixes Q03 & Q04!).
  auto& q = impl_->queries[impl_->queryWriteIdx];
  const bool recordQuery = !q.inFlight && q.disjoint && q.start && q.end;
  if (recordQuery) {
    impl_->context->Begin(q.disjoint.Get());
    impl_->context->End(q.start.Get());
  }
  struct QueryScopeGuard {
    ID3D11DeviceContext* ctx;
    GpuQuerySlot& slot;
    std::size_t& writeIdx;
    std::size_t size;
    bool active;
    ~QueryScopeGuard() {
      if (active && ctx && slot.disjoint && slot.end) {
        ctx->End(slot.end.Get());
        ctx->End(slot.disjoint.Get());
        slot.inFlight = true;
        writeIdx = (writeIdx + 1) % size;
      }
    }
  } queryGuard{impl_->context.Get(), q, impl_->queryWriteIdx, impl_->queries.size(), recordQuery};

  // Update persistent GPU source cache ONLY if latestFrame matches expectedSourceEpoch (fixes B02/B07!).
  if (latestFrame && latestFrame->nativeSurface && !sourceLost &&
      latestFrame->sourceEpoch == expectedSourceEpoch) {
    auto* srcTex = static_cast<ID3D11Texture2D*>(latestFrame->nativeSurface);
    D3D11_TEXTURE2D_DESC sd{};
    srcTex->GetDesc(&sd);

    if (!impl_->sourceCopyTex || impl_->sourceCopyW != sd.Width ||
        impl_->sourceCopyH != sd.Height || impl_->sourceCopyFmt != sd.Format) {
      impl_->clearSourceCache();
      impl_->sourceSrv.Reset();
      impl_->sourceCopyTex.Reset();
      D3D11_TEXTURE2D_DESC cd = sd;
      cd.Usage = D3D11_USAGE_DEFAULT;
      cd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
      cd.CPUAccessFlags = 0;
      cd.MiscFlags = 0;
      HRESULT hr = impl_->device->CreateTexture2D(&cd, nullptr, &impl_->sourceCopyTex);
      if (FAILED(hr)) {
        return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.source_cache_alloc_failed", hr);
      }
      hr = impl_->device->CreateShaderResourceView(impl_->sourceCopyTex.Get(), nullptr, &impl_->sourceSrv);
      if (FAILED(hr)) {
        impl_->sourceCopyTex.Reset();
        return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.source_srv_failed", hr);
      }
      impl_->sourceCopyW = sd.Width;
      impl_->sourceCopyH = sd.Height;
      impl_->sourceCopyFmt = sd.Format;
    }

    const std::uint32_t validW = std::min(latestFrame->width > 0 ? latestFrame->width : sd.Width, sd.Width);
    const std::uint32_t validH = std::min(latestFrame->height > 0 ? latestFrame->height : sd.Height, sd.Height);
    D3D11_BOX box{0, 0, 0, validW, validH, 1};
    impl_->context->CopySubresourceRegion(impl_->sourceCopyTex.Get(), 0, 0, 0, 0, srcTex, 0, &box);
    impl_->sourceCacheValid = true;
    impl_->cachedContentW = validW;
    impl_->cachedContentH = validH;
    impl_->cachedDeviceEpoch = deviceEpoch_;
    impl_->cachedSourceEpoch = expectedSourceEpoch;
    impl_->cachedFrameId = latestFrame->frameId;
    impl_->cachedIsHdr = latestFrame->isHdr;
  }

  auto& out = impl_->desktopOutput[impl_->desktopWriteIdx];
  impl_->desktopWriteIdx = (impl_->desktopWriteIdx + 1) % impl_->desktopOutput.size();
  if (!impl_->ensureTarget(out, outputWidthPx, outputHeightPx, true)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.desktop_out_alloc_failed");
  }

  const bool canSampleCached =
      !sourceLost && impl_->sourceCacheValid && impl_->sourceSrv &&
      impl_->cachedDeviceEpoch == deviceEpoch_ &&
      impl_->cachedSourceEpoch == expectedSourceEpoch;

  // Defer Toasts so they render above the live desktop video pass.
  const HRESULT chromeHr = impl_->drawLayoutToBitmap(out, layout, {}, true, anim);
  if (FAILED(chromeHr)) {
    return domain::Error::make(domain::ErrorDomain::Graphics, "d2d.chrome_end_draw_failed", chromeHr);
  }

  const float sx = static_cast<float>(out.width) / std::max(layout.logicalSize.x, 1.0f);
  const float sy = static_cast<float>(out.height) / std::max(layout.logicalSize.y, 1.0f);
  const float contentRadLogical = layout.contentCornerRadius > 0.0f ? layout.contentCornerRadius : 14.0f;

  if (canSampleCached) {
    const float vpW = std::max(1.0f, layout.contentRect.width * sx);
    const float vpH = std::max(1.0f, layout.contentRect.height * sy);
    const D3D11_VIEWPORT vp{
        layout.contentRect.x * sx,
        layout.contentRect.y * sy,
        vpW,
        vpH,
        0.0f, 1.0f,
    };

    const float uvScaleX = (impl_->sourceCopyW > 0 && impl_->cachedContentW > 0)
                               ? std::clamp(static_cast<float>(impl_->cachedContentW) /
                                                static_cast<float>(impl_->sourceCopyW), 0.0f, 1.0f)
                               : 1.0f;
    const float uvScaleY = (impl_->sourceCopyH > 0 && impl_->cachedContentH > 0)
                               ? std::clamp(static_cast<float>(impl_->cachedContentH) /
                                                static_cast<float>(impl_->sourceCopyH), 0.0f, 1.0f)
                               : 1.0f;
    D3D11_MAPPED_SUBRESOURCE mapped{};
    const HRESULT mapHr =
        impl_->context->Map(impl_->psParams.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
    if (FAILED(mapHr) || !mapped.pData) {
      return domain::Error::make(domain::ErrorDomain::Graphics, "d3d.cbuffer_map_failed", mapHr);
    }
    const BlitParams params{
        impl_->cachedIsHdr ? 1.0f : 0.0f,
        uvScaleX,
        uvScaleY,
        contentRadLogical * std::min(sx, sy),
        vpW,
        vpH,
        0.0f,
        0.0f,
    };
    std::memcpy(mapped.pData, &params, sizeof(params));
    impl_->context->Unmap(impl_->psParams.Get(), 0);

    ID3D11RenderTargetView* rtv = out.rtv.Get();
    ID3D11ShaderResourceView* srv = impl_->sourceSrv.Get();
    ID3D11SamplerState* samp = impl_->sampler.Get();
    ID3D11Buffer* cb = impl_->psParams.Get();

    impl_->context->OMSetRenderTargets(1, &rtv, nullptr);
    impl_->context->OMSetBlendState(impl_->premulBlendState.Get(), nullptr, 0xffffffff);
    impl_->context->RSSetViewports(1, &vp);
    impl_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    impl_->context->IASetInputLayout(nullptr);
    impl_->context->VSSetShader(impl_->blitVs.Get(), nullptr, 0);
    impl_->context->PSSetShader(impl_->blitPs.Get(), nullptr, 0);
    impl_->context->PSSetShaderResources(0, 1, &srv);
    impl_->context->PSSetSamplers(0, 1, &samp);
    impl_->context->PSSetConstantBuffers(0, 1, &cb);
    impl_->context->Draw(3, 0);

    impl_->context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ID3D11ShaderResourceView* nullSrv = nullptr;
    ID3D11RenderTargetView* nullRtv = nullptr;
    impl_->context->PSSetShaderResources(0, 1, &nullSrv);
    impl_->context->OMSetRenderTargets(1, &nullRtv, nullptr);
  }

  // Overlay pass: placeholder (when !canSampleCached), subtle 1px content border, and deferred Toasts.
  impl_->d2dContext->SetTarget(out.d2dBitmap.Get());
  impl_->d2dContext->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  impl_->d2dContext->BeginDraw();
  impl_->d2dContext->SetTransform(D2D1::Matrix3x2F::Scale(sx, sy));

  const D2D1_RECT_F cr = D2D1::RectF(
      layout.contentRect.x, layout.contentRect.y,
      layout.contentRect.right(), layout.contentRect.bottom());

  if (!canSampleCached) {
    impl_->brush->SetColor(toD2DColor(ui::theme::kContentPlaceholderBg));
    impl_->d2dContext->FillRoundedRectangle(D2D1::RoundedRect(cr, contentRadLogical, contentRadLogical), impl_->brush.Get());
    const float midX = 0.5f * (cr.left + cr.right);
    const float midY = 0.5f * (cr.top + cr.bottom);
    const std::wstring msg = utf8ToWide(sourceLost ? "显示器已断开，请重新选择" : "正在准备桌面画面...");
    if (sourceLost) {
      impl_->drawVectorIcon("triangle-alert", midX, midY - 26.0f, 36.0f, ui::theme::kOrange);
      impl_->drawTextAligned(
          msg, D2D1::RectF(cr.left + 24.0f, midY + 4.0f, cr.right - 24.0f, midY + 52.0f),
          28.0f, true, DWRITE_TEXT_ALIGNMENT_CENTER, ui::theme::kLabelPrimary);
    } else {
      impl_->drawTextAligned(
          msg, cr, 28.0f, true, DWRITE_TEXT_ALIGNMENT_CENTER, ui::theme::kLabelSecondary);
    }
  }

  // Subtle 1px inner border around desktop content region (r=14)
  if (layout.contentRect.valid()) {
    const float dragGlow =
        anim ? anim->dragGlowT : (layout.grabbing ? 1.0f : (layout.draggableHover ? 0.65f : 0.0f));
    const D2D1_RECT_F br = D2D1::RectF(cr.left + 0.5f, cr.top + 0.5f, cr.right - 0.5f, cr.bottom - 0.5f);
    const ui::Color borderCol =
        (dragGlow > 0.005f)
            ? lerpColor(
                  ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x14),
                  ui::Color::rgba(0x4D, 0xB2, 0xFF, static_cast<std::uint8_t>(std::lround(255.0f * 0.30f * std::clamp(dragGlow, 0.0f, 1.0f)))),
                  std::clamp(dragGlow, 0.0f, 1.0f))
            : ui::Color::rgba(0xFF, 0xFF, 0xFF, 0x14);
    impl_->brush->SetColor(toD2DColor(borderCol));
    impl_->d2dContext->DrawRoundedRectangle(
        D2D1::RoundedRect(br, std::max(0.0f, contentRadLogical - 0.5f), std::max(0.0f, contentRadLogical - 0.5f)),
        impl_->brush.Get(), 1.0f);
  }

  // Deferred Toasts rendered cleanly ABOVE live desktop video
  for (const auto& it : layout.items) {
    if (it.style == ui::ItemStyle::Toast) {
      impl_->drawLayoutItem(it, anim);
    }
  }

  impl_->d2dContext->SetTransform(D2D1::Matrix3x2F::Identity());
  const HRESULT ovHr = impl_->d2dContext->EndDraw();
  impl_->d2dContext->SetTarget(nullptr);
  if (FAILED(ovHr)) {
    return domain::Error::make(
        domain::ErrorDomain::Graphics,
        canSampleCached ? "d2d.overlay_end_draw_failed" : "d2d.placeholder_end_draw_failed",
        ovHr);
  }

  return RenderSurface{out.texture.Get(), out.width, out.height};
}

}  // namespace wd::platform
