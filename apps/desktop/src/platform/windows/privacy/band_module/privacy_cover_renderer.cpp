/*
 * @Author: DI JUNKUN
 * @Date: 2026-09-11
 * Copyright (c) 2026 by DI JUNKUN, All Rights Reserved.
 */

#include "privacy_cover_renderer.h"

#include <algorithm>
#include <array>

namespace crossdesk {
namespace {

constexpr size_t kBrandLine = 0;

struct PaintResources {
  HDC dc;
  int saved;
  HICON logo = nullptr;
  HBRUSH key_fill = nullptr;
  HPEN key_border = nullptr;
  std::array<HFONT, 1> fonts{};
  ~PaintResources() {
    // Deselect every owned GDI object before releasing it.
    if (saved) RestoreDC(dc, saved);
    for (auto font : fonts)
      if (font) DeleteObject(font);
    if (logo) DestroyIcon(logo);
    if (key_fill) DeleteObject(key_fill);
    if (key_border) DeleteObject(key_border);
  }
};

bool Select(HDC dc, HGDIOBJ object) {
  const auto previous = SelectObject(dc, object);
  return previous && previous != HGDI_ERROR;
}

}  // namespace

bool DrawPrivacyCover(HDC dc, const RECT& rect, UINT dpi, HINSTANCE module,
                      PrivacyCoverStyle style) {
  if (!FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH))))
    return false;
  const int width = rect.right - rect.left;
  const int height = rect.bottom - rect.top;
  if (width <= 0 || height <= 0) return false;
  if (style == PrivacyCoverStyle::black) return true;
  // Scale with the monitor DPI, shrinking the whole group on small displays.
  // All coordinates remain in the owning window's physical-pixel context.
  const double scale = (std::min)({dpi / 96.0, width / 960.0, height / 280.0});
  const auto px = [scale](int value) {
    return (std::max)(1, static_cast<int>(value * scale + 0.5));
  };
  const int margin = px(32);
  const int text_width = px(420);
  PaintResources resources{dc, SaveDC(dc)};
  if (!resources.saved || !SetBkMode(dc, TRANSPARENT)) return false;

  struct Line {
    const wchar_t* text;
    int size;
    int weight;
    COLORREF color;
    RECT bounds{};
  };
  std::array<Line, 1> lines{{
      {L" CrossDesk 远程控制中", 29, FW_SEMIBOLD, RGB(255, 255, 255)},
  }};
  constexpr UINT brand_flags = DT_LEFT | DT_SINGLELINE | DT_NOPREFIX;
  for (size_t i = 0; i < lines.size(); ++i) {
    auto& line = lines[i];
    resources.fonts[i] =
        CreateFontW(-px(line.size), 0, 0, 0, line.weight, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!resources.fonts[i] || !Select(dc, resources.fonts[i])) return false;
    line.bounds = {0, 0, text_width, 0};
    if (!DrawTextW(dc, line.text, -1, &line.bounds,
                   brand_flags | DT_CALCRECT) ||
        line.bounds.right > text_width)
      return false;
  }
  // Keep the logo and status text side by side, aligned along their bottom edge.
  const int logo_size = px(60);
  const int brand_gap = px(8);
  const int brand_width = logo_size + brand_gap +
      static_cast<int>(lines[kBrandLine].bounds.right);
  const int brand_height = (std::max)(logo_size,
      static_cast<int>(lines[kBrandLine].bounds.bottom));
  if (logo_size <= 0 ||
      brand_height + 2 * margin > height ||
      brand_width + 2 * margin > width)
    return false;
  resources.logo = static_cast<HICON>(LoadImageW(
      module, L"IDI_CROSSDESK_LOGO", IMAGE_ICON, logo_size, logo_size, 0));
  if (!resources.logo) return false;
  const int brand_left = rect.left + margin;
  // Keep the corner branding fixed while privacy is active.
  const int brand_bottom = rect.bottom - margin;
  if (!DrawIconEx(dc, brand_left, brand_bottom - logo_size,
                  resources.logo, logo_size,
                  logo_size, 0, nullptr, DI_NORMAL))
    return false;
  const int brand_text_left = brand_left + logo_size + brand_gap;
  const auto& brand = lines[kBrandLine];
  if (!Select(dc, resources.fonts[kBrandLine])) return false;
  RECT brand_bounds{brand_text_left, brand_bottom - brand.bounds.bottom,
                    brand_text_left + brand.bounds.right, brand_bottom};
  SetTextColor(dc, brand.color);
  if (!DrawTextW(dc, brand.text, -1, &brand_bounds, brand_flags)) return false;
  return true;
}

}  // namespace crossdesk
