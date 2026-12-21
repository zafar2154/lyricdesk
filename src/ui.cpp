// The main window: now playing, synced lyrics and settings. Drawn with Direct2D in software, like the overlay.
// It only exists while it is open: closing it frees every bitmap, text layout and buffer it used.
#include "app.h"
#include "media.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>

void OpenDrawer(bool open);
void ComposeDrawer();

namespace {

typedef D2D1_RECT_F RectF;
const wchar_t* kClass = L"LyricDeskWindow";
const wchar_t* kUi = L"Segoe UI Variable Display";
const float kBar = 40;  // title bar height (DIP)
enum { TIMER_ANIM = 1 };
const UINT WM_UI_CLOSE = WM_APP + 100;  // closes only the main window (WM_CLOSE quits the app)

// ---------------- Small helpers ----------------

D2D1_COLOR_F Rgb(uint32_t c, float a = 1) {
  return D2D1::ColorF(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, a);
}
D2D1_COLOR_F White(float a) { return D2D1::ColorF(1, 1, 1, a); }
float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
bool In(const RectF& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
float EaseOut(float t) { t = Clamp01(t); return 1 - (1 - t) * (1 - t) * (1 - t); }
std::wstring FmtTime(int64_t ms) {
  int s = (int)(std::max<int64_t>(0, ms) / 1000);
  wchar_t b[32];
  swprintf(b, 32, L"%d:%02d", s / 60, s % 60);
  return b;
}

struct Surface {
  HDC dc = nullptr;
  HBITMAP bmp = nullptr, old = nullptr;
  uint32_t* bits = nullptr;
  int w = 0, h = 0;
  bool Make(int W, int H) {
    Free();
    if (W <= 0 || H <= 0) return false;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    dc = CreateCompatibleDC(nullptr);
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&bits, nullptr, 0);
    if (!bmp) { DeleteDC(dc); dc = nullptr; bits = nullptr; return false; }
    old = (HBITMAP)SelectObject(dc, bmp);
    w = W;
    h = H;
    return true;
  }
  void Free() {
    if (dc) {
      SelectObject(dc, old);
      DeleteObject(bmp);
      DeleteDC(dc);
    }
    dc = nullptr;
    bmp = old = nullptr;
    bits = nullptr;
    w = h = 0;
  }
};

// Three box blurs ~ a Gaussian blur, on one 8-bit plane; pixels outside count as 0.
void BoxBlur(std::vector<uint8_t>& a, int W, int H, float sigma) {
  int r = (int)std::lround((std::sqrt(4 * sigma * sigma + 1) - 1) / 2);
  if (r < 1) return;
  std::vector<uint8_t> tmp(a.size());
  int div = 2 * r + 1;
  for (int pass = 0; pass < 3; pass++) {
    for (int y = 0; y < H; y++) {
      const uint8_t* row = &a[(size_t)y * W];
      int sum = 0;
      for (int x = -r; x <= r; x++) sum += (x >= 0 && x < W) ? row[x] : 0;
      for (int x = 0; x < W; x++) {
        tmp[(size_t)y * W + x] = (uint8_t)(sum / div);
        int add = x + r + 1, sub = x - r;
        sum += (add < W ? row[add] : 0) - (sub >= 0 ? row[sub] : 0);
      }
    }
    for (int x = 0; x < W; x++) {
      int sum = 0;
      for (int y = -r; y <= r; y++) sum += (y >= 0 && y < H) ? tmp[(size_t)y * W + x] : 0;
      for (int y = 0; y < H; y++) {
        a[(size_t)y * W + x] = (uint8_t)(sum / div);
        int add = y + r + 1, sub = y - r;
        sum += (add < H ? tmp[(size_t)add * W + x] : 0) - (sub >= 0 ? tmp[(size_t)sub * W + x] : 0);
      }
    }
  }
}

// ---------------- Window and drawing state ----------------

HWND W;
bool Closing;
ComPtr<ID2D1DCRenderTarget> RT;
ComPtr<ID2D1SolidColorBrush> B, SungB, UnsungB;
ComPtr<ID2D1StrokeStyle> RoundCap;
ComPtr<IWICImagingFactory> Wic;
std::map<std::wstring, ComPtr<IDWriteTextFormat>> Fmts;
std::map<const char*, ComPtr<ID2D1PathGeometry>> Geos;

Surface Main, Drw;                     // the window, the settings drawer
Surface* Bound;
float BoundScale;
std::vector<uint32_t> BgBuf;           // background + title bar + left column, without anything that moves
std::vector<uint32_t> LyrBase;         // lyrics column with every line except the active one
float K = 1, LastK = 0, DW, DH;        // pixels per DIP, size in DIP
int PW, PH;                            // size in pixels
bool StaticOk, LyrBaseOk, TimerOn;
UINT TimerIv;
Settings PrevS;

// Album art and the colors taken from it
ComPtr<IWICBitmap> ArtSrc;
ComPtr<ID2D1Bitmap> ArtBmp, BgArt, BgSmall, ArtShadow;
int ArtBmpPx, ShadowPx;
uint32_t Pal[3] = {0x503C8C, 0x8C325A, 0x285078};

// Left column layout
enum {
  H_SETTINGS, H_MIN, H_MAX, H_CLOSE, H_PREV, H_PLAY, H_NEXT, H_PROGRESS,
  H_OVERLAY, H_LOCK, H_TRANSLATE, H_OFFMINUS, H_OFFLABEL, H_OFFPLUS, H_COUNT
};
RectF Hot[H_COUNT];
float ColW, ArtSize;
RectF ArtR, TitleR, ArtistR, BarR;
int Hover = -1, Press = -1;
bool LastPlaying;

// Lyrics
struct ULine {
  Line line;
  std::wstring sub, tr;
  ComPtr<IDWriteTextLayout> main, subL, trL;
  float mainH = 0, subH = 0, trH = 0, top = 0, h = 0;
  std::vector<WordRect> boxes;
  float a = -1, s = 0.97f;  // animated opacity and scale
};
enum { M_MSG, M_SYNCED, M_PLAIN };
int Mode = M_MSG;
std::wstring Msg;
std::vector<ULine> Lines;
ComPtr<IDWriteTextLayout> NoteL;
float NoteH, Fs, PlainScroll, PlainH;
int Active = -2, HoverLine = -1, PressLine = -1;
std::vector<float> WP;
std::vector<ComPtr<ID2D1LinearGradientBrush>> WG;
ComPtr<ID2D1GradientStopCollection> Stops;
float TrackY, ScrollFrom, ScrollTo, ManualOff;
int64_t ScrollT0, ManualUntil, LastFrame;
int ScrollDur;
bool Scrolling, LinesAnim;
int64_t LastPos, LastLp;
int LastFillPx = -1;
std::wstring LastTimeStr;

// Settings drawer
struct DHotR {
  RectF r, track;
  std::function<void()> click;
  std::function<void(float)> drag;
  bool body;
};
std::vector<DHotR> DHots;
int DHover = -1, DPress = -1, DDrag = -1, Tab = 0;
float DScroll, DContentH, DX0, DY, DBW, BodyTop, BodyBottom;
bool DrawerOpen, DrawerAnim, ScrimPress;
float DrawerP, DrawerFrom;
int64_t DrawerT0;

// ---------------- Render target binding, text, icons ----------------

void Bind(Surface& s, float scale) {
  if (Bound == &s && BoundScale == scale) return;
  RECT rc{0, 0, s.w, s.h};
  RT->BindDC(s.dc, &rc);
  RT->SetDpi(96 * scale, 96 * scale);
  Bound = &s;
  BoundScale = scale;
}

IDWriteTextFormat* Fmt(const wchar_t* fam, float size, int weight) {
  wchar_t key[200];
  swprintf(key, 200, L"%s|%.2f|%d", fam, size, weight);
  auto& f = Fmts[key];
  if (!f) gDW->CreateTextFormat(fam, nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL,
                                DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
  return f.Get();
}

// align: 0 left, 1 center, 2 right. Without wrap, long text ends with an ellipsis.
ComPtr<IDWriteTextLayout> Lay(const std::wstring& s, const wchar_t* fam, float size, int weight, float maxW,
                              int align = 0, bool wrap = false, float lineH = 0) {
  ComPtr<IDWriteTextLayout> l;
  IDWriteTextFormat* f = Fmt(fam, size, weight);
  if (!f || FAILED(gDW->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, std::max(1.f, maxW), 100000.f, &l))) return l;
  l->SetTextAlignment(align == 0 ? DWRITE_TEXT_ALIGNMENT_LEADING
                      : align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER
                                   : DWRITE_TEXT_ALIGNMENT_TRAILING);
  l->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
  if (!wrap) {
    DWRITE_TRIMMING t{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    gDW->CreateEllipsisTrimmingSign(l.Get(), &sign);
    l->SetTrimming(&t, sign.Get());
  }
  if (lineH > 0) l->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineH, lineH * 0.8f);
  return l;
}

DWRITE_TEXT_METRICS Metrics(IDWriteTextLayout* l) {
  DWRITE_TEXT_METRICS m{};
  if (l) l->GetMetrics(&m);
  return m;
}

float TextW(const std::wstring& s, float size, int weight) {
  auto l = Lay(s, kUi, size, weight, 10000);
  return Metrics(l.Get()).widthIncludingTrailingWhitespace;
}

// Draws text from its top-left corner and returns its height.
float Text(const std::wstring& s, float x, float y, float w, float size, int weight, D2D1_COLOR_F c, int align = 0,
           bool wrap = false, const wchar_t* fam = kUi) {
  auto l = Lay(s, fam, size, weight, w, align, wrap);
  if (!l) return 0;
  B->SetColor(c);
  RT->DrawTextLayout({x, y}, l.Get(), B.Get());
  return Metrics(l.Get()).height;
}

// Draws one line of text vertically centered in a box.
void TextC(const std::wstring& s, RectF r, float size, int weight, D2D1_COLOR_F c, int align = 0) {
  auto l = Lay(s, kUi, size, weight, r.right - r.left, align, false);
  if (!l) return;
  float h = Metrics(l.Get()).height;
  B->SetColor(c);
  RT->DrawTextLayout({r.left, (r.top + r.bottom - h) / 2}, l.Get(), B.Get());
}

// A tiny SVG path reader (M L H V C A Z, absolute and relative), enough for the icons of the Electron version.
ID2D1PathGeometry* Geo(const char* d) {
  auto& g = Geos[d];
  if (g) return g.Get();
  ComPtr<ID2D1GeometrySink> sk;
  if (FAILED(gD2D->CreatePathGeometry(&g)) || FAILED(g->Open(&sk))) return g.Get();
  const char* p = d;
  char cmd = 0;
  float cx = 0, cy = 0, sx = 0, sy = 0;
  bool open = false;
  auto skip = [&] { while (*p == ' ' || *p == ',') p++; };
  auto num = [&]() -> float {
    skip();
    char* e;
    float v = strtof(p, &e);
    p = e;
    return v;
  };
  auto flag = [&]() -> int {
    skip();
    int v = *p == '1';
    if (*p) p++;
    return v;
  };
  for (;;) {
    skip();
    if (!*p) break;
    if (isalpha((unsigned char)*p)) cmd = *p++;
    bool rel = cmd >= 'a' && cmd <= 'z';
    float ox = rel ? cx : 0, oy = rel ? cy : 0;
    switch (cmd | 0x20) {
      case 'm': {
        float x = num() + ox, y = num() + oy;
        if (open) sk->EndFigure(D2D1_FIGURE_END_OPEN);
        sk->BeginFigure({x, y}, D2D1_FIGURE_BEGIN_FILLED);
        open = true;
        cx = sx = x;
        cy = sy = y;
        cmd = rel ? 'l' : 'L';
        break;
      }
      case 'l': {
        float x = num() + ox, y = num() + oy;
        sk->AddLine({x, y});
        cx = x;
        cy = y;
        break;
      }
      case 'h': cx = num() + ox; sk->AddLine({cx, cy}); break;
      case 'v': cy = num() + oy; sk->AddLine({cx, cy}); break;
      case 'c': {
        float x1 = num() + ox, y1 = num() + oy, x2 = num() + ox, y2 = num() + oy, x = num() + ox, y = num() + oy;
        sk->AddBezier({{x1, y1}, {x2, y2}, {x, y}});
        cx = x;
        cy = y;
        break;
      }
      case 'a': {
        float rx = num(), ry = num(), rot = num();
        int large = flag(), sweep = flag();
        float x = num() + ox, y = num() + oy;
        sk->AddArc({{x, y}, {rx, ry}, rot,
                    sweep ? D2D1_SWEEP_DIRECTION_CLOCKWISE : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                    large ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL});
        cx = x;
        cy = y;
        break;
      }
      case 'z':
        if (open) sk->EndFigure(D2D1_FIGURE_END_CLOSED);
        open = false;
        cx = sx;
        cy = sy;
        cmd = 0;
        break;
      default:
        p++;
        break;
    }
  }
  if (open) sk->EndFigure(D2D1_FIGURE_END_OPEN);
  sk->Close();
  return g.Get();
}

void Icon(const char* d, float x, float y, float size, float vb, bool fill, D2D1_COLOR_F c, float stroke = 2) {
  D2D1_MATRIX_3X2_F old;
  RT->GetTransform(&old);
  float s = size / vb;
  RT->SetTransform(D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(x, y) * old);
  B->SetColor(c);
  if (fill) RT->FillGeometry(Geo(d), B.Get());
  else RT->DrawGeometry(Geo(d), B.Get(), stroke, RoundCap.Get());
  RT->SetTransform(old);
}

// Icons from the Electron version (24x24 unless noted)
const char* IC_GEAR =
    "M19.4 15a1.7 1.7 0 0 0 .3 1.8l.1.1a2 2 0 1 1-2.8 2.8l-.1-.1a1.7 1.7 0 0 0-1.8-.3 1.7 1.7 0 0 0-1 1.5V21a2 2 0 1 "
    "1-4 0v-.1a1.7 1.7 0 0 0-1.1-1.5 1.7 1.7 0 0 0-1.8.3l-.1.1a2 2 0 1 1-2.8-2.8l.1-.1a1.7 1.7 0 0 0 .3-1.8 1.7 1.7 0 "
    "0 0-1.5-1H3a2 2 0 1 1 0-4h.1a1.7 1.7 0 0 0 1.5-1.1 1.7 1.7 0 0 0-.3-1.8l-.1-.1a2 2 0 1 1 2.8-2.8l.1.1a1.7 1.7 0 0 "
    "0 1.8.3H9a1.7 1.7 0 0 0 1-1.5V3a2 2 0 1 1 4 0v.1a1.7 1.7 0 0 0 1 1.5 1.7 1.7 0 0 0 1.8-.3l.1-.1a2 2 0 1 1 2.8 "
    "2.8l-.1.1a1.7 1.7 0 0 0-.3 1.8V9a1.7 1.7 0 0 0 1.5 1H21a2 2 0 1 1 0 4h-.1a1.7 1.7 0 0 0-1.5 1z";
const char* IC_GEAR_DOT = "M15 12a3 3 0 1 1-6 0a3 3 0 1 1 6 0z";
const char* IC_MIN = "M2 6h8";                                                   // 12x12
const char* IC_MAX = "M3.5 2.5h5a1 1 0 0 1 1 1v5a1 1 0 0 1-1 1h-5a1 1 0 0 1-1-1v-5a1 1 0 0 1 1-1z";  // 12x12
const char* IC_CLOSE = "M3 3l6 6M9 3l-6 6";                                      // 12x12
const char* IC_PREV = "M6 5h2v14H6zM20 5v14L9.5 12z";
const char* IC_PLAY = "M8 5v14l11-7z";
const char* IC_PAUSE = "M7 5h4v14H7zM13 5h4v14h-4z";
const char* IC_NEXT = "M16 5h2v14h-2zM4 5v14l10.5-7z";
const char* IC_OVERLAY = "M5 14h14a2 2 0 0 1 2 2v2a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-2a2 2 0 0 1 2-2zM3 9h18M3 5h12";
const char* IC_LOCK = "M7 11h10a2 2 0 0 1 2 2v5a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2v-5a2 2 0 0 1 2-2zM8 11V8a4 4 0 0 1 8 0v3";
const char* IC_TRANSLATE = "M4 5h9M8.5 3v2M6 5c0 4 3 7 6 8M11 5c-1 4-4 7-7 8M13 21l4-10 4 10M14.5 17.5h5";
const char* IC_CHEVRON = "M6 9l6 6 6-6";

ComPtr<ID2D1Bitmap> MakeBitmap(const std::vector<uint32_t>& px, int w, int h) {
  ComPtr<ID2D1Bitmap> b;
  if (px.empty()) return b;
  RT->CreateBitmap(D2D1::SizeU(w, h), px.data(), w * 4,
                   D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &b);
  return b;
}

// ---------------- Album art ----------------

std::vector<uint32_t> Scaled(IWICBitmapSource* src, int w, int h, bool squareCrop) {
  std::vector<uint32_t> out;
  if (!src || w <= 0 || h <= 0) return out;
  ComPtr<IWICBitmapSource> s = src;
  UINT sw = 0, sh = 0;
  src->GetSize(&sw, &sh);
  if (squareCrop && sw != sh) {
    ComPtr<IWICBitmapClipper> c;
    UINT m = std::min(sw, sh);
    WICRect rc{(INT)(sw - m) / 2, (INT)(sh - m) / 2, (INT)m, (INT)m};
    if (SUCCEEDED(Wic->CreateBitmapClipper(&c)) && SUCCEEDED(c->Initialize(src, &rc))) s = c;
  }
  ComPtr<IWICBitmapScaler> sc;
  if (FAILED(Wic->CreateBitmapScaler(&sc)) ||
      FAILED(sc->Initialize(s.Get(), w, h, WICBitmapInterpolationModeHighQualityCubic)))
    return out;
  out.resize((size_t)w * h);
  if (FAILED(sc->CopyPixels(nullptr, w * 4, (UINT)out.size() * 4, (BYTE*)out.data()))) out.clear();
  return out;
}

void RgbToHsl(float r, float g, float b, float& h, float& s, float& l) {
  r /= 255; g /= 255; b /= 255;
  float mx = std::max({r, g, b}), mn = std::min({r, g, b});
  h = s = 0;
  l = (mx + mn) / 2;
  if (mx != mn) {
    float d = mx - mn;
    s = l > 0.5f ? d / (2 - mx - mn) : d / (mx + mn);
    if (mx == r) h = (g - b) / d + (g < b ? 6 : 0);
    else if (mx == g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h /= 6;
  }
}

float Hue(float p, float q, float t) {
  if (t < 0) t += 1;
  if (t > 1) t -= 1;
  if (t < 1.f / 6) return p + (q - p) * 6 * t;
  if (t < 0.5f) return q;
  if (t < 2.f / 3) return p + (q - p) * (2.f / 3 - t) * 6;
  return p;
}

// Same as palette.js: vivid but not too bright or dark, so white text stays readable.
uint32_t Tune(float r, float g, float b) {
  float h, s, l;
  RgbToHsl(r, g, b, h, s, l);
  if (s > 0.12f) s = std::min(1.f, std::max(s, 0.45f) * 1.1f);
  l = std::min(0.52f, std::max(0.26f, l));
  float R, G, Bc;
  if (s == 0) R = G = Bc = l;
  else {
    float q = l < 0.5f ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
    R = Hue(p, q, h + 1.f / 3);
    G = Hue(p, q, h);
    Bc = Hue(p, q, h - 1.f / 3);
  }
  return ((uint32_t)(R * 255) << 16) | ((uint32_t)(G * 255) << 8) | (uint32_t)(Bc * 255);
}

void ExtractPalette(const std::vector<uint32_t>& px) {
  struct Bk { double r = 0, g = 0, b = 0, w = 0; };
  std::vector<Bk> bk(512);
  for (uint32_t p : px) {
    int r = (p >> 16) & 255, g = (p >> 8) & 255, b = p & 255;
    float h, s, l;
    RgbToHsl((float)r, (float)g, (float)b, h, s, l);
    if (l < 0.06f || l > 0.96f) continue;
    Bk& k = bk[((r >> 5) << 6) | ((g >> 5) << 3) | (b >> 5)];
    double w = 1 + s * 4;
    k.r += r * w; k.g += g * w; k.b += b * w; k.w += w;
  }
  std::sort(bk.begin(), bk.end(), [](const Bk& a, const Bk& b) { return a.w > b.w; });
  std::vector<std::array<float, 3>> picks;
  for (auto& k : bk) {
    if (k.w <= 0) break;
    std::array<float, 3> c{(float)(k.r / k.w), (float)(k.g / k.w), (float)(k.b / k.w)};
    bool distinct = true;
    for (auto& p : picks) distinct = distinct && std::hypot(p[0] - c[0], p[1] - c[1], p[2] - c[2]) > 70;
    if (distinct) picks.push_back(c);
    if (picks.size() == 3) break;
  }
  if (picks.empty()) picks.push_back({70, 70, 90});
  while (picks.size() < 3) {
    auto c = picks.back();
    picks.push_back({c[0] * 0.7f, c[1] * 0.7f, c[2] * 0.85f});
  }
  for (int i = 0; i < 3; i++) Pal[i] = Tune(picks[i][0], picks[i][1], picks[i][2]);
}

// A tiny blurred, more saturated copy of the art that gets stretched over the whole window (like palette.js).
void MakeBgArt() {
  const int w = 88, h = 64, ow = 64, oh = 40;
  std::vector<uint32_t> px = Scaled(ArtSrc.Get(), w, h, false);
  if (px.empty()) return;
  std::vector<uint8_t> ch[4];
  for (int c = 0; c < 4; c++) {
    ch[c].resize(px.size());
    for (size_t i = 0; i < px.size(); i++) ch[c][i] = (uint8_t)(px[i] >> (c * 8));
    BoxBlur(ch[c], w, h, 4);
  }
  std::vector<uint32_t> out((size_t)ow * oh);
  const float s = 1.5f;
  for (int y = 0; y < oh; y++) {
    for (int x = 0; x < ow; x++) {
      size_t i = (size_t)(y + 12) * w + (x + 12);
      float B0 = ch[0][i], G0 = ch[1][i], R0 = ch[2][i], A = ch[3][i];
      float R = (0.213f + 0.787f * s) * R0 + (0.715f - 0.715f * s) * G0 + (0.072f - 0.072f * s) * B0;
      float G = (0.213f - 0.213f * s) * R0 + (0.715f + 0.285f * s) * G0 + (0.072f - 0.072f * s) * B0;
      float Bv = (0.213f - 0.213f * s) * R0 + (0.715f - 0.715f * s) * G0 + (0.072f + 0.928f * s) * B0;
      auto cl = [A](float v) { return (uint32_t)std::clamp(v, 0.f, A); };
      out[(size_t)y * ow + x] = ((uint32_t)A << 24) | (cl(R) << 16) | (cl(G) << 8) | cl(Bv);
    }
  }
  BgArt = MakeBitmap(out, ow, oh);
}

void LoadArt() {
  ArtSrc.Reset();
  ArtBmp.Reset();
  ArtBmpPx = 0;
  if (gArt.empty() || !gHasTrack || gArtKey != gTrack.key) return;
  if (!Wic && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&Wic)))) return;
  ComPtr<IWICStream> st;
  ComPtr<IWICBitmapDecoder> dec;
  ComPtr<IWICBitmapFrameDecode> fr;
  ComPtr<IWICFormatConverter> cv;
  ComPtr<IWICBitmap> bmp;
  if (FAILED(Wic->CreateStream(&st)) || FAILED(st->InitializeFromMemory(gArt.data(), (DWORD)gArt.size())) ||
      FAILED(Wic->CreateDecoderFromStream(st.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec)) ||
      FAILED(dec->GetFrame(0, &fr)) || FAILED(Wic->CreateFormatConverter(&cv)) ||
      FAILED(cv->Initialize(fr.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                            WICBitmapPaletteTypeCustom)) ||
      FAILED(Wic->CreateBitmapFromSource(cv.Get(), WICBitmapCacheOnLoad, &bmp)))
    return;
  ArtSrc = bmp;
  std::vector<uint8_t>().swap(gArt);  // decoded: the file itself is no longer needed
  std::vector<uint32_t> tiny = Scaled(ArtSrc.Get(), 48, 48, false);
  if (!tiny.empty()) ExtractPalette(tiny);
  MakeBgArt();
  BgSmall.Reset();
}

// The album cover at its on-screen size, and its soft shadow (0 24px 60px rgba(0,0,0,.45)).
void PrepareArt() {
  int px = (int)std::lround(ArtSize * K);
  if (ArtSrc && (!ArtBmp || ArtBmpPx != px)) {
    ArtBmp = MakeBitmap(Scaled(ArtSrc.Get(), px, px, true), px, px);
    ArtBmpPx = px;
  }
  if (ShadowPx != px || !ArtShadow) {
    const float pad = 90, s = K / 2;
    int n = (int)std::ceil((ArtSize + 2 * pad) * s);
    std::vector<uint8_t> a((size_t)n * n);
    float r = 14 * s, x0 = pad * s, x1 = (pad + ArtSize) * s;
    for (int y = 0; y < n; y++) {
      for (int x = 0; x < n; x++) {
        float fx = x + 0.5f, fy = y + 0.5f;
        float dx = std::max({x0 + r - fx, 0.f, fx - (x1 - r)}), dy = std::max({x0 + r - fy, 0.f, fy - (x1 - r)});
        a[(size_t)y * n + x] = (uint8_t)(Clamp01(0.5f - (std::hypot(dx, dy) - r)) * 255);
      }
    }
    BoxBlur(a, n, n, 30 * s);
    std::vector<uint32_t> p(a.size());
    for (size_t i = 0; i < a.size(); i++) p[i] = (uint32_t)(a[i] * 0.45f) << 24;
    ArtShadow = MakeBitmap(p, n, n);
    ShadowPx = px;
  }
}

// ---------------- Layout of the left column ----------------

std::wstring OffLabel() {
  wchar_t b[40];
  swprintf(b, 40, L"Sync %s%.1fs", S.offsetMs > 0 ? L"+" : L"", S.offsetMs / 1000.0);
  return b;
}

float ChipW(const wchar_t* t) { return 1 + 12 + 14 + 6 + TextW(t, 12.5f, 400) + 12 + 1; }
float MiniW(const wchar_t* t) { return 1 + 9 + TextW(t, 12.5f, 700) + 9 + 1; }

void Layout() {
  for (auto& r : Hot) r = D2D1::RectF(0, 0, 0, 0);
  Hot[H_CLOSE] = D2D1::RectF(DW - 46, 0, DW, kBar);
  Hot[H_MAX] = D2D1::RectF(DW - 92, 0, DW - 46, kBar);
  Hot[H_MIN] = D2D1::RectF(DW - 138, 0, DW - 92, kBar);
  Hot[H_SETTINGS] = D2D1::RectF(DW - 184, 0, DW - 138, kBar);

  ColW = std::max(280.f, DW * 0.38f);
  float x0 = 56, x1 = ColW - 40, cw = std::max(60.f, x1 - x0);
  float iw = std::min(340.f, cw), ix = x0 + (cw - iw) / 2;

  // Chips flow in centered rows.
  float wMinus = MiniW(L"−"), wPlus = MiniW(L"+"), wLab = TextW(OffLabel(), 12.5f, 400);
  struct It { int id; float w; } items[] = {
      {H_OVERLAY, ChipW(L"Overlay")}, {H_TRANSLATE, ChipW(L"Translate")},
      {H_OFFLABEL, wMinus + 6 + wLab + 6 + wPlus}};
  std::vector<std::vector<It>> rows(1);
  float rw = 0;
  for (auto& it : items) {
    if (!rows.back().empty() && rw + 8 + it.w > cw) { rows.emplace_back(); rw = 0; }
    rw += (rows.back().empty() ? 0 : 8) + it.w;
    rows.back().push_back(it);
  }
  const float chipH = 30;
  float chipsH = rows.size() * chipH + (rows.size() - 1) * 8;

  float fixed = 26 + 29 + 4 + 21 + 18 + 39 + 10 + 62 + 22 + chipsH;
  float avail = DH - kBar - 24 - 32;
  ArtSize = std::floor(std::max(80.f, std::min(iw, avail - fixed)));
  float total = ArtSize + fixed;
  float y = kBar + 24 + std::max(0.f, (avail - total) / 2);
  ArtR = D2D1::RectF(ix + (iw - ArtSize) / 2, y, ix + (iw + ArtSize) / 2, y + ArtSize);
  y += ArtSize + 26;
  TitleR = D2D1::RectF(ix, y, ix + iw, y + 29);
  y += 29 + 4;
  ArtistR = D2D1::RectF(ix, y, ix + iw, y + 21);
  y += 21 + 18;
  Hot[H_PROGRESS] = D2D1::RectF(ix, y, ix + iw, y + 39);
  BarR = D2D1::RectF(ix, y + 6, ix + iw, y + 11);
  y += 39 + 10;
  float cx = ix + iw / 2, cy = y + 31;
  Hot[H_PLAY] = D2D1::RectF(cx - 31, y, cx + 31, y + 62);
  Hot[H_PREV] = D2D1::RectF(cx - 31 - 22 - 48, cy - 24, cx - 31 - 22, cy + 24);
  Hot[H_NEXT] = D2D1::RectF(cx + 31 + 22, cy - 24, cx + 31 + 22 + 48, cy + 24);
  y += 62 + 22;
  for (auto& row : rows) {
    float w = 0;
    for (auto& it : row) w += (w > 0 ? 8 : 0) + it.w;
    float x = x0 + (cw - w) / 2;
    for (auto& it : row) {
      if (it.id == H_OFFLABEL) {
        float my = y + 2;
        Hot[H_OFFMINUS] = D2D1::RectF(x, my, x + wMinus, my + 26);
        Hot[H_OFFLABEL] = D2D1::RectF(x + wMinus + 6, y, x + wMinus + 6 + wLab, y + chipH);
        Hot[H_OFFPLUS] = D2D1::RectF(x + wMinus + 6 + wLab + 6, my, x + wMinus + 6 + wLab + 6 + wPlus, my + 26);
      } else {
        Hot[it.id] = D2D1::RectF(x, y, x + it.w, y + chipH);
      }
      x += it.w + 8;
    }
    y += chipH + 8;
  }
}

RECT ToPx(RectF r) {
  return RECT{(LONG)std::floor(r.left * K), (LONG)std::floor(r.top * K), (LONG)std::ceil(r.right * K),
              (LONG)std::ceil(r.bottom * K)};
}
RECT LyrPx() { return RECT{(LONG)std::floor(ColW * K), (LONG)std::lround(kBar * K), PW, PH}; }
RECT ProgPx() {
  RECT r = ToPx(Hot[H_PROGRESS]);
  InflateRect(&r, 2, 2);
  return r;
}
float DrawerW() { return std::min(420.f, DW * 0.92f); }
float DrawerX() { return DW - DrawerW() + (1 - DrawerP) * DrawerW() * 1.05f; }  // panel's left edge
float DrawerOrigin() { return DrawerX() - 60; }                                    // surface's left edge (shadow)

// ---------------- Background, title bar, left column ----------------

void Blob(uint32_t c, float cx, float cy, float r) {
  D2D1_GRADIENT_STOP st[2] = {{0, Rgb(c, 0.6f)}, {1, Rgb(c, 0)}};
  ComPtr<ID2D1GradientStopCollection> sc;
  ComPtr<ID2D1RadialGradientBrush> br;
  if (FAILED(RT->CreateGradientStopCollection(st, 2, &sc)) ||
      FAILED(RT->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({cx, cy}, {0, 0}, r, r), sc.Get(), &br)))
    return;
  RT->FillEllipse(D2D1::Ellipse({cx, cy}, r, r), br.Get());
}

void Shade(float fx, float fy, float rx, float ry, D2D1_COLOR_F a, D2D1_COLOR_F b) {
  D2D1_GRADIENT_STOP st[2] = {{0, a}, {1, b}};
  ComPtr<ID2D1GradientStopCollection> sc;
  ComPtr<ID2D1RadialGradientBrush> br;
  if (FAILED(RT->CreateGradientStopCollection(st, 2, &sc)) ||
      FAILED(RT->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({fx, fy}, {0, 0}, rx, ry), sc.Get(), &br)))
    return;
  RT->FillRectangle(D2D1::RectF(0, 0, DW, DH), br.Get());
}

// The background is soft, so it is drawn at a quarter of the resolution and stretched.
void RenderBg() {
  int sw = std::max(1, (PW + 3) / 4), sh = std::max(1, (PH + 3) / 4);
  Surface sm;
  if (!sm.Make(sw, sh)) return;
  Bind(sm, K * sw / (float)PW);
  RT->BeginDraw();
  uint32_t base = S.theme == 1 ? 0x14141B : S.theme == 2 ? 0x000000 : S.theme == 3 ? S.mainBg : 0x0B0B10;
  RT->Clear(Rgb(base));
  if (S.theme == 0) {
    if (BgArt) {
      float s = std::max(DW / 64, DH / 40), w = 64 * s, h = 40 * s;
      RT->DrawBitmap(BgArt.Get(), D2D1::RectF((DW - w) / 2, (DH - h) / 2, (DW + w) / 2, (DH + h) / 2), 0.45f,
                     D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    float vm = std::max(DW, DH) / 100, r = 45 * vm;
    Blob(Pal[0], 10 * vm, 5 * vm, r);
    Blob(Pal[1], DW - 5 * vm, 30 * vm, r);
    Blob(Pal[2], 40 * vm, DH + 5 * vm, r);
  }
  const float k = 1.4142f;
  if (S.theme == 3) Shade(DW * 0.3f, DH * 0.3f, DW * 0.7f * k, DH * 0.7f * k, White(0.06f), D2D1::ColorF(0, 0, 0, 0.35f));
  else if (S.theme != 2) Shade(DW * 0.3f, DH * 0.4f, DW * 0.7f * k, DH * 0.6f * k, D2D1::ColorF(0, 0, 0, 0.05f), D2D1::ColorF(0, 0, 0, 0.45f));
  RT->EndDraw();
  std::vector<uint32_t> px(sm.bits, sm.bits + (size_t)sw * sh);
  sm.Free();
  Bound = nullptr;
  BgSmall = MakeBitmap(px, sw, sh);
}

void DrawTitlebar() {
  D2D1_GRADIENT_STOP st[2] = {{0, Rgb(0xFF5C8A)}, {1, Rgb(0x7C5CFF)}};
  ComPtr<ID2D1GradientStopCollection> sc;
  ComPtr<ID2D1LinearGradientBrush> lg;
  if (SUCCEEDED(RT->CreateGradientStopCollection(st, 2, &sc)) &&
      SUCCEEDED(RT->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({16, 13}, {30, 27}), sc.Get(), &lg)))
    RT->FillEllipse(D2D1::Ellipse({23, 20}, 7, 7), lg.Get());
  TextC(L"LyricDesk", D2D1::RectF(38, 0, 200, kBar), 13, 600, White(0.8f));

  for (int i = H_SETTINGS; i <= H_CLOSE; i++) {
    RectF r = Hot[i];
    if (Hover == i) {
      B->SetColor(i == H_CLOSE ? Rgb(0xE81123) : White(0.1f));
      RT->FillRectangle(r, B.Get());
    }
    float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    if (i == H_SETTINGS) {
      Icon(IC_GEAR, cx - 8, cy - 8, 16, 24, false, White(1), 1.6f);
      Icon(IC_GEAR_DOT, cx - 8, cy - 8, 16, 24, false, White(1), 1.6f);
    } else {
      Icon(i == H_MIN ? IC_MIN : i == H_MAX ? IC_MAX : IC_CLOSE, cx - 6, cy - 6, 12, 12, false, White(1), 1.1f);
    }
  }
}

void Chip(int id, const wchar_t* text, const char* icon, bool on, bool disabled, bool mini) {
  RectF r = Hot[id];
  float op = disabled ? 0.35f : 1, rad = (r.bottom - r.top) / 2;
  bool hov = Hover == id && !disabled;
  B->SetColor(on ? White(op) : White((hov ? 0.14f : 0.06f) * op));
  RT->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), B.Get());
  B->SetColor(on ? White(op) : White(0.14f * op));
  RectF in = D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f);
  RT->DrawRoundedRectangle(D2D1::RoundedRect(in, rad - 0.5f, rad - 0.5f), B.Get(), 1);
  D2D1_COLOR_F fg = on ? Rgb(0x111111, op) : White(0.85f * op);
  float x = r.left + (mini ? 10 : 13), cy = (r.top + r.bottom) / 2;
  if (icon) {
    Icon(icon, x, cy - 7, 14, 24, false, fg, 2);
    x += 14 + 6;
  }
  TextC(text, D2D1::RectF(x, r.top, r.right, r.bottom), 12.5f, mini ? 700 : 400, fg);
}

void DrawLeft() {
  // Cover
  if (ArtShadow) {
    float pad = 90, n = (float)ArtShadow->GetPixelSize().width / (K / 2);
    RT->DrawBitmap(ArtShadow.Get(), D2D1::RectF(ArtR.left - pad, ArtR.top - pad + 24, ArtR.left - pad + n, ArtR.top - pad + 24 + n),
                   1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  }
  if (ArtBmp) {
    ComPtr<ID2D1BitmapBrush> bb;
    if (SUCCEEDED(RT->CreateBitmapBrush(ArtBmp.Get(), &bb))) {
      float s = ArtSize / ArtBmpPx;
      bb->SetTransform(D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(ArtR.left, ArtR.top));
      RT->FillRoundedRectangle(D2D1::RoundedRect(ArtR, 14, 14), bb.Get());
    }
  } else {
    B->SetColor(Rgb(0x1A1A22, 1));
    RT->FillRoundedRectangle(D2D1::RoundedRect(ArtR, 14, 14), B.Get());
    B->SetColor(White(0.06f));
    RT->FillRoundedRectangle(D2D1::RoundedRect(ArtR, 14, 14), B.Get());
    TextC(L"♪", ArtR, std::min(72.f, ArtSize * 0.4f), 400, White(0.3f), 1);
  }

  // Title and artist
  TextC(gHasTrack ? gTrack.title : L"Nothing playing", TitleR, 22, 700, White(1));
  TextC(gHasTrack ? gTrack.artist : L"Play a song in the Spotify desktop app", ArtistR, 16, 400, White(0.62f));

  // Controls
  for (int i : {H_PREV, H_NEXT}) {
    RectF r = Hot[i];
    float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    if (Hover == i) {
      B->SetColor(White(0.1f));
      RT->FillEllipse(D2D1::Ellipse({cx, cy}, 24, 24), B.Get());
    }
    Icon(i == H_PREV ? IC_PREV : IC_NEXT, cx - 13, cy - 13, 26, 24, true, White(1));
  }
  RectF p = Hot[H_PLAY];
  float cx = (p.left + p.right) / 2, cy = (p.top + p.bottom) / 2, rr = Hover == H_PLAY ? 32.5f : 31;
  B->SetColor(White(1));
  RT->FillEllipse(D2D1::Ellipse({cx, cy}, rr, rr), B.Get());
  Icon(gHasTrack && gPlaying ? IC_PAUSE : IC_PLAY, cx - 15, cy - 15, 30, 24, true, Rgb(0x111111));

  // Chips
  Chip(H_OVERLAY, L"Overlay", IC_OVERLAY, false, false, false);
  Chip(H_TRANSLATE, L"Translate", IC_TRANSLATE, S.translate, false, false);
  Chip(H_OFFMINUS, L"−", nullptr, false, false, true);
  Chip(H_OFFPLUS, L"+", nullptr, false, false, true);
  TextC(OffLabel(), Hot[H_OFFLABEL], 12.5f, 400, White(0.62f));
}

void RenderStatic() {
  if (!Main.bits) return;
  if (!BgSmall) RenderBg();
  Bind(Main, K);
  RT->BeginDraw();
  RT->Clear(Rgb(0x0B0B10));
  if (BgSmall) RT->DrawBitmap(BgSmall.Get(), D2D1::RectF(0, 0, DW, DH), 1, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
  DrawTitlebar();
  DrawLeft();
  RT->EndDraw();
  BgBuf.assign(Main.bits, Main.bits + (size_t)PW * PH);
  StaticOk = true;
  LyrBaseOk = false;
}

// ---------------- Lyrics ----------------

float LyrTextX() { return ColW + (S.mainAlign ? 44.f : 24.f); }
float LyrTextW() { return std::max(40.f, DW - ColW - 88); }

void ComputeTops() {
  float y = 0;
  for (size_t i = 0; i < Lines.size(); i++) {
    ULine& L = Lines[i];
    L.top = y;
    if (Mode == M_SYNCED) {
      if (L.line.interlude) L.h = (int)i == Active ? 58.f : 0.f;
      else L.h = 14 + L.mainH + (L.subL ? 4 + L.subH : 0) + (L.trL ? 6 + L.trH : 0) + 14;
    } else {
      L.h = L.mainH + (L.subL ? 2 + L.subH : 0) + (L.trL ? 2 + L.trH : 0) + Fs * 0.35f;
    }
    y += L.h;
  }
  if (Mode == M_PLAIN) PlainH = 0.18f * DH + NoteH + 18 + y + 0.3f * DH;
}

void LayoutLines() {
  Stops.Reset();
  WG.assign(WG.size(), nullptr);
  if (Mode == M_SYNCED) Fs = std::clamp(DW * 0.029f, 24.f, 40.f) * S.mainSize / 100.f;
  else Fs = std::clamp(DW * 0.022f, 20.f, 30.f) * S.mainSize / 100.f;
  float tw = LyrTextW();
  int al = S.mainAlign ? 1 : 0;
  const wchar_t* fam = S.mainFont.c_str();
  float lh = Mode == M_SYNCED ? 1.22f : 1.45f;
  for (auto& L : Lines) {
    L.main = L.subL = L.trL = nullptr;
    L.boxes.clear();
    L.mainH = L.subH = L.trH = 0;
    if (L.line.interlude) continue;
    std::wstring text;
    if (Mode == M_SYNCED && !L.line.words.empty()) {
      for (auto& w : L.line.words) {
        L.boxes.push_back({(UINT32)text.size(), (UINT32)w.text.size(), 0, 0, 0, 0});
        text += w.text;
      }
    } else {
      text = L.line.text;
    }
    L.main = Lay(text, fam, Fs, S.mainWeight, tw, al, true, Fs * lh);
    L.mainH = Trim(text).empty() ? Fs * (Mode == M_SYNCED ? lh : 0.8f) : Metrics(L.main.Get()).height;
    for (auto& b : L.boxes) {
      UINT32 n = 0;
      L.main->HitTestTextRange(b.pos, b.len, 0, 0, nullptr, 0, &n);
      if (!n) continue;
      std::vector<DWRITE_HIT_TEST_METRICS> m(n);
      if (SUCCEEDED(L.main->HitTestTextRange(b.pos, b.len, 0, 0, m.data(), n, &n))) {
        b.left = m[0].left;
        b.width = m[0].width;
        b.top = m[0].top;
        b.height = m[0].height;
      }
    }
    if (!L.sub.empty()) {
      float fs = Fs * (Mode == M_SYNCED ? 0.6f : 0.62f);
      L.subL = Lay(L.sub, fam, fs, 600, tw, al, true, fs * 1.3f);
      L.subH = Metrics(L.subL.Get()).height;
    }
    if (!L.tr.empty()) {
      float fs = Fs * (Mode == M_SYNCED ? 0.56f : 0.6f);
      L.trL = Lay(L.tr, fam, fs, 600, tw, al, true, fs * 1.3f);
      L.trH = Metrics(L.trL.Get()).height;
    }
  }
  NoteL.Reset();
  NoteH = 0;
  if (Mode == M_PLAIN) {
    NoteL = Lay(L"Synced lyrics aren’t available for this song — showing plain lyrics.", kUi, 13, 600, tw, al, true);
    NoteH = Metrics(NoteL.Get()).height;
  }
  ComputeTops();
  LyrBaseOk = false;
}

int FindActive(int64_t lp) {
  int lo = 0, hi = (int)Lines.size() - 1, ans = -1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (Lines[mid].line.time <= lp) { ans = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  return ans;
}

float ScrollTarget() {
  if (Lines.empty()) return 0;
  const ULine& L = Lines[std::max(Active, 0)];
  return (DH - kBar) * 0.36f - (L.top + L.h / 2) + ManualOff;
}

void ScrollToActive(bool quick) {
  ScrollFrom = TrackY;
  ScrollTo = ScrollTarget();
  ScrollT0 = NowMs();
  ScrollDur = quick ? 120 : 700;
  Scrolling = ScrollFrom != ScrollTo;
}

void SetActive(int idx) {
  if (Active >= 0 && Active < (int)Lines.size() && Lines[Active].main)
    Lines[Active].main->SetDrawingEffect(nullptr, {0, 0xFFFFFFF});
  Active = idx;
  size_t n = idx >= 0 ? Lines[idx].boxes.size() : 0;
  WP.assign(n, -1000);
  WG.assign(n, nullptr);
  ComputeTops();
  ScrollToActive(false);
  LyrBaseOk = false;
}

void UpdatePos() {
  LastPos = gHasTrack ? ClockPosition() : 0;
  LastLp = LastPos + S.offsetMs;
}

// Jumps straight to the current line, without animation.
void SnapLyrics() {
  if (Mode != M_SYNCED || Lines.empty()) return;
  UpdatePos();
  if (Active >= 0 && Active < (int)Lines.size() && Lines[Active].main)
    Lines[Active].main->SetDrawingEffect(nullptr, {0, 0xFFFFFFF});
  Active = -2;
  SetActive(FindActive(LastLp));
  TrackY = ScrollTarget();
  Scrolling = false;
  for (auto& L : Lines) L.a = -1;
}

void BuildLyrics() {
  Lines.clear();
  WP.clear();
  WG.clear();
  Active = -2;
  ManualOff = 0;
  PlainScroll = 0;
  HoverLine = -1;
  Scrolling = false;
  Msg.clear();
  Mode = M_MSG;
  if (!gHasTrack) Msg = L"Play a song in the Spotify desktop app to see lyrics";
  else if (gLyrKey != gTrack.key || gLyr.status == LyrStatus::Loading) Msg = L"Loading lyrics…";
  else if (gLyr.status == LyrStatus::Synced) Mode = M_SYNCED;
  else if (gLyr.status == LyrStatus::Plain) Mode = M_PLAIN;
  else if (gLyr.status == LyrStatus::Instrumental) Msg = L"♪ Instrumental";
  else if (gLyr.status == LyrStatus::Error) Msg = L"Couldn’t reach the lyrics server.\nIt will retry when the song is played again.";
  else Msg = L"No lyrics found for this song";
  std::vector<DLine> d = Mode == M_SYNCED ? BuildDisplay(false) : Mode == M_PLAIN ? BuildPlain() : std::vector<DLine>();
  for (auto& x : d) {
    ULine L;
    L.line = std::move(x.line);
    L.sub = std::move(x.sub);
    L.tr = std::move(x.tr);
    Lines.push_back(std::move(L));
  }
  if (Mode != M_MSG && Lines.empty()) {
    Mode = M_MSG;
    Msg = L"No lyrics found for this song";
  }
  LayoutLines();
  SnapLyrics();
}

void LineTarget(int i, float& a, float& s) {
  if (i == Active) { a = 1; s = 1; return; }
  int d = std::min(std::abs(i - std::max(Active, 0)), 6);
  a = Active >= 0 && i < Active ? 0.55f - d * 0.06f : 0.75f - d * 0.07f;
  s = 0.97f;
}

ComPtr<ID2D1GradientStopCollection>& GetStops() {
  if (!Stops) {
    D2D1_GRADIENT_STOP st[2] = {{0, Rgb(S.mainSung)}, {1, White(0.38f)}};
    RT->CreateGradientStopCollection(st, 2, &Stops);
  }
  return Stops;
}

void DrawDots(const ULine& L, float y) {
  float f = Clamp01((float)(LastLp - L.line.time) / std::max(1.f, (float)(L.line.end - L.line.time - 400)));
  double t = GetTickCount64() / 1000.0;
  float x0 = S.mainAlign ? (ColW + 8 + DW - 48) / 2 - 33 : LyrTextX();
  for (int k = 0; k < 3; k++) {
    float sc = 1;
    if (gPlaying) {
      double ph = (t - 0.2 * k) / 2.4;
      sc = 1 + 0.25f * (float)(0.5 - 0.5 * std::cos(2 * 3.14159265 * (ph - std::floor(ph))));
    }
    B->SetColor(White(0.25f + Clamp01(f * 3 - k) * 0.75f));
    RT->FillEllipse(D2D1::Ellipse({x0 + 7 + k * 26, y + 22 + 7}, 7 * sc, 7 * sc), B.Get());
  }
}

void DrawLine(int i, bool active) {
  ULine& L = Lines[i];
  if (L.h <= 0) return;
  float y = kBar + TrackY + L.top;
  if (y > DH || y + L.h < kBar) return;
  float bl = ColW + 8, br = DW - 48;
  float ox = S.mainAlign ? (bl + br) / 2 : bl, oy = y + L.h / 2;
  float a = L.a < 0 ? 1 : L.a;
  RT->SetTransform(D2D1::Matrix3x2F::Scale(L.s, L.s, {ox, oy}));
  if (i == HoverLine && !L.line.interlude) {
    B->SetColor(White(0.07f));
    RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bl, y, br, y + L.h), 14, 14), B.Get());
  }
  if (L.line.interlude) {
    DrawDots(L, y);
  } else if (L.main) {
    float tx = LyrTextX(), ty = y + 14;
    if (active && !L.boxes.empty()) {
      SungB->SetColor(Rgb(S.mainSung, a));
      UnsungB->SetColor(White(0.38f * a));
      size_t n = std::min(L.boxes.size(), WP.size());
      std::vector<ID2D1Brush*> fill(L.boxes.size(), UnsungB.Get());
      std::vector<float> rise(L.boxes.size()), glow(L.boxes.size());
      for (size_t k = 0; k < n; k++) {
        const WordRect& b = L.boxes[k];
        float p = WP[k];
        ID2D1Brush* brush;
        if (p >= 100) brush = SungB.Get();
        else if (p <= -6) brush = UnsungB.Get();
        else {
          if (!WG[k]) RT->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {1, 0}), GetStops().Get(), &WG[k]);
          float x0 = tx + b.left + b.width * p / 100;
          WG[k]->SetStartPoint({x0, 0});
          WG[k]->SetEndPoint({x0 + std::max(0.5f, b.width * 0.06f), 0});
          WG[k]->SetOpacity(a);
          brush = WG[k].Get();
        }
        fill[k] = brush;
        if (k < L.line.words.size()) WordMotion(L.line.words[k], LastLp, std::max(4.f, Fs * 0.14f), rise[k], glow[k]);
      }
      DrawRisingWords(RT.Get(), L.main.Get(), {tx, ty}, L.boxes, fill.data(), rise.data(), glow.data(), Rgb(S.mainSung, a),
                      std::max(4.f, Fs * 0.16f), 0, {}, B.Get());
    } else {
      bool past = Active >= 0 && i < Active;
      B->SetColor(active || past ? Rgb(S.mainSung, a) : White(0.38f * a));
      RT->DrawTextLayout({tx, ty}, L.main.Get(), B.Get());
    }
    ty += L.mainH;
    if (L.subL) {
      ty += 4;
      B->SetColor(White((active ? 0.92f : 0.7f) * a));
      RT->DrawTextLayout({tx, ty}, L.subL.Get(), B.Get());
      ty += L.subH;
    }
    if (L.trL) {
      ty += 6;
      B->SetColor(White((active ? 0.85f : 0.62f) * a));
      RT->DrawTextLayout({tx, ty}, L.trL.Get(), B.Get());
    }
  }
  RT->SetTransform(D2D1::Matrix3x2F::Identity());
}

void DrawPlain() {
  float tx = LyrTextX(), y = kBar + 0.18f * DH - PlainScroll;
  if (NoteL) {
    B->SetColor(White(0.62f));
    RT->DrawTextLayout({tx, y}, NoteL.Get(), B.Get());
    y += NoteH + 18;
  }
  for (auto& L : Lines) {
    if (y > DH) break;
    if (y + L.h >= kBar) {
      float ty = y;
      B->SetColor(White(0.85f));
      if (L.main) RT->DrawTextLayout({tx, ty}, L.main.Get(), B.Get());
      ty += L.mainH;
      if (L.subL) {
        ty += 2;
        B->SetColor(White(0.7f));
        RT->DrawTextLayout({tx, ty}, L.subL.Get(), B.Get());
        ty += L.subH;
      }
      if (L.trL) {
        ty += 2;
        B->SetColor(White(0.62f));
        RT->DrawTextLayout({tx, ty}, L.trL.Get(), B.Get());
      }
    }
    y += L.h;
  }
}

void DrawMsg() {
  float w = DW - ColW - 48;
  auto l = Lay(Msg, kUi, 22, 700, w, 1, true);
  float h = Metrics(l.Get()).height;
  B->SetColor(White(0.7f));
  RT->DrawTextLayout({ColW + 24, kBar + (DH - kBar - h) / 2}, l.Get(), B.Get());
}

void DrawProgress() {
  bool hov = Hover == H_PROGRESS;
  float bh = hov ? 7.f : 5.f;
  int64_t dur = gHasTrack ? gTrack.durationMs : 0;
  float frac = dur > 0 ? Clamp01((float)LastPos / dur) : 0;
  RectF bar = D2D1::RectF(BarR.left, BarR.top, BarR.right, BarR.top + bh);
  B->SetColor(White(0.2f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(bar, 3, 3), B.Get());
  float w = (bar.right - bar.left) * frac;
  if (w > 0.5f) {
    B->SetColor(White(1));
    RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bar.left, bar.top, bar.left + w, bar.bottom), std::min(3.f, w / 2), 3), B.Get());
  }
  float ty = bar.bottom + 6;
  RectF tr = D2D1::RectF(BarR.left, ty, BarR.right, ty + 16);
  TextC(FmtTime(LastPos), tr, 12, 400, White(0.62f), 0);
  TextC(FmtTime(dur), tr, 12, 400, White(0.62f), 2);
}

// Computes the karaoke fill of the active line; true when it changed.
bool UpdateWords() {
  if (Mode != M_SYNCED || Active < 0 || Active >= (int)Lines.size()) return false;
  const ULine& L = Lines[Active];
  bool changed = false;
  for (size_t i = 0; i < L.boxes.size() && i < WP.size() && i < L.line.words.size(); i++) {
    const Word& w = L.line.words[i];
    float f = Clamp01((float)(LastLp - w.start) / (float)std::max(1, w.end - w.start));
    float p = std::round((f * 106 - 6) * 2) / 2;
    if (WP[i] != p) { WP[i] = p; changed = true; }
    if (LastLp >= w.start && LastLp < w.start + WordHopMs(w)) changed = true;  // hopping
  }
  return changed;
}

// ---------------- Composition ----------------

void BeginClip(const RECT& r) {
  Bind(Main, K);
  RT->BeginDraw();
  RT->PushAxisAlignedClip(D2D1::RectF(r.left / K, r.top / K, r.right / K, r.bottom / K), D2D1_ANTIALIAS_MODE_ALIASED);
}
void EndClip() {
  RT->PopAxisAlignedClip();
  RT->EndDraw();
}

void FromBg(const RECT& r) {
  for (int y = r.top; y < r.bottom; y++)
    memcpy(Main.bits + (size_t)y * PW + r.left, BgBuf.data() + (size_t)y * PW + r.left, (size_t)(r.right - r.left) * 4);
}

void SaveLyrBase() {
  RECT L = LyrPx();
  int w = L.right - L.left;
  LyrBase.resize((size_t)w * (L.bottom - L.top));
  for (int y = L.top; y < L.bottom; y++)
    memcpy(LyrBase.data() + (size_t)(y - L.top) * w, Main.bits + (size_t)y * PW + L.left, (size_t)w * 4);
}

void FromLyrBase(const RECT& r) {
  RECT L = LyrPx();
  int w = L.right - L.left;
  for (int y = r.top; y < r.bottom; y++)
    memcpy(Main.bits + (size_t)y * PW + r.left, LyrBase.data() + (size_t)(y - L.top) * w + (r.left - L.left),
           (size_t)(r.right - r.left) * 4);
}

// The lyrics fade out at the top and bottom of their column (the CSS mask of the Electron version).
void Mask(const RECT& r) {
  float top = kBar * K, H = std::max(1.f, PH - top);
  for (int y = r.top; y < r.bottom; y++) {
    float t = (y + 0.5f - top) / H;
    float m = t < 0.14f ? t / 0.14f : t > 0.8f ? (1 - t) / 0.2f : 1;
    if (m >= 1) continue;
    int mi = (int)(Clamp01(m) * 256);
    uint32_t* d = Main.bits + (size_t)y * PW;
    const uint32_t* b = BgBuf.data() + (size_t)y * PW;
    for (int x = r.left; x < r.right; x++) {
      uint32_t dv = d[x], bv = b[x];
      if (dv == bv) continue;
      uint32_t o = 0;
      for (int sh = 0; sh < 32; sh += 8) {
        int bc = (bv >> sh) & 255, dc = (dv >> sh) & 255;
        o |= (uint32_t)(bc + (((dc - bc) * mi) >> 8)) << sh;
      }
      d[x] = o;
    }
  }
}

// Scrim over everything below the title bar, then the drawer on top.
void DrawerOver(const RECT& r) {
  if (DrawerP <= 0 || !Drw.bits) return;
  int top = (int)std::lround(kBar * K);
  if (DrawerOpen) {
    for (int y = std::max<int>(r.top, top); y < r.bottom; y++) {
      uint32_t* d = Main.bits + (size_t)y * PW;
      for (int x = r.left; x < r.right; x++) {
        uint32_t v = d[x];
        d[x] = (v & 0xFF000000) | ((((v >> 16) & 255) * 166 >> 8) << 16) | ((((v >> 8) & 255) * 166 >> 8) << 8) |
               ((v & 255) * 166 >> 8);
      }
    }
  }
  int X0 = (int)std::lround(DrawerOrigin() * K), Y0 = top;
  int y0 = std::max<int>(r.top, Y0), y1 = std::min<int>(r.bottom, Y0 + Drw.h);
  int x0 = std::max<int>(r.left, X0), x1 = std::min<int>(r.right, X0 + Drw.w);
  for (int y = y0; y < y1; y++) {
    uint32_t* d = Main.bits + (size_t)y * PW;
    const uint32_t* s = Drw.bits + (size_t)(y - Y0) * Drw.w - X0;
    for (int x = x0; x < x1; x++) {
      uint32_t sv = s[x], sa = sv >> 24;
      if (!sa) continue;
      if (sa == 255) { d[x] = sv; continue; }
      uint32_t dv = d[x], inv = 255 - sa, o = 0;
      for (int sh = 0; sh < 32; sh += 8) o |= std::min<uint32_t>(255, ((sv >> sh) & 255) + (((dv >> sh) & 255) * inv) / 255) << sh;
      d[x] = o;
    }
  }
}

void Compose(RECT r) {
  if (!Main.bits || BgBuf.size() != (size_t)PW * PH) return;
  RECT full{0, 0, PW, PH};
  if (!IntersectRect(&r, &r, &full)) return;
  RECT L = LyrPx(), lr;
  bool lyr = IntersectRect(&lr, &r, &L) != 0;
  if (lyr && Mode != M_MSG && !LyrBaseOk) {
    UnionRect(&r, &r, &L);
    lr = L;
  }
  FromBg(r);
  if (lyr) {
    if (Mode == M_MSG) {
      BeginClip(lr);
      DrawMsg();
      EndClip();
    } else {
      if (!LyrBaseOk) {
        BeginClip(L);
        if (Mode == M_SYNCED) {
          for (int i = 0; i < (int)Lines.size(); i++)
            if (i != Active) DrawLine(i, false);
        } else {
          DrawPlain();
        }
        EndClip();
        SaveLyrBase();
        LyrBaseOk = true;
      } else {
        FromLyrBase(lr);
      }
      if (Mode == M_SYNCED && Active >= 0 && Active < (int)Lines.size()) {
        BeginClip(lr);
        DrawLine(Active, true);
        EndClip();
      }
    }
    Mask(lr);
  }
  RECT P = ProgPx(), pr;
  if (IntersectRect(&pr, &r, &P)) {
    BeginClip(pr);
    DrawProgress();
    EndClip();
  }
  DrawerOver(r);
  InvalidateRect(W, &r, FALSE);
}

void Redraw() {
  if (!Main.bits) return;
  UpdatePos();
  UpdateWords();
  if (!StaticOk) RenderStatic();
  Compose(RECT{0, 0, PW, PH});
}

// ---------------- Settings drawer ----------------

bool AddHot(RectF r, std::function<void()> click, std::function<void(float)> drag = nullptr, RectF track = {}, bool body = true) {
  int id = (int)DHots.size();
  DHots.push_back({r, track, std::move(click), std::move(drag), body});
  return id == DHover || id == DDrag;
}

void RowEnd() { DY += 9; }
void Section(const wchar_t* t) {
  DY += 22;
  std::wstring u = t;
  CharUpperBuffW(u.data(), (DWORD)u.size());
  DY += Text(u, DX0, DY, DBW, 11.5f, 700, White(0.45f)) + 6;
}
void Label(const std::wstring& t) {
  DY += 9;
  DY += Text(t, DX0, DY, DBW, 13.5f, 400, White(0.9f)) + 7;
}
void Hint(const std::wstring& t) {
  DY += 4;
  DY += Text(t, DX0, DY, DBW, 12, 400, White(0.45f), 0, true);
}
void Note(const std::wstring& t, float top) {
  DY += top;
  DY += Text(t, DX0, DY, DBW, 12.5f, 400, White(0.5f), 0, true);
}

void Seg(const std::wstring& label, const std::vector<std::wstring>& opts, int sel, std::function<void(int)> pick) {
  Label(label);
  const float h = 37;
  B->SetColor(White(0.06f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(DX0, DY, DX0 + DBW, DY + h), 10, 10), B.Get());
  int n = (int)opts.size();
  float bw = (DBW - 6 - (n - 1) * 4) / n;
  for (int i = 0; i < n; i++) {
    RectF b = D2D1::RectF(DX0 + 3 + i * (bw + 4), DY + 3, DX0 + 3 + i * (bw + 4) + bw, DY + h - 3);
    bool hov = AddHot(b, [pick, i] { pick(i); });
    if (i == sel || hov) {
      B->SetColor(i == sel ? White(1) : White(0.08f));
      RT->FillRoundedRectangle(D2D1::RoundedRect(b, 8, 8), B.Get());
    }
    TextC(opts[i], b, 12.5f, i == sel ? 600 : 400, i == sel ? Rgb(0x111111) : White(0.75f), 1);
  }
  DY += h;
  RowEnd();
}

void Range(const std::wstring& label, float v, float mn, float mx, float step, std::function<std::wstring(float)> fmt,
           std::function<void(float)> set) {
  Label(label);
  const float h = 20;
  RectF track = D2D1::RectF(DX0 + 8, DY, DX0 + DBW - 82 - 8, DY + h);
  bool hov = AddHot(D2D1::RectF(DX0, DY - 4, DX0 + DBW - 82, DY + h + 4), nullptr,
                    [mn, mx, step, set](float f) { set(mn + std::round(Clamp01(f) * (mx - mn) / step) * step); }, track);
  float f = Clamp01((v - mn) / (mx - mn)), cy = DY + h / 2, tx = track.left + (track.right - track.left) * f;
  B->SetColor(White(0.25f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, cy - 2, track.right, cy + 2), 2, 2), B.Get());
  B->SetColor(White(1));
  RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, cy - 2, tx, cy + 2), 2, 2), B.Get());
  RT->FillEllipse(D2D1::Ellipse({tx, cy}, hov ? 9.f : 8.f, hov ? 9.f : 8.f), B.Get());
  TextC(fmt(v), D2D1::RectF(DX0 + DBW - 70, DY, DX0 + DBW, DY + h), 12.5f, 400, White(0.7f), 2);
  DY += h;
  RowEnd();
}

void ColorRow(const std::wstring& label, uint32_t cur, std::function<void(uint32_t)> set) {
  Label(label);
  float x = DX0;
  RectF cb = D2D1::RectF(x, DY, x + 38, DY + 30);
  bool hov = AddHot(cb, [cur, set] {
    uint32_t c = cur;
    if (PickColor(c, W)) set(c);
  });
  B->SetColor(White(hov ? 0.5f : 0.25f));
  RT->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cb.left + 0.5f, cb.top + 0.5f, cb.right - 0.5f, cb.bottom - 0.5f), 8, 8), B.Get(), 1);
  B->SetColor(Rgb(cur));
  RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cb.left + 4, cb.top + 4, cb.right - 4, cb.bottom - 4), 5, 5), B.Get());
  x += 38 + 7;
  static const uint32_t sw[8] = {0xFFFFFF, 0xFFD84D, 0x1ED760, 0x5CE1FF, 0xFF5C8A, 0xB18CFF, 0xFF9F43, 0x14141C};
  for (uint32_t c : sw) {
    if (x + 22 > DX0 + DBW) break;
    float cx = x + 11, cy = DY + 15;
    AddHot(D2D1::RectF(x, DY + 4, x + 22, DY + 26), [c, set] { set(c); });
    bool on = c == cur;
    if (on) {
      B->SetColor(White(0.35f));
      RT->FillEllipse(D2D1::Ellipse({cx, cy}, 13, 13), B.Get());
    }
    B->SetColor(Rgb(c));
    RT->FillEllipse(D2D1::Ellipse({cx, cy}, 11, 11), B.Get());
    B->SetColor(on ? White(1) : White(0.15f));
    RT->DrawEllipse(D2D1::Ellipse({cx, cy}, 10, 10), B.Get(), 2);
    x += 22 + 7;
  }
  DY += 30;
  RowEnd();
}

void Switch(const std::wstring& label, bool on, std::function<void(bool)> set, const wchar_t* hint = nullptr) {
  DY += 9;
  const float h = 24;
  RectF sw = D2D1::RectF(DX0 + DBW - 42, DY, DX0 + DBW, DY + h);
  AddHot(sw, [on, set] { set(!on); });
  TextC(label, D2D1::RectF(DX0, DY, DX0 + DBW - 54, DY + h), 13.5f, 400, White(0.9f));
  B->SetColor(on ? Rgb(0x1ED760) : White(0.2f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(sw, 12, 12), B.Get());
  B->SetColor(White(1));
  RT->FillEllipse(D2D1::Ellipse({sw.left + 12 + (on ? 18.f : 0.f), DY + 12}, 9, 9), B.Get());
  DY += h;
  if (hint) Hint(hint);
  RowEnd();
}

POINT DrawerToScreen(float x, float y) {
  POINT p{(LONG)std::lround((x + DrawerOrigin()) * K), (LONG)std::lround((y + kBar) * K)};
  ClientToScreen(W, &p);
  return p;
}

void Select(const std::wstring& label, const std::wstring& value, std::function<void(RectF)> open) {
  Label(label);
  RectF r = D2D1::RectF(DX0, DY, DX0 + DBW, DY + 36);
  bool hov = AddHot(r, [open, r] { open(r); });
  B->SetColor(White(hov ? 0.12f : 0.08f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(r, 8, 8), B.Get());
  B->SetColor(White(0.15f));
  RT->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), 8, 8), B.Get(), 1);
  TextC(value, D2D1::RectF(r.left + 10, r.top, r.right - 32, r.bottom), 14, 400, White(1));
  Icon(IC_CHEVRON, r.right - 26, r.top + 11, 14, 24, false, White(0.7f), 2);
  DY += 36;
  RowEnd();
}

// A pill button; returns its size.
D2D1_SIZE_F Button(const std::wstring& t, float x, float y, bool compact, std::function<void()> click, bool measureOnly = false) {
  float fs = compact ? 12.5f : 13, px = compact ? 12.f : 16.f, py = compact ? 6.f : 9.f;
  float w = TextW(t, fs, 600) + 2 * px, h = fs * 1.33f + 2 * py;
  if (measureOnly) return {w, h};
  RectF r = D2D1::RectF(x, y, x + w, y + h);
  bool hov = AddHot(r, std::move(click));
  B->SetColor(White(hov ? 0.18f : 0.1f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(r, h / 2, h / 2), B.Get());
  TextC(t, r, fs, 600, White(1), 1);
  return {w, h};
}

void ActionButton(const std::wstring& t, std::function<void()> click) {
  DY += 24;
  DY += Button(t, DX0, DY, false, std::move(click)).height;
}

void StatusRow(const std::wstring& text, bool failed) {
  DY += 12;
  float bw = failed ? Button(L"Retry", 0, 0, true, nullptr, true).width + 10 : 0;
  TextC(text, D2D1::RectF(DX0, DY, DX0 + DBW - bw, DY + 28), 13, 400, White(0.7f));
  if (failed) Button(L"Retry", DX0 + DBW - bw + 10, DY, true, [] { RetryExtras(); });
  DY += 28;
}

const wchar_t* WeightName(float v) {
  static const wchar_t* n[] = {L"Light", L"Regular", L"Medium", L"Semibold", L"Bold", L"Extra bold", L"Black"};
  int i = std::clamp((int)std::lround(v / 100) - 3, 0, 6);
  return n[i];
}

const wchar_t* kFonts[] = {
    L"Segoe UI Variable Display", L"Segoe UI", L"Segoe Print", L"Segoe Script", L"Arial", L"Arial Black",
    L"Bahnschrift", L"Calibri", L"Cambria", L"Candara", L"Comic Sans MS", L"Consolas", L"Constantia", L"Corbel",
    L"Courier New", L"Franklin Gothic Medium", L"Gabriola", L"Georgia", L"Impact", L"Ink Free", L"Lucida Console",
    L"Palatino Linotype", L"Sitka Text", L"Sylfaen", L"Tahoma", L"Times New Roman", L"Trebuchet MS", L"Verdana"};

void FontMenu(RectF r, std::wstring& family, int* sizePx, int& weight) {
  HMENU m = CreatePopupMenu();
  int n = (int)(sizeof(kFonts) / sizeof(kFonts[0]));
  for (int i = 0; i < n; i++) AppendMenuW(m, MF_STRING | (family == kFonts[i] ? MF_CHECKED : 0), i + 1, kFonts[i]);
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(m, MF_STRING, 500, L"Other font…");
  POINT p = DrawerToScreen(r.left, r.bottom);
  UINT c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, W, nullptr);
  DestroyMenu(m);
  if (!c) return;
  if (c == 500) {
    if (!PickFont(family, sizePx, weight, W)) return;
  } else {
    family = kFonts[c - 1];
  }
  SettingsChanged(true);
}

void LangMenu(RectF r) {
  HMENU m = CreatePopupMenu();
  for (int i = 0; i < 22; i++) AppendMenuW(m, MF_STRING | (S.lang == kLangs[i].code ? MF_CHECKED : 0), i + 1, kLangs[i].name);
  POINT p = DrawerToScreen(r.left, r.bottom);
  UINT c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, W, nullptr);
  DestroyMenu(m);
  if (!c) return;
  S.lang = kLangs[c - 1].code;
  LyricsOptionsChanged();
}

std::wstring LangName(const std::string& code) {
  for (int i = 0; i < 22; i++)
    if (code == kLangs[i].code) return kLangs[i].name;
  return Widen(code);
}

int RomMode = 1;  // remembered while romanization is off

void Changed() { SettingsChanged(true); }
std::function<void(float)> SetInt(int& v) {
  return [&v](float f) {
    int n = (int)std::lround(f);
    if (n != v) {
      v = n;
      SettingsChanged(false);
    }
  };
}
std::function<void(uint32_t)> SetColor(uint32_t& v) {
  return [&v](uint32_t c) {
    v = c;
    Changed();
  };
}
std::function<void(bool)> SetBool(bool& v) {
  return [&v](bool b) {
    v = b;
    Changed();
  };
}
std::wstring Pct(float v) { return std::to_wstring((int)std::lround(v)) + L"%"; }
std::wstring Px(float v) { return std::to_wstring((int)std::lround(v)) + L"px"; }

void TabLyrics() {
  Section(L"Theme");
  Seg(L"Background", {L"Album colors", L"Dark", L"Black", L"Custom"}, S.theme, [](int i) { S.theme = i; Changed(); });
  if (S.theme == 3) ColorRow(L"Background color", S.mainBg, SetColor(S.mainBg));
  ColorRow(L"Highlight color", S.mainSung, SetColor(S.mainSung));
  Section(L"Text");
  Select(L"Font", S.mainFont, [](RectF r) { FontMenu(r, S.mainFont, nullptr, S.mainWeight); });
  Range(L"Size", (float)S.mainSize, 60, 160, 5, Pct, SetInt(S.mainSize));
  Range(L"Weight", (float)S.mainWeight, 300, 900, 100, [](float v) { return std::wstring(WeightName(v)); }, SetInt(S.mainWeight));
  Seg(L"Alignment", {L"Left", L"Center"}, S.mainAlign, [](int i) { S.mainAlign = i; Changed(); });
  ActionButton(L"Reset lyrics appearance", [] {
    Settings d;
    S.theme = d.theme; S.mainBg = d.mainBg; S.mainSung = d.mainSung; S.mainFont = d.mainFont;
    S.mainSize = d.mainSize; S.mainWeight = d.mainWeight; S.mainAlign = d.mainAlign;
    Changed();
  });
}

void Preview() {
  DY += 14;
  float x0 = DX0, w = DBW;
  float cs = S.fontSize * 0.6f, ss = S.fontSize * 0.36f, innerW = w - 56;
  int al = S.align == 0 ? 0 : S.align == 2 ? 2 : 1;
  const wchar_t* fam = S.font.c_str();
  bool showTr = S.translate && S.trOverlay;
  auto cur = Lay(L"Here is how your lyrics will look", fam, cs, S.fontWeight, innerW, al, true, cs * 1.2f);
  auto tr = showTr ? Lay(L"Beginilah lirik kamu akan terlihat", fam, ss, 600, innerW, al, true) : nullptr;
  auto nx = S.showNext ? Lay(L"And this is the next line", fam, ss, S.fontWeight, innerW, al, true) : nullptr;
  float curH = Metrics(cur.Get()).height, trH = tr ? Metrics(tr.Get()).height : 0, nxH = nx ? Metrics(nx.Get()).height : 0;
  float panelH = 10 + curH + (tr ? 3 + trH : 0) + (nx ? 4 + nxH : 0) + 10;
  float total = 26 + panelH + 30;
  RectF box = D2D1::RectF(x0, DY, x0 + w, DY + total);

  // A light document on the left, a dark app on the right, both with "text" stripes.
  ComPtr<ID2D1RoundedRectangleGeometry> clip;
  ComPtr<ID2D1Layer> layer;
  gD2D->CreateRoundedRectangleGeometry(D2D1::RoundedRect(box, 12, 12), &clip);
  RT->CreateLayer(&layer);
  if (clip && layer) RT->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
  float mid = x0 + w / 2;
  B->SetColor(Rgb(0xF3F3F3));
  RT->FillRectangle(D2D1::RectF(x0, box.top, mid, box.bottom), B.Get());
  B->SetColor(Rgb(0x1F2430));
  RT->FillRectangle(D2D1::RectF(mid, box.top, box.right, box.bottom), B.Get());
  for (float y = box.top + 10; y + 3 <= box.bottom; y += 20) {
    B->SetColor(D2D1::ColorF(0, 0, 0, 0.28f));
    RT->FillRectangle(D2D1::RectF(x0, y, mid, y + 3), B.Get());
    B->SetColor(White(0.3f));
    RT->FillRectangle(D2D1::RectF(mid, y, box.right, y + 3), B.Get());
  }
  RectF panel = D2D1::RectF(x0 + 14, DY + 26, x0 + w - 14, DY + 26 + panelH);
  float rad = S.radius * 0.6f;
  B->SetColor(Rgb(S.bgColor, S.bgOpacity / 100.f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(panel, rad, rad), B.Get());

  float tx = panel.left + 14, y = panel.top + 10;
  float curY = y, trY = y + curH + 3, nxY = y + curH + (tr ? 3 + trH : 0) + 4;
  auto drawAll = [&](ID2D1Brush* b, float dx, float dy) {
    RT->DrawTextLayout({tx + dx, curY + dy}, cur.Get(), b);
    if (tr) RT->DrawTextLayout({tx + dx, trY + dy}, tr.Get(), b);
    if (nx) RT->DrawTextLayout({tx + dx, nxY + dy}, nx.Get(), b);
  };
  if (S.shadow > 0) {
    B->SetColor(D2D1::ColorF(0, 0, 0, S.shadow / 100.f * 0.6f));
    drawAll(B.Get(), 0, 2);
  }
  if (S.outline > 0) {
    static const float D8[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {0.7f, 0.7f}, {-0.7f, 0.7f}, {0.7f, -0.7f}, {-0.7f, -0.7f}};
    B->SetColor(Rgb(S.outlineColor));
    for (int i = 0; i < (S.outline <= 1 ? 4 : 8); i++) drawAll(B.Get(), D8[i][0] * S.outline, D8[i][1] * S.outline);
  }
  // Words: sung, being sung (40%), not yet sung.
  float un = S.unsungOpacity / 100.f;
  ComPtr<ID2D1SolidColorBrush> sung, unsung;
  RT->CreateSolidColorBrush(Rgb(S.sungColor), &sung);
  RT->CreateSolidColorBrush(Rgb(S.unsungColor, un), &unsung);
  UINT32 n = 0;
  cur->HitTestTextRange(17, 7, 0, 0, nullptr, 0, &n);
  std::vector<DWRITE_HIT_TEST_METRICS> m(std::max<UINT32>(n, 1));
  ComPtr<ID2D1LinearGradientBrush> grad;
  if (n && SUCCEEDED(cur->HitTestTextRange(17, 7, 0, 0, m.data(), n, &n))) {
    D2D1_GRADIENT_STOP st[2] = {{0, Rgb(S.sungColor)}, {1, Rgb(S.unsungColor, un)}};
    ComPtr<ID2D1GradientStopCollection> sc;
    RT->CreateGradientStopCollection(st, 2, &sc);
    float gx = tx + m[0].left + m[0].width * 0.4f;
    RT->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({gx, 0}, {gx + m[0].width * 0.06f, 0}), sc.Get(), &grad);
  }
  if (sung && unsung) {
    cur->SetDrawingEffect(sung.Get(), {0, 17});
    if (grad) cur->SetDrawingEffect(grad.Get(), {17, 7});
    cur->SetDrawingEffect(unsung.Get(), {24, 9});
  }
  RT->DrawTextLayout({tx, curY}, cur.Get(), B.Get());
  if (tr) {
    B->SetColor(Rgb(S.sungColor, 0.85f));
    RT->DrawTextLayout({tx, trY}, tr.Get(), B.Get());
  }
  if (nx) {
    B->SetColor(Rgb(S.unsungColor, std::max(0.45f, un * 0.9f)));
    RT->DrawTextLayout({tx, nxY}, nx.Get(), B.Get());
  }
  TextC(L"Preview (60% size) on light and dark windows", D2D1::RectF(x0, box.bottom - 20, x0 + w, box.bottom - 6), 11, 400,
        Rgb(0x888888), 1);
  if (clip && layer) RT->PopLayer();
  DY += total + 8;
}

void TabOverlay() {
  Preview();
  Switch(L"Show overlay", S.visible, [](bool v) { SetVisible(v); }, L"Ctrl+Alt+O");
  Section(L"Presets");
  {
    float x = DX0;
    DY += 6;
    for (int i = 0; i < 6; i++) {
      D2D1_SIZE_F sz = Button(kPresets[i].name, 0, 0, true, nullptr, true);
      if (x > DX0 && x + sz.width > DX0 + DBW) {
        x = DX0;
        DY += sz.height + 6;
      }
      Button(kPresets[i].name, x, DY, true, [i] { ApplyPreset(S, i); Changed(); });
      x += sz.width + 6;
    }
    DY += Button(L"A", 0, 0, true, nullptr, true).height + 6;
  }
  Section(L"Background");
  ColorRow(L"Background color", S.bgColor, SetColor(S.bgColor));
  Range(L"Background opacity", (float)S.bgOpacity, 0, 100, 1, Pct, SetInt(S.bgOpacity));
  Range(L"Corner radius", (float)S.radius, 0, 40, 1, Px, SetInt(S.radius));
  Section(L"Text");
  Select(L"Font", S.font, [](RectF r) { FontMenu(r, S.font, &S.fontSize, S.fontWeight); });
  Range(L"Size", (float)S.fontSize, 14, 96, 1, Px, SetInt(S.fontSize));
  Range(L"Weight", (float)S.fontWeight, 300, 900, 100, [](float v) { return std::wstring(WeightName(v)); }, SetInt(S.fontWeight));
  ColorRow(L"Sung text color", S.sungColor, SetColor(S.sungColor));
  ColorRow(L"Upcoming text color", S.unsungColor, SetColor(S.unsungColor));
  Range(L"Upcoming text opacity", (float)S.unsungOpacity, 0, 100, 1, Pct, SetInt(S.unsungOpacity));
  Section(L"Readability");
  Range(L"Outline width", (float)S.outline, 0, 6, 1, [](float v) { return v ? Px(v) : std::wstring(L"Off"); }, SetInt(S.outline));
  if (S.outline > 0) ColorRow(L"Outline color", S.outlineColor, SetColor(S.outlineColor));
  Range(L"Shadow", (float)S.shadow, 0, 100, 1, [](float v) { return v ? Pct(v) : std::wstring(L"Off"); }, SetInt(S.shadow));
  Section(L"Layout");
  Seg(L"Alignment", {L"Left", L"Center", L"Right"}, S.align, [](int i) { S.align = i; Changed(); });
  Switch(L"Show next line", S.showNext, SetBool(S.showNext));
  Switch(L"Always show song title", S.showTitle, SetBool(S.showTitle));
  ActionButton(L"Reset overlay", [] {
    Settings d;
    S.font = d.font; S.fontSize = d.fontSize; S.fontWeight = d.fontWeight; S.sungColor = d.sungColor;
    S.unsungColor = d.unsungColor; S.unsungOpacity = d.unsungOpacity; S.bgColor = d.bgColor; S.bgOpacity = d.bgOpacity;
    S.radius = d.radius; S.outline = d.outline; S.outlineColor = d.outlineColor; S.shadow = d.shadow; S.align = d.align;
    S.showNext = d.showNext; S.showTitle = d.showTitle;
    Changed();
  });
}

bool CurrentExtra(const Extra& x) { return x.key == gLyrKey && !gLyrKey.empty(); }

void TabLanguage() {
  if (S.romanization) RomMode = S.romanization;
  Section(L"Romanization (Japanese, Korean, Chinese…)");
  Switch(L"Show romanization", S.romanization != 0, [](bool v) { S.romanization = v ? RomMode : 0; LyricsOptionsChanged(); },
         L"Only appears when the lyrics use a non-Latin script.");
  if (S.romanization) {
    Seg(L"Display", {L"Below original", L"Replace original"}, S.romanization - 1, [](int i) { S.romanization = i + 1; LyricsOptionsChanged(); });
    Switch(L"In main window", S.romMain, [](bool v) { S.romMain = v; LyricsOptionsChanged(); });
    Switch(L"In overlay", S.romOverlay, [](bool v) { S.romOverlay = v; LyricsOptionsChanged(); });
  }
  {
    std::wstring t;
    bool failed = false;
    if (!S.romanization) t = L"Romanization is off.";
    else if (!CurrentExtra(gRom) || gRom.status == X_NONE) t = L"Waiting for lyrics…";
    else if (gRom.status == X_LOADING) t = L"Romanizing…";
    else if (gRom.status == X_SKIP) t = L"This song is already in Latin letters.";
    else if (gRom.status == X_DONE) t = L"Romanized ✓";
    else { t = L"Failed: " + Widen(gRom.err); failed = true; }
    StatusRow(t, failed);
  }
  Section(L"Translation");
  Switch(L"Show translation", S.translate, [](bool v) { S.translate = v; LyricsOptionsChanged(); });
  Select(L"Translate to", LangName(S.lang), [](RectF r) { LangMenu(r); });
  if (S.translate) {
    Switch(L"In main window", S.trMain, [](bool v) { S.trMain = v; LyricsOptionsChanged(); });
    Switch(L"In overlay", S.trOverlay, [](bool v) { S.trOverlay = v; LyricsOptionsChanged(); });
  }
  {
    std::wstring t;
    bool failed = false;
    if (!S.translate) t = L"Translation is off.";
    else if (!CurrentExtra(gTr) || gTr.status == X_NONE) t = L"Waiting for lyrics…";
    else if (gTr.status == X_LOADING) t = L"Translating…";
    else if (gTr.status == X_SKIP) t = L"This song is already in the selected language.";
    else if (gTr.status == X_DONE) t = L"Translated ✓";
    else { t = L"Failed: " + Widen(gTr.err); failed = true; }
    StatusRow(t, failed);
  }
  Note(L"Korean is romanized on your PC. Japanese, Chinese and translations use Google Translate’s free web service, "
       L"so the lyrics of the current song are sent to Google. Machine readings of kanji and machine translations can be wrong.",
       18);
}

void RenderDrawer();
void TabGeneral() {
  Note(L"Closing this window quits LyricDesk, overlay and tray icon included. To keep the lyrics on screen, switch to the overlay instead.", 12);
  DY += 6;
  Seg(L"Animation frame rate", {L"30 fps (light)", L"60 fps (smooth)"}, S.fps >= 60 ? 1 : 0, [](int i) { S.fps = i ? 60 : 30; Changed(); });
  DY -= 5;
  Hint(L"30 fps halves the redraw work of the overlay and this window; the karaoke fill is slightly less fluid.");
  RowEnd();
  Switch(L"Start with Windows", AutoStartOn(), [](bool v) { SetAutoStart(v); UiOnSettings(); });
  Section(L"Overlay");
  ActionButton(L"Move overlay to the default place", [] { ResetOverlayPosition(); });
  Section(L"Files");
  Note(L"All settings live in one text file that you can also edit by hand.", 6);
  ActionButton(L"Open settings file", [] { OpenSettingsFile(); });
}

void RenderDrawer() {
  if (!Main.bits) return;
  float dw = DrawerW();
  int w = (int)std::ceil((dw + 60) * K), h = std::max(1, PH - (int)std::lround(kBar * K));
  if ((Drw.w != w || Drw.h != h) && !Drw.Make(w, h)) return;
  memset(Drw.bits, 0, (size_t)w * h * 4);
  float H = h / K;
  Bind(Drw, K);
  RT->BeginDraw();
  // Shadow to the left of the panel (box-shadow: -20px 0 60px rgba(0,0,0,.4)).
  {
    D2D1_GRADIENT_STOP st[2] = {{0, D2D1::ColorF(0, 0, 0, 0)}, {1, D2D1::ColorF(0, 0, 0, 0.32f)}};
    ComPtr<ID2D1GradientStopCollection> sc;
    ComPtr<ID2D1LinearGradientBrush> lg;
    if (SUCCEEDED(RT->CreateGradientStopCollection(st, 2, &sc)) &&
        SUCCEEDED(RT->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {60, 0}), sc.Get(), &lg)))
      RT->FillRectangle(D2D1::RectF(0, 0, 60, H), lg.Get());
  }
  const float L = 60;
  B->SetColor(Rgb(0x12121A, 0.97f));
  RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(L, 0, L + dw + 20, H + 20), 14, 14), B.Get());
  B->SetColor(White(0.08f));
  RT->DrawLine({L + 0.5f, 14}, {L + 0.5f, H}, B.Get(), 1);
  DHots.clear();

  // Header and tabs
  TextC(L"Settings", D2D1::RectF(L + 22, 14, L + dw - 60, 48), 20, 700, White(1));
  RectF cb = D2D1::RectF(L + dw - 48, 14, L + dw - 14, 48);
  if (AddHot(cb, [] { OpenDrawer(false); }, nullptr, {}, false)) {
    B->SetColor(White(0.1f));
    RT->FillRoundedRectangle(D2D1::RoundedRect(cb, 8, 8), B.Get());
  }
  Icon(IC_CLOSE, cb.left + 11, cb.top + 11, 12, 12, false, White(1), 1.3f);
  const wchar_t* tabs[] = {L"Lyrics", L"Overlay", L"Language", L"General"};
  float x = L + 18;
  for (int i = 0; i < 4; i++) {
    float tw = TextW(tabs[i], 13.5f, 600) + 24;
    RectF r = D2D1::RectF(x, 62, x + tw, 100);
    bool hov = AddHot(r, [i] { Tab = i; DScroll = 0; RenderDrawer(); ComposeDrawer(); }, nullptr, {}, false);
    TextC(tabs[i], r, 13.5f, 600, White(i == Tab || hov ? 1 : 0.6f), 1);
    if (i == Tab) {
      B->SetColor(White(1));
      RT->FillRectangle(D2D1::RectF(r.left, 98, r.right, 100), B.Get());
    }
    x += tw + 4;
  }
  B->SetColor(White(0.08f));
  RT->FillRectangle(D2D1::RectF(L, 100, L + dw, 101), B.Get());

  // Body
  BodyTop = 101;
  BodyBottom = H;
  RT->PushAxisAlignedClip(D2D1::RectF(L, BodyTop, L + dw, BodyBottom), D2D1_ANTIALIAS_MODE_ALIASED);
  DX0 = L + 22;
  DBW = dw - 44;
  DY = BodyTop + 10 - DScroll;
  if (Tab == 0) TabLyrics();
  else if (Tab == 1) TabOverlay();
  else if (Tab == 2) TabLanguage();
  else TabGeneral();
  DY += 30;
  DContentH = DY + DScroll - BodyTop;
  float view = BodyBottom - BodyTop;
  if (DContentH > view) {
    float th = std::max(30.f, view * view / DContentH), ty = BodyTop + (view - th) * (DScroll / (DContentH - view));
    B->SetColor(White(0.15f));
    RT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(L + dw - 10, ty, L + dw - 2, ty + th), 4, 4), B.Get());
  }
  RT->PopAxisAlignedClip();
  RT->EndDraw();
  float maxS = std::max(0.f, DContentH - view);
  if (DScroll > maxS) {
    DScroll = maxS;
    RenderDrawer();
  }
}

int DrawerHotAt(float x, float y) {
  float lx = x - DrawerOrigin(), ly = y - kBar;
  for (int i = (int)DHots.size() - 1; i >= 0; i--) {
    const DHotR& h = DHots[i];
    if (In(h.r, lx, ly) && (!h.body || (ly >= BodyTop && ly < BodyBottom))) return i;
  }
  return -1;
}

void Frame();
void UpdateTimer();

}  // namespace

void ComposeDrawer() {
  if (!W) return;
  RECT r{(LONG)std::floor(DrawerOrigin() * K) - 1, (LONG)std::lround(kBar * K), PW, PH};
  Compose(r);
}

void OpenDrawer(bool open) {
  if (!W || open == DrawerOpen) return;
  DrawerOpen = open;
  DrawerFrom = DrawerP;
  DrawerT0 = NowMs();
  DrawerAnim = true;
  DHover = DPress = DDrag = -1;
  if (open) {
    DScroll = 0;
    RenderDrawer();
  }
  if (Hover >= H_PREV || HoverLine >= 0) {
    Hover = -1;
    HoverLine = -1;
    StaticOk = false;
    LyrBaseOk = false;
    Redraw();
  }
  Frame();
}

namespace {

// ---------------- Animation ----------------

bool NeedAnim() {
  return W && !IsIconic(W) && ((gHasTrack && gPlaying) || Scrolling || LinesAnim || DrawerAnim || ManualOff != 0);
}

void UpdateTimer() {
  bool need = NeedAnim();
  UINT iv = S.fps >= 60 ? 16 : 33;
  if (need && (!TimerOn || TimerIv != iv)) {
    SetTimer(W, TIMER_ANIM, iv, nullptr);
    TimerOn = true;
    TimerIv = iv;
  } else if (!need && TimerOn) {
    KillTimer(W, TIMER_ANIM);
    TimerOn = false;
  }
}

void Frame() {
  if (!W || !Main.bits) return;
  int64_t now = NowMs();
  float dt = (float)std::clamp<int64_t>(now - LastFrame, 1, 100);
  LastFrame = now;
  UpdatePos();
  bool full = false, lyr = false, prog = false;

  int64_t dur = gHasTrack ? gTrack.durationMs : 0;
  int fill = dur > 0 ? (int)((BarR.right - BarR.left) * K * std::min(1.0, (double)LastPos / dur)) : 0;
  std::wstring cur = FmtTime(LastPos);
  if (fill != LastFillPx || cur != LastTimeStr) {
    prog = true;
    LastFillPx = fill;
    LastTimeStr = cur;
  }

  if (DrawerAnim) {
    float t = (now - DrawerT0) / 280.f, to = DrawerOpen ? 1.f : 0.f;
    DrawerP = DrawerFrom + (to - DrawerFrom) * EaseOut(t);
    if (t >= 1) {
      DrawerP = to;
      DrawerAnim = false;
      if (!DrawerOpen) {
        Drw.Free();
        DHots.clear();
      }
    }
    full = true;
  }

  if (Mode == M_SYNCED && !Lines.empty()) {
    if (ManualOff != 0 && now > ManualUntil) {
      ManualOff = 0;
      ScrollToActive(false);
    }
    int idx = FindActive(LastLp);
    if (idx != Active) SetActive(idx);
    if (Scrolling) {
      float t = (now - ScrollT0) / (float)ScrollDur;
      float e = ScrollDur <= 120 ? Clamp01(t) : EaseOut(t);
      TrackY = ScrollFrom + (ScrollTo - ScrollFrom) * e;
      if (t >= 1) {
        TrackY = ScrollTo;
        Scrolling = false;
      }
      LyrBaseOk = false;
    }
    bool anim = false;
    float k = 1 - std::exp(-dt / 110.f);
    for (int i = 0; i < (int)Lines.size(); i++) {
      ULine& L = Lines[i];
      float ta, ts;
      LineTarget(i, ta, ts);
      if (L.a < 0) { L.a = ta; L.s = ts; continue; }
      if (std::fabs(L.a - ta) > 0.004f || std::fabs(L.s - ts) > 0.0005f) {
        L.a += (ta - L.a) * k;
        L.s += (ts - L.s) * k;
        anim = true;
      } else if (L.a != ta || L.s != ts) {
        L.a = ta;
        L.s = ts;
        anim = true;
      }
    }
    LinesAnim = anim;
    if (anim) LyrBaseOk = false;
    if (UpdateWords()) lyr = true;
    if (Active >= 0 && Lines[Active].line.interlude && gPlaying) lyr = true;
    if (!LyrBaseOk) lyr = true;
  }

  if (full) Compose(RECT{0, 0, PW, PH});
  else {
    if (lyr) Compose(LyrPx());
    if (prog) Compose(ProgPx());
  }
  UpdateTimer();
}

// ---------------- Window ----------------

void UpdateTitle() {
  std::wstring t = gHasTrack ? gTrack.title + L" · " + gTrack.artist + L" — LyricDesk" : L"LyricDesk";
  SetWindowTextW(W, t.c_str());
}

void Resize() {
  if (!RT || !W) return;
  RECT rc;
  GetClientRect(W, &rc);
  int w = rc.right, h = rc.bottom;
  if (w <= 0 || h <= 0) return;
  K = GetDpiForWindow(W) / 96.f;
  if (w == PW && h == PH && Main.bits && K == LastK) return;
  LastK = K;
  PW = w;
  PH = h;
  DW = w / K;
  DH = h / K;
  if (!Main.Make(w, h)) return;
  Bound = nullptr;
  BgBuf.assign((size_t)w * h, 0);
  Fmts.clear();
  Layout();
  PrepareArt();
  LayoutLines();
  SnapLyrics();
  BgSmall.Reset();
  StaticOk = false;
  LyrBaseOk = false;
  if (DrawerOpen || DrawerP > 0) RenderDrawer();
  Redraw();
  UpdateTimer();
}

void SavePlacement() {
  WINDOWPLACEMENT wp{sizeof(wp)};
  if (!GetWindowPlacement(W, &wp)) return;
  RECT r = wp.rcNormalPosition;
  S.mainX = r.left;
  S.mainY = r.top;
  S.mainW = r.right - r.left;
  S.mainH = r.bottom - r.top;
  S.hasMainBounds = S.mainW > 0 && S.mainH > 0;
  S.mainMax = wp.showCmd == SW_SHOWMAXIMIZED || (wp.showCmd == SW_SHOWMINIMIZED && (wp.flags & WPF_RESTORETOMAXIMIZED));
}

void FreeAll() {
  KillTimer(W, TIMER_ANIM);
  TimerOn = false;
  std::vector<ULine>().swap(Lines);
  std::vector<float>().swap(WP);
  std::vector<ComPtr<ID2D1LinearGradientBrush>>().swap(WG);
  std::vector<DHotR>().swap(DHots);
  std::vector<uint32_t>().swap(BgBuf);
  std::vector<uint32_t>().swap(LyrBase);
  std::vector<uint8_t>().swap(gArt);
  std::wstring().swap(LastTimeStr);
  NoteL.Reset();
  Stops.Reset();
  ArtSrc.Reset();
  ArtBmp.Reset();
  BgArt.Reset();
  BgSmall.Reset();
  ArtShadow.Reset();
  Fmts.clear();
  Geos.clear();
  Main.Free();
  Drw.Free();
  Bound = nullptr;
  B.Reset();
  SungB.Reset();
  UnsungB.Reset();
  RoundCap.Reset();
  RT.Reset();
  Wic.Reset();
  PW = PH = 0;
  LastK = 0;
  ArtBmpPx = ShadowPx = 0;
  DrawerOpen = DrawerAnim = false;
  DrawerP = 0;
  Hover = Press = HoverLine = PressLine = DHover = DPress = DDrag = -1;
  LastFillPx = -1;
  Pal[0] = 0x503C8C;
  Pal[1] = 0x8C325A;
  Pal[2] = 0x285078;
}

int HotAt(float x, float y) {
  int from = y < kBar ? H_SETTINGS : H_PREV, to = y < kBar ? H_CLOSE : H_OFFPLUS;
  for (int i = from; i <= to; i++)
    if (In(Hot[i], x, y)) {
      if (i == H_LOCK && !S.visible) return -1;
      return i;
    }
  return -1;
}

int LineAt(float x, float y) {
  if (Mode != M_SYNCED || x < ColW + 8 || x >= DW - 48 || y < kBar) return -1;
  for (int i = 0; i < (int)Lines.size(); i++) {
    const ULine& L = Lines[i];
    if (L.h <= 0 || L.line.interlude) continue;
    float top = kBar + TrackY + L.top;
    if (y >= top && y < top + L.h) return i;
  }
  return -1;
}

void SetHover(int hot, int line, int dhot) {
  if (hot != Hover) {
    int old = Hover;
    Hover = hot;
    bool prog = old == H_PROGRESS || hot == H_PROGRESS;
    bool stat = (old >= 0 && old != H_PROGRESS && old != H_OFFLABEL) || (hot >= 0 && hot != H_PROGRESS && hot != H_OFFLABEL);
    if (stat) {
      StaticOk = false;
      Redraw();
    } else if (prog) {
      Compose(ProgPx());
    }
  }
  if (line != HoverLine) {
    HoverLine = line;
    LyrBaseOk = false;
    Compose(LyrPx());
  }
  if (dhot != DHover) {
    DHover = dhot;
    RenderDrawer();
    ComposeDrawer();
  }
}

void OnMove(float x, float y) {
  if (DDrag >= 0 && DDrag < (int)DHots.size()) {
    const DHotR& h = DHots[DDrag];
    float lx = x - DrawerOrigin();
    float f = (lx - h.track.left) / std::max(1.f, h.track.right - h.track.left);
    auto fn = h.drag;
    fn(f);
    return;
  }
  if (Press >= 0 || PressLine >= 0) return;
  int hot = -1, line = -1, dhot = -1;
  if (y < kBar) hot = HotAt(x, y);
  else if (DrawerOpen) {
    if (x >= DrawerX()) dhot = DrawerHotAt(x, y);
  } else {
    hot = HotAt(x, y);
    if (hot == H_OFFLABEL) hot = -1;
    if (hot < 0) line = LineAt(x, y);
  }
  SetHover(hot, line, dhot);
}

void Click(int id, float x) {
  switch (id) {
    case H_SETTINGS: OpenDrawer(!DrawerOpen); break;
    case H_MIN: ShowWindow(W, SW_MINIMIZE); break;
    case H_MAX: ShowWindow(W, IsZoomed(W) ? SW_RESTORE : SW_MAXIMIZE); break;
    case H_CLOSE: QuitApp(); break;  // closing the main window quits the whole app, like the overlay's ✕
    case H_PREV: PlayerCommand("previous"); break;
    case H_PLAY: PlayerCommand("toggle"); break;
    case H_NEXT: PlayerCommand("next"); break;
    case H_PROGRESS:
      if (gHasTrack && gTrack.durationMs > 0)
        PlayerCommand("seek", (int64_t)(Clamp01((x - BarR.left) / (BarR.right - BarR.left)) * gTrack.durationMs));
      break;
    case H_OVERLAY:  // switch to the overlay: show it and close this window (freeing its memory)
      if (!S.visible) SetVisible(true);
      if (S.locked) SetLocked(false);  // unlocked, so its own Lock / Karaoke / Quit buttons can be used
      DestroyWindow(W);
      break;
    case H_TRANSLATE: S.translate = !S.translate; LyricsOptionsChanged(); break;
    case H_OFFMINUS: S.offsetMs = std::clamp(S.offsetMs - 100, -10000, 10000); SettingsChanged(true); break;
    case H_OFFPLUS: S.offsetMs = std::clamp(S.offsetMs + 100, -10000, 10000); SettingsChanged(true); break;
  }
}

void OnDown(float x, float y, bool dbl) {
  SetCapture(W);
  Press = PressLine = DPress = -1;
  ScrimPress = false;
  if (y < kBar) {
    Press = HotAt(x, y);
    return;
  }
  if (DrawerOpen) {
    if (x >= DrawerX()) {
      int id = DrawerHotAt(x, y);
      if (id >= 0 && DHots[id].drag) {
        DDrag = id;
        OnMove(x, y);
      } else {
        DPress = id;
      }
    } else {
      ScrimPress = true;
    }
    return;
  }
  Press = HotAt(x, y);
  if (dbl && Press == H_OFFLABEL) {
    Press = -1;
    S.offsetMs = 0;
    SettingsChanged(true);
    return;
  }
  if (Press < 0) PressLine = LineAt(x, y);
}

void OnUp(float x, float y) {
  if (GetCapture() == W) ReleaseCapture();
  if (DDrag >= 0) {
    DDrag = -1;
    SettingsChanged(true);
    return;
  }
  if (ScrimPress) {
    ScrimPress = false;
    if (x < DrawerX() && y >= kBar) OpenDrawer(false);
    return;
  }
  if (DPress >= 0) {
    int id = DrawerHotAt(x, y), p = DPress;
    DPress = -1;
    if (id == p && id < (int)DHots.size()) {
      auto fn = DHots[id].click;
      if (fn) fn();
    }
    return;
  }
  if (Press >= 0) {
    int p = Press;
    Press = -1;
    if (HotAt(x, y) == p) Click(p, x);
    if (W) OnMove(x, y);
    return;
  }
  if (PressLine >= 0) {
    int p = PressLine;
    PressLine = -1;
    if (LineAt(x, y) == p && p < (int)Lines.size())
      PlayerCommand("seek", std::max<int64_t>(0, (int64_t)Lines[p].line.time - S.offsetMs + 20));
  }
}

void OnWheel(float x, float y, int delta) {
  float dy = -delta / 120.f * 100;
  if (DrawerOpen && x >= DrawerX() && y >= kBar) {
    float maxS = std::max(0.f, DContentH - (BodyBottom - BodyTop));
    float s = std::clamp(DScroll + dy, 0.f, maxS);
    if (s != DScroll) {
      DScroll = s;
      DHover = -1;
      RenderDrawer();
      ComposeDrawer();
    }
    return;
  }
  if (DrawerOpen || x < ColW || y < kBar) return;
  if (Mode == M_SYNCED) {
    ManualOff -= dy;
    ManualUntil = NowMs() + 2500;
    ScrollToActive(true);
    Frame();
  } else if (Mode == M_PLAIN) {
    float s = std::clamp(PlainScroll + dy, 0.f, std::max(0.f, PlainH - (DH - kBar)));
    if (s != PlainScroll) {
      PlainScroll = s;
      LyrBaseOk = false;
      Compose(LyrPx());
    }
  }
}

float MX(LPARAM lp) { return GET_X_LPARAM(lp) / K; }
float MY(LPARAM lp) { return GET_Y_LPARAM(lp) / K; }
bool Tracking;

LRESULT CALLBACK Proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_NCCALCSIZE:
      if (wp) {
        if (IsZoomed(h)) {
          UINT dpi = GetDpiForWindow(h);
          int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          int fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
          auto* p = (NCCALCSIZE_PARAMS*)lp;
          p->rgrc[0].left += fx;
          p->rgrc[0].right -= fx;
          p->rgrc[0].top += fy;
          p->rgrc[0].bottom -= fy;
        }
        return 0;
      }
      break;
    case WM_NCHITTEST: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(h, &p);
      if (!IsZoomed(h)) {
        int b = (int)(6 * K);
        bool l = p.x < b, r = p.x >= PW - b, t = p.y < b, bt = p.y >= PH - b;
        if (t && l) return HTTOPLEFT;
        if (t && r) return HTTOPRIGHT;
        if (bt && l) return HTBOTTOMLEFT;
        if (bt && r) return HTBOTTOMRIGHT;
        if (l) return HTLEFT;
        if (r) return HTRIGHT;
        if (t) return HTTOP;
        if (bt) return HTBOTTOM;
      }
      if (p.y < kBar * K && p.x < (DW - 184) * K) return HTCAPTION;
      return HTCLIENT;
    }
    case WM_GETMINMAXINFO: {
      float k = GetDpiForWindow(h) / 96.f;
      auto* mm = (MINMAXINFO*)lp;
      mm->ptMinTrackSize = {(LONG)(780 * k), (LONG)(520 * k)};
      return 0;
    }
    case WM_SIZE:
      if (wp == SIZE_MINIMIZED) UpdateTimer();
      else {
        Resize();
        UpdateTimer();
        Frame();
      }
      return 0;
    case WM_DPICHANGED: {
      const RECT* r = (const RECT*)lp;
      SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
      Resize();
      return 0;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      HDC dc = BeginPaint(h, &ps);
      RECT& r = ps.rcPaint;
      if (Main.dc) BitBlt(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, Main.dc, r.left, r.top, SRCCOPY);
      else {
        HBRUSH br = CreateSolidBrush(RGB(11, 11, 16));
        FillRect(dc, &r, br);
        DeleteObject(br);
      }
      EndPaint(h, &ps);
      return 0;
    }
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        bool hand = (Hover >= 0 && Hover != H_OFFLABEL) || HoverLine >= 0 || DHover >= 0;
        SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE:
      if (!Tracking) {
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        Tracking = true;
      }
      OnMove(MX(lp), MY(lp));
      return 0;
    case WM_MOUSELEAVE:
      Tracking = false;
      if (DDrag < 0 && Press < 0) SetHover(-1, -1, -1);
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
      OnDown(MX(lp), MY(lp), msg == WM_LBUTTONDBLCLK);
      return 0;
    case WM_LBUTTONUP:
      OnUp(MX(lp), MY(lp));
      return 0;
    case WM_CAPTURECHANGED:
      if (DDrag >= 0) {
        DDrag = -1;
        SettingsChanged(true);
      }
      return 0;
    case WM_MOUSEWHEEL: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      ScreenToClient(h, &p);
      OnWheel(p.x / K, p.y / K, GET_WHEEL_DELTA_WPARAM(wp));
      return 0;
    }
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) OpenDrawer(false);
      else if (wp == VK_SPACE && !DrawerOpen) PlayerCommand("toggle");
      else if (wp == VK_RIGHT && GetKeyState(VK_CONTROL) < 0) PlayerCommand("next");
      else if (wp == VK_LEFT && GetKeyState(VK_CONTROL) < 0) PlayerCommand("previous");
      return 0;
    case WM_TIMER:
      if (wp == TIMER_ANIM) Frame();
      return 0;
    case WM_CLOSE:  // ✕, Alt+F4 or the taskbar: quit the whole app
      QuitApp();
      return 0;
    case WM_UI_CLOSE:  // the app closes only this window (switching to the overlay)
      DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      Closing = true;
      SavePlacement();
      FreeAll();
      MediaWantArt(false);
      W = nullptr;
      OverlayRefresh();  // the overlay comes back if it is on
      SettingsChanged(true);
      Closing = false;
      TrimMemory();
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

}  // namespace

// ---------------- Public ----------------

void UiRegisterClass() {
  WNDCLASSEXW wc{sizeof(wc)};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = Proc;
  wc.hInstance = gInst;
  wc.lpszClassName = kClass;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  LoadIconWithScaleDown(gInst, MAKEINTRESOURCEW(1), GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), &wc.hIcon);
  LoadIconWithScaleDown(gInst, MAKEINTRESOURCEW(1), GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), &wc.hIconSm);
  RegisterClassExW(&wc);
}

bool UiIsOpen() { return W != nullptr; }

void UiOpen(const wchar_t* tab) {
  if (!W) {
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(gD2D->CreateDCRenderTarget(&props, &RT))) return;
    RT->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    RT->CreateSolidColorBrush(White(1), &B);
    RT->CreateSolidColorBrush(White(1), &SungB);
    RT->CreateSolidColorBrush(White(1), &UnsungB);
    D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                  D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    gD2D->CreateStrokeStyle(sp, nullptr, 0, &RoundCap);

    W = CreateWindowExW(0, kClass, L"LyricDesk", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1180, 760,
                        nullptr, nullptr, gInst, nullptr);
    if (!W) {
      FreeAll();
      return;
    }
    OverlayRefresh();  // the overlay hides while the main window is open
    BOOL dark = TRUE;
    DwmSetWindowAttribute(W, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    int corner = 2;  // DWMWCP_ROUND
    DwmSetWindowAttribute(W, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof(corner));
    MARGINS mg{0, 0, 1, 0};
    DwmExtendFrameIntoClientArea(W, &mg);

    PrevS = S;
    LastPlaying = gPlaying;
    MediaWantArt(true);
    LoadArt();
    BuildLyrics();
    UpdateTitle();

    // Placement: the last one, or 1180x760 centered on the primary screen.
    WINDOWPLACEMENT wpl{sizeof(wpl)};
    GetWindowPlacement(W, &wpl);
    RECT r{S.mainX, S.mainY, S.mainX + S.mainW, S.mainY + S.mainH};
    if (!S.hasMainBounds || S.mainW < 300 || S.mainH < 200 || !MonitorFromRect(&r, MONITOR_DEFAULTTONULL)) {
      MONITORINFO mi{sizeof(mi)};
      GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &mi);
      RECT wa = mi.rcWork;
      float k = GetDpiForSystem() / 96.f;
      int w = std::min((int)(1180 * k), (int)((wa.right - wa.left) * 0.92f));
      int hh = std::min((int)(760 * k), (int)((wa.bottom - wa.top) * 0.92f));
      r.left = wa.left + (wa.right - wa.left - w) / 2;
      r.top = wa.top + (wa.bottom - wa.top - hh) / 2;
      r.right = r.left + w;
      r.bottom = r.top + hh;
    }
    wpl.rcNormalPosition = r;
    wpl.showCmd = S.mainMax ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
    wpl.flags = 0;
    SetWindowPlacement(W, &wpl);
    SetWindowPos(W, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
    Resize();
    Frame();
  } else if (IsIconic(W)) {
    ShowWindow(W, SW_RESTORE);
  }
  SetForegroundWindow(W);
  if (tab) {
    int t = !wcscmp(tab, L"overlay") ? 1 : !wcscmp(tab, L"language") ? 2 : !wcscmp(tab, L"general") ? 3 : 0;
    if (!DrawerOpen) {
      Tab = t;
      OpenDrawer(true);
    } else {
      Tab = t;
      DScroll = 0;
      RenderDrawer();
      ComposeDrawer();
    }
  }
}

void UiClose() {
  if (W) DestroyWindow(W);
}

void UiCloseSoon() {
  if (W) PostMessageW(W, WM_UI_CLOSE, 0, 0);
}

void UiOnTrack() {
  if (!W) return;
  UpdateTitle();
  LoadArt();
  PrepareArt();
  BuildLyrics();
  StaticOk = false;
  Redraw();
  UpdateTimer();
}

void UiOnPlayback() {
  if (!W) return;
  if (gPlaying != LastPlaying) {
    LastPlaying = gPlaying;
    StaticOk = false;
    Redraw();
  }
  Frame();
}

void UiOnLyrics() {
  if (!W) return;
  BuildLyrics();
  if (DrawerOpen) RenderDrawer();
  Redraw();
  UpdateTimer();
}

void UiOnArt() {
  if (!W) return;
  LoadArt();
  PrepareArt();
  StaticOk = false;
  Redraw();
}

void UiOnSettings() {
  if (!W || Closing || !Main.bits) return;
  bool look = S.mainFont != PrevS.mainFont || S.mainSize != PrevS.mainSize || S.mainWeight != PrevS.mainWeight ||
              S.mainAlign != PrevS.mainAlign;
  if (S.theme != PrevS.theme || S.mainBg != PrevS.mainBg) BgSmall.Reset();
  if (S.mainSung != PrevS.mainSung) {
    Stops.Reset();
    WG.assign(WG.size(), nullptr);
  }
  bool offset = S.offsetMs != PrevS.offsetMs;
  PrevS = S;
  Layout();
  if (look) {
    LayoutLines();
    SnapLyrics();
  } else if (offset) {
    Frame();
  }
  StaticOk = false;
  LyrBaseOk = false;
  if (DrawerOpen) RenderDrawer();
  Redraw();
  UpdateTimer();
}
