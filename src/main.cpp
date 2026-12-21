// LyricDesk (native): a floating karaoke lyrics overlay for the Spotify desktop app.
// One small process: a layered window drawn with Direct2D (software) + DirectWrite,
// Spotify read through the Windows media session, lyrics from LRCLIB.
#include "app.h"
#include "media.h"

#include <shellapi.h>
#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <thread>

#ifndef LD_MUTEX
#define LD_MUTEX L"Local\\LyricDeskNative"  // single-instance lock (tests build with another name)
#endif

enum : UINT {
  WM_APP_MEDIA = WM_APP + 1,
  WM_APP_LYRICS,
  WM_APP_ROMAN,
  WM_APP_TRANS,
  WM_APP_TRAY,
  WM_APP_SHOW,
};
enum { TIMER_FRAME = 1, TIMER_TRIM, TIMER_WATCH, TIMER_SAVE, TIMER_PEEK };

Settings S;
HINSTANCE gInst;
HWND gMain, gOv;
static HICON gIcon;
static NOTIFYICONDATAW gNid;
static UINT gTaskbarCreated;
static FILETIME gIniTime;

// ---------------- Playback ----------------

bool gHasTrack = false;
Track gTrack;
bool gPlaying = false;
std::vector<uint8_t> gArt;
std::wstring gArtKey;
static int64_t gProgress = 0, gReceivedAt = 0, gLocalCmdAt = 0;

// Interpolates the position between samples. Small drift is absorbed smoothly by running up to 12% faster or
// slower until it is gone (lyrics never jump or go backwards); a seek, pause or new track re-anchors at once.
// On pause Spotify reports a position about 0.3 s behind where playback stopped (and resumes from where it
// stopped), so a small step back at pause is ignored instead of moving the lyrics back.
struct Clock {
  int64_t base = 0, at = 0, duration = 0;
  int64_t slew = 0;  // correction (ms) still to be absorbed after `at`
  int64_t holdServer = -1, holdPos = 0;  // paused: Spotify's paused position and the position we keep instead
  bool playing = false;
  std::wstring id;
  int64_t Position() const {
    int64_t p = base;
    if (playing) {
      int64_t e = NowMs() - at;
      int64_t k = e * 12 / 100;
      p += e + (slew > 0 ? std::min(slew, k) : std::max(slew, -k));
    }
    if (duration) p = std::min(p, duration);
    return std::max<int64_t>(0, p);
  }
  void Sync() {
    if (!gHasTrack) { id.clear(); playing = false; slew = 0; holdServer = -1; return; }
    int64_t now = NowMs();
    int64_t server = gProgress + (gPlaying ? now - gReceivedAt : 0);
    int64_t cur = Position();
    int64_t drift = server - cur;
    bool sameTrack = gTrack.key == id;
    if (!gPlaying && sameTrack && drift < 0 && drift > -800) { holdServer = server; holdPos = cur; }
    else if (gPlaying || server != holdServer || !sameTrack) holdServer = -1;
    if (holdServer >= 0) {
      base = holdPos;
      slew = 0;
    } else if (!sameTrack || gPlaying != playing || !gPlaying || std::llabs(drift) > 1200) {
      base = server;
      slew = 0;
    } else {
      base = cur;
      slew = std::llabs(drift) > 20 ? drift : 0;
    }
    at = now;
    playing = gPlaying;
    id = gTrack.key;
    duration = gTrack.durationMs;
  }
};
static Clock gClock;
static int64_t Pos() { return gClock.Position() + S.offsetMs; }
int64_t ClockPosition() { return gClock.Position(); }

// ---------------- Lyrics state ----------------

struct LyricsMsg { std::wstring key; LyricsResult res; };
struct ExtraMsg {
  std::wstring key;
  std::string lang;
  bool ok = false, same = false;
  std::vector<std::wstring> lines;
  std::string err;
};

std::wstring gLyrKey;
LyricsResult gLyr;
Extra gRom, gTr;
static std::vector<DLine> gLines;
static int gActive = -2;
static bool gDirty = true;

// ---------------- Rendering state ----------------

ComPtr<ID2D1Factory> gD2D;
ComPtr<IDWriteFactory> gDW;
static ComPtr<ID2D1DCRenderTarget> gRT;
static ComPtr<ID2D1SolidColorBrush> gBrush, gSungB, gUnsungB;
static ComPtr<ID2D1GradientStopCollection> gStops;
static HDC gMemDC;
static HBITMAP gDib, gOldBmp;
static uint32_t* gBits;
static int gDibW, gDibH;
static std::vector<uint32_t> gBase;  // background + shadow + outline + static texts, reused every frame
static std::vector<uint32_t> gText;  // the same without the background, for line-change animations
// Line-change animation: the old lines move up and fade out while the new ones rise into place.
// gOld (the old lines, fully sung) and gScratch exist only while it runs.
static std::vector<uint32_t> gOld, gScratch;
static bool gAnim;
static ULONGLONG gAnimStart;
static const float kAnimMs = 450;
static float gOldNextY;            // where the old "next" line was (DIP), or -1
static std::wstring gOldNextText;  // and what it said
static int gX, gY, gW, gH;           // overlay window, physical pixels
static float gScale = 1;

struct Item {
  ComPtr<IDWriteTextLayout> layout;
  float x = 0, y = 0, h = 0;
  D2D1_COLOR_F color{};
  bool on = false;
};
enum { CUR_MSG, CUR_KARAOKE, CUR_DOTS };
static Item vTitle, vCur, vSub, vTr, vNext;
static int vKind = CUR_MSG;
static std::vector<WordRect> vBoxes;
static std::vector<float> vP;
static std::vector<ComPtr<ID2D1LinearGradientBrush>> vGrad;
static float vDotsX, vDotsY;
static std::wstring vNextText;  // the line vNext shows

// Mouse
static bool gHover, gHoverDirty, gTracking, gDrag;
static int gHoverBtn = -1, gPressBtn = -1, gDragEdge;
static bool gLockPeek;  // locked, and the cursor is on the lock button: it shows and takes the click that unlocks
static POINT gDragStart;
static RECT gDragRect;
static bool gTimerOn;
static bool gQuitting;  // no overlay pops up while the app closes the main window to quit
static UINT gTimerIv;

static void Tick();
static void OnTrackChanged();

void TrimMemory() {
  HEAP_OPTIMIZE_RESOURCES_INFORMATION info{HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0};
  HeapSetInformation(nullptr, HeapOptimizeResources, &info, sizeof(info));
  SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

static void Save() {
  SaveSettings(S);
  gIniTime = SettingsFileTime();
}

static D2D1_COLOR_F Rgb(uint32_t c, float a) {
  return D2D1::ColorF(((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f, a);
}
static float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float UnsungAlpha() { return S.unsungOpacity / 100.f; }
static D2D1_COLOR_F NextColor() { return Rgb(S.unsungColor, std::max(0.45f, UnsungAlpha() * 0.9f)); }

// ---------------- Display lines ----------------

static bool RomReady(bool ov) {
  return S.romanization && (ov ? S.romOverlay : S.romMain) && gRom.key == gLyrKey && gRom.status == X_DONE;
}
static bool TrReady(bool ov) {
  return S.translate && (ov ? S.trOverlay : S.trMain) && gTr.key == gLyrKey && gTr.lang == S.lang && gTr.status == X_DONE;
}

std::vector<DLine> BuildDisplay(bool forOverlay) {
  std::vector<DLine> gLines;  // shadows the overlay's list on purpose
  if (gLyr.status != LyrStatus::Synced || !gHasTrack || gLyrKey != gTrack.key) return gLines;
  bool rom = RomReady(forOverlay);
  bool replace = S.romanization == 2;
  bool tr = TrReady(forOverlay);
  for (size_t i = 0; i < gLyr.lines.size(); i++) {
    const Line& l = gLyr.lines[i];
    std::wstring rm = rom && i < gRom.lines.size() ? gRom.lines[i] : L"";
    DLine d;
    d.line = !rm.empty() && replace && !l.interlude ? RetimedLine(l, rm) : l;
    if (!l.interlude) {
      d.sub = rm.empty() ? L"" : replace ? l.text : rm;
      d.tr = tr && i < gTr.lines.size() ? gTr.lines[i] : L"";
    }
    gLines.push_back(std::move(d));
  }
  // Intro interlude when the first line starts late.
  if (!gLines.empty() && gLines[0].line.time > 4000) {
    DLine intro;
    intro.line.time = 0;
    intro.line.end = gLines[0].line.time;
    intro.line.interlude = true;
    gLines.insert(gLines.begin(), std::move(intro));
  }
  return gLines;
}

std::vector<DLine> BuildPlain() {
  std::vector<DLine> rows;
  if (gLyr.status != LyrStatus::Plain || !gHasTrack || gLyrKey != gTrack.key) return rows;
  bool rom = RomReady(false), replace = S.romanization == 2, tr = TrReady(false);
  for (size_t i = 0; i < gLyr.plain.size(); i++) {
    DLine d;
    std::wstring rm = rom && i < gRom.lines.size() ? gRom.lines[i] : L"";
    d.line.text = !rm.empty() && replace ? rm : gLyr.plain[i];
    d.sub = rm.empty() ? L"" : replace ? gLyr.plain[i] : rm;
    d.tr = tr && i < gTr.lines.size() ? gTr.lines[i] : L"";
    rows.push_back(std::move(d));
  }
  return rows;
}

static void RebuildLines() {
  gLines = BuildDisplay(true);
  gActive = -2;
  gDirty = true;
}

static int FindActive(int64_t pos) {
  int lo = 0, hi = (int)gLines.size() - 1, ans = -1;
  while (lo <= hi) {
    int mid = (lo + hi) / 2;
    if (gLines[mid].line.time <= pos) { ans = mid; lo = mid + 1; }
    else hi = mid - 1;
  }
  return ans;
}

static std::vector<std::wstring> LyricTexts() {
  if (gLyr.status == LyrStatus::Plain) return gLyr.plain;
  std::vector<std::wstring> t;
  for (auto& l : gLyr.lines) t.push_back(l.text);
  return t;
}

static bool HasText() {
  return (gLyr.status == LyrStatus::Synced || gLyr.status == LyrStatus::Plain) && gHasTrack && gLyrKey == gTrack.key;
}

static void MaybeRomanize() {
  if (!S.romanization || !(S.romOverlay || S.romMain) || !HasText()) return;
  if (gRom.key == gLyrKey && (gRom.status == X_LOADING || gRom.status == X_DONE || gRom.status == X_SKIP)) return;
  std::vector<std::wstring> texts = LyricTexts();
  gRom = Extra();
  gRom.key = gLyrKey;
  if (!NeedsRomanization(texts)) { gRom.status = X_SKIP; return; }
  gRom.status = X_LOADING;
  std::wstring key = gLyrKey;
  std::thread([key, texts] {
    auto* m = new ExtraMsg();
    m->key = key;
    m->ok = RomanizeLines(texts, m->lines, m->err);
    if (!PostMessageW(gMain, WM_APP_ROMAN, 0, (LPARAM)m)) delete m;
  }).detach();
}

static void MaybeTranslate() {
  if (!S.translate || !(S.trOverlay || S.trMain) || !HasText()) return;
  if (gTr.key == gLyrKey && gTr.lang == S.lang && (gTr.status == X_LOADING || gTr.status == X_DONE || gTr.status == X_SKIP)) return;
  gTr = Extra();
  gTr.key = gLyrKey;
  gTr.lang = S.lang;
  gTr.status = X_LOADING;
  std::wstring key = gLyrKey;
  std::string lang = S.lang;
  std::vector<std::wstring> texts = LyricTexts();
  std::thread([key, lang, texts] {
    auto* m = new ExtraMsg();
    m->key = key;
    m->lang = lang;
    m->ok = TranslateLines(texts, lang, m->lines, m->same, m->err);
    if (!PostMessageW(gMain, WM_APP_TRANS, 0, (LPARAM)m)) delete m;
  }).detach();
}

static void UpdateTooltip() {
  std::wstring tip = L"LyricDesk";
  if (gHasTrack) tip += L"\n" + gTrack.title + L" — " + gTrack.artist;
  if (tip.size() > 120) tip = tip.substr(0, 119) + L"…";
  wcscpy_s(gNid.szTip, tip.c_str());
  gNid.uFlags = NIF_TIP;
  Shell_NotifyIconW(NIM_MODIFY, &gNid);
}

static void OnTrackChanged() {
  gLyrKey = gTrack.key;
  gLyr = LyricsResult();
  gLyr.status = LyrStatus::Loading;
  gRom = Extra();
  gTr = Extra();
  std::vector<uint8_t>().swap(gArt);
  gArtKey.clear();
  RebuildLines();
  UpdateTooltip();
  UiOnTrack();
  TrackInfo ti{gTrack.title, gTrack.artist, gTrack.album, gTrack.durationMs};
  std::wstring key = gTrack.key;
  std::thread([ti, key] {
    auto* m = new LyricsMsg{key, FetchLyrics(ti)};
    if (!PostMessageW(gMain, WM_APP_LYRICS, 0, (LPARAM)m)) delete m;
  }).detach();
}

static void OnMedia(MediaSample* d) {
  if (!d->ok) return;  // keep showing the last state; the reader retries by itself
  if (!d->found || d->title.empty()) {
    if (gHasTrack) {
      gHasTrack = false;
      gPlaying = false;
      gLyrKey.clear();
      gLyr = LyricsResult();
      RebuildLines();
      gClock.Sync();
      UpdateTooltip();
      UiOnTrack();
    }
    Tick();
    return;
  }
  Track t;
  t.title = d->title;
  t.artist = d->artist;
  t.album = d->album;
  t.durationMs = d->durationMs;
  t.key = t.title + L"|" + t.artist + L"|" + t.album + L"|" + std::to_wstring((d->durationMs + 500) / 1000);
  bool same = gHasTrack && gTrack.key == t.key;
  // Right after a play/pause, Windows may still report the old state for a moment.
  if (same && NowMs() - gLocalCmdAt < 1500 && d->lastUpdated <= gLocalCmdAt) return;
  // Spotify reports a pause or resume before it updates the timeline: until the timeline catches up,
  // carry on from the current position instead of from the old report (which would jump back or ahead).
  static int64_t sUpd = -1;
  static bool sUpdPlaying = false;
  bool stale = same && d->lastUpdated == sUpd && d->playing != sUpdPlaying;
  if (!stale) { sUpd = d->lastUpdated; sUpdPlaying = d->playing; }
  int64_t cur = gClock.Position();
  gHasTrack = true;
  gPlaying = d->playing;
  gProgress = stale ? cur
                    : d->positionMs + (d->playing && d->lastUpdated ? std::max<int64_t>(0, d->now - d->lastUpdated) : 0);
  gReceivedAt = stale ? NowMs() : d->now;
  if (!same) {
    gTrack = t;
    OnTrackChanged();
  }
  if (!d->art.empty()) {
    gArt = std::move(d->art);
    gArtKey = gTrack.key;
    UiOnArt();
  }
  gClock.Sync();
  Tick();
  UiOnPlayback();
}

void PlayerCommand(const char* cmd, int64_t arg) {
  if (!strcmp(cmd, "seek")) {
    if (!gHasTrack) return;
    gProgress = std::max<int64_t>(0, gTrack.durationMs ? std::min(arg, gTrack.durationMs) : arg);
    gReceivedAt = NowMs();
    gLocalCmdAt = NowMs();
    gClock.Sync();
    Tick();
    UiOnPlayback();
    MediaCommand("seek " + std::to_string(gProgress));
    return;
  }
  if (!strcmp(cmd, "toggle") && gHasTrack) {
    gProgress = gClock.Position();
    gReceivedAt = NowMs();
    gPlaying = !gPlaying;
    gLocalCmdAt = NowMs();
    gClock.Sync();
    Tick();
    UiOnPlayback();
  }
  MediaCommand(cmd);
}

// ---------------- Layout ----------------

static Item MakeItem(const std::wstring& text, float size, int weight, bool wrap, float left, float maxW, float lineH,
                     D2D1_COLOR_F color) {
  Item it;
  it.on = true;
  it.color = color;
  it.x = left;
  ComPtr<IDWriteTextFormat> f;
  if (FAILED(gDW->CreateTextFormat(S.font.c_str(), nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL,
                                   DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f)))
    gDW->CreateTextFormat(L"Segoe UI", nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL,
                          DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
  f->SetTextAlignment(S.align == 0 ? DWRITE_TEXT_ALIGNMENT_LEADING
                      : S.align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                     : DWRITE_TEXT_ALIGNMENT_CENTER);
  f->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
  f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineH, lineH * 0.8f);
  if (!wrap) {
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> sign;
    gDW->CreateEllipsisTrimmingSign(f.Get(), &sign);
    f->SetTrimming(&trim, sign.Get());
  }
  gDW->CreateTextLayout(text.c_str(), (UINT32)text.size(), f.Get(), maxW, 100000.f, &it.layout);
  DWRITE_TEXT_METRICS m{};
  it.layout->GetMetrics(&m);
  it.h = m.height;
  return it;
}

static std::wstring MessageText() {
  if (!gHasTrack) return L"Nothing playing in Spotify";
  switch (gLyr.status) {
    case LyrStatus::Loading: return L"Loading lyrics…";
    case LyrStatus::Instrumental: return L"♪ Instrumental";
    case LyrStatus::Plain: return gTrack.title + L" — no synced lyrics";
    case LyrStatus::Error: return gTrack.title + L" — couldn't load lyrics (offline?)";
    default: return gTrack.title + L" — no lyrics found";
  }
}

static void BuildView() {
  vTitle = vCur = vSub = vTr = vNext = Item();
  vNextText.clear();
  vBoxes.clear();
  vP.clear();
  vGrad.clear();
  float Wd = gW / gScale, Hd = gH / gScale;
  float left = 4 + 22, right = Wd - 4 - 22, top = 4 + 12, bottom = Hd - 4 - 12;
  float maxW = std::max(10.f, right - left);
  float size = (float)S.fontSize;
  int wt = S.fontWeight;
  D2D1_COLOR_F unsung = Rgb(S.unsungColor, UnsungAlpha()), trc = Rgb(S.sungColor, 0.85f), next = NextColor();

  gSungB->SetColor(Rgb(S.sungColor, 1));
  gUnsungB->SetColor(unsung);
  D2D1_GRADIENT_STOP stops[2] = {{0, Rgb(S.sungColor, 1)}, {1, unsung}};
  gStops.Reset();
  gRT->CreateGradientStopCollection(stops, 2, &gStops);

  if (S.showTitle && gHasTrack) {
    float ts = std::max(11.f, size * 0.32f);
    vTitle = MakeItem(gTrack.title + L" — " + gTrack.artist, ts, wt, false, left, maxW, ts * 1.25f, next);
  }

  if (!gLines.empty()) {
    const DLine* l = gActive >= 0 ? &gLines[gActive] : nullptr;
    if (!l || l->line.interlude) {
      vKind = CUR_DOTS;
      vCur.on = true;
      vCur.h = size * 1.2f;
    } else {
      vKind = CUR_KARAOKE;
      std::wstring text;
      for (auto& w : l->line.words) {
        vBoxes.push_back({(UINT32)text.size(), (UINT32)w.text.size(), 0, 0, 0, 0});
        text += w.text;
      }
      vCur = MakeItem(text, size, wt, true, left, maxW, size * 1.2f, unsung);
      for (auto& b : vBoxes) {
        UINT32 n = 0;
        vCur.layout->HitTestTextRange(b.pos, b.len, 0, 0, nullptr, 0, &n);
        if (!n) continue;
        std::vector<DWRITE_HIT_TEST_METRICS> m(n);
        if (SUCCEEDED(vCur.layout->HitTestTextRange(b.pos, b.len, 0, 0, m.data(), n, &n))) {
          b.left = m[0].left;
          b.width = m[0].width;
          b.top = m[0].top;
          b.height = m[0].height;
        }
      }
      vP.assign(vBoxes.size(), -1000);
      vGrad.resize(vBoxes.size());
      if (!l->sub.empty()) vSub = MakeItem(l->sub, size * 0.62f, 700, true, left, maxW, size * 0.62f * 1.25f, trc);
      if (!l->tr.empty()) vTr = MakeItem(l->tr, size * 0.58f, 600, true, left, maxW, size * 0.58f * 1.25f, trc);
    }
    if (S.showNext) {
      size_t n = gActive + 1;
      while (n < gLines.size() && gLines[n].line.interlude) n++;
      if (n < gLines.size() && !gLines[n].line.text.empty()) vNextText = gLines[n].line.text;
      if (!vNextText.empty())
        vNext = MakeItem(vNextText, size * 0.6f, wt, false, left, maxW, size * 0.6f * 1.25f, next);
    }
  } else {
    vKind = CUR_MSG;
    vCur = MakeItem(MessageText(), size * 0.6f, wt, true, left, maxW, size * 1.2f, next);
  }

  // Stack the parts and center them vertically.
  struct Part { Item* it; float gap; };
  Part parts[] = {{&vTitle, 0}, {&vCur, 4}, {&vSub, 3}, {&vTr, 4}, {&vNext, 6}};
  float total = 0;
  bool first = true;
  for (auto& p : parts) {
    if (!p.it->on) continue;
    total += (first ? 0 : p.gap) + p.it->h;
    first = false;
  }
  float y = top + ((bottom - top) - total) / 2;
  first = true;
  for (auto& p : parts) {
    if (!p.it->on) continue;
    y += first ? 0 : p.gap;
    p.it->y = y;
    y += p.it->h;
    first = false;
  }
  if (vKind == CUR_DOTS) {
    float w = size * 1.5f;  // 3 dots of 0.3em with 0.3em gaps
    vDotsX = S.align == 0 ? left : S.align == 2 ? right - w : (left + right - w) / 2;
    vDotsY = vCur.y + size * 0.6f;
  }
}

// ---------------- Drawing ----------------

static void FreeSurface() {
  if (gMemDC) {
    SelectObject(gMemDC, gOldBmp);
    DeleteObject(gDib);
    DeleteDC(gMemDC);
  }
  gMemDC = nullptr;
  gDib = nullptr;
  gBits = nullptr;
  gDibW = gDibH = 0;
  std::vector<uint32_t>().swap(gBase);
  std::vector<uint32_t>().swap(gText);
  std::vector<uint32_t>().swap(gOld);
  std::vector<uint32_t>().swap(gScratch);
  gAnim = false;
  vTitle = vCur = vSub = vTr = vNext = Item();
  std::vector<ComPtr<ID2D1LinearGradientBrush>>().swap(vGrad);
}

static bool EnsureSurface() {
  if (gDib && gDibW == gW && gDibH == gH) return true;
  FreeSurface();
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = gW;
  bi.bmiHeader.biHeight = -gH;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  gMemDC = CreateCompatibleDC(nullptr);
  gDib = CreateDIBSection(gMemDC, &bi, DIB_RGB_COLORS, (void**)&gBits, nullptr, 0);
  if (!gDib) { DeleteDC(gMemDC); gMemDC = nullptr; return false; }
  gOldBmp = (HBITMAP)SelectObject(gMemDC, gDib);
  gDibW = gW;
  gDibH = gH;
  gRT->SetDpi(96 * gScale, 96 * gScale);
  RECT rc{0, 0, gW, gH};
  gRT->BindDC(gMemDC, &rc);
  gBase.assign((size_t)gW * gH, 0);
  gText.assign((size_t)gW * gH, 0);
  return true;
}

static void DrawItem(const Item& it, ID2D1Brush* brush, float dx = 0, float dy = 0) {
  if (it.on && it.layout) gRT->DrawTextLayout(D2D1::Point2F(it.x + dx, it.y + dy), it.layout.Get(), brush);
}

static void DrawDots(float progress, bool animate, ID2D1SolidColorBrush* fixedBrush) {
  float size = (float)S.fontSize;
  double t = GetTickCount64() / 1000.0;
  for (int k = 0; k < 3; k++) {
    float scale = 1;
    if (animate) {
      double ph = (t - 0.2 * k) / 2.4;
      scale = 1 + 0.25f * (float)(0.5 - 0.5 * std::cos(2 * 3.14159265 * (ph - std::floor(ph))));
    }
    float r = size * 0.15f * scale;
    float cx = vDotsX + size * 0.15f + k * size * 0.6f;
    if (fixedBrush) {
      gRT->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, vDotsY), r, r), fixedBrush);
    } else {
      gBrush->SetColor(Rgb(S.sungColor, 0.35f + Clamp01(progress * 3 - k) * 0.65f));
      gRT->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, vDotsY), r, r), gBrush.Get());
    }
  }
}

// Three box blurs ~ a Gaussian blur, on an alpha mask.
static void BlurAlpha(std::vector<uint8_t>& a, int W, int H, float sigma) {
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

static void DrawAllText(ID2D1SolidColorBrush* b, float dx, float dy, bool withKaraoke = true) {
  DrawItem(vTitle, b, dx, dy);
  if (vKind == CUR_MSG || (vKind == CUR_KARAOKE && withKaraoke)) DrawItem(vCur, b, dx, dy);
  DrawItem(vSub, b, dx, dy);
  DrawItem(vTr, b, dx, dy);
  DrawItem(vNext, b, dx, dy);
}

// The overlay's background. Unlocked, every pixel gets alpha 1/255 so the whole overlay can be grabbed.
static void DrawBackground() {
  std::fill(gBits, gBits + (size_t)gW * gH, S.locked ? 0u : 0x01000000u);
  if (S.bgOpacity > 0) {
    float Wd = gW / gScale, Hd = gH / gScale;
    gRT->BeginDraw();
    gBrush->SetColor(Rgb(S.bgColor, S.bgOpacity / 100.f));
    gRT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(4, 4, Wd - 4, Hd - 4), (float)S.radius, (float)S.radius),
                              gBrush.Get());
    gRT->EndDraw();
  }
}

// Draws a premultiplied layer over the surface ("over"), moved down by dy pixels, with opacity a (0-256);
// only its first `rows` rows.
static void BlendLayer(const std::vector<uint32_t>& layer, int dy, int a, int rows = INT_MAX) {
  if (a <= 0 || layer.size() != (size_t)gW * gH) return;
  for (int y = std::max(0, dy); y < std::min(gH, std::min(gH, rows) + dy); y++) {
    const uint32_t* src = &layer[(size_t)(y - dy) * gW];
    uint32_t* dst = gBits + (size_t)y * gW;
    for (int x = 0; x < gW; x++) {
      uint32_t p = src[x];
      if (!p) continue;
      uint32_t sa = ((p >> 24) * a) >> 8;
      uint32_t inv = 255 - sa, d = dst[x];
      uint32_t ra = sa + ((d >> 24) * inv) / 255;
      uint32_t rr = ((((p >> 16) & 255) * a) >> 8) + (((d >> 16) & 255) * inv) / 255;
      uint32_t rg = ((((p >> 8) & 255) * a) >> 8) + (((d >> 8) & 255) * inv) / 255;
      uint32_t rb = (((p & 255) * a) >> 8) + ((d & 255) * inv) / 255;
      dst[x] = (std::min(ra, 255u) << 24) | (std::min(rr, 255u) << 16) | (std::min(rg, 255u) << 8) | std::min(rb, 255u);
    }
  }
}

// Everything that stays the same while one lyric line is showing.
static void RenderBase() {
  if (!EnsureSurface()) return;
  size_t N = (size_t)gW * gH;

  // 1. Soft shadow: blur of the text shapes.
  std::vector<uint8_t> shadow;
  if (S.shadow > 0) {
    std::fill(gBits, gBits + N, 0u);
    gRT->BeginDraw();
    gBrush->SetColor(D2D1::ColorF(1, 1, 1, 1));
    DrawAllText(gBrush.Get(), 0, 0);
    if (vKind == CUR_DOTS) DrawDots(0, false, gBrush.Get());
    gRT->EndDraw();
    shadow.resize(N);
    for (size_t i = 0; i < N; i++) shadow[i] = (uint8_t)(gBits[i] >> 24);
    BlurAlpha(shadow, gW, gH, (2 + S.shadow / 8.f) / 2 * gScale);
  }

  // 2. Text layer on transparent: the shadow, then outline and the texts that don't animate.
  std::fill(gBits, gBits + N, 0u);
  if (!shadow.empty()) {
    int dy = (int)std::lround(2 * gScale);
    float k = S.shadow / 100.f;
    for (int y = dy; y < gH; y++) {
      const uint8_t* src = &shadow[(size_t)(y - dy) * gW];
      uint32_t* dst = gBits + (size_t)y * gW;
      for (int x = 0; x < gW; x++) dst[x] = (uint32_t)(src[x] * k) << 24;
    }
  }
  gRT->BeginDraw();
  if (S.outline > 0) {
    static const float D8[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {0.7f, 0.7f}, {-0.7f, 0.7f}, {0.7f, -0.7f}, {-0.7f, -0.7f}};
    int nd = S.outline <= 1 ? 4 : 8;
    gBrush->SetColor(Rgb(S.outlineColor, 1));
    for (int i = 0; i < nd; i++) DrawAllText(gBrush.Get(), D8[i][0] * S.outline, D8[i][1] * S.outline, false);
  }
  for (Item* it : {&vTitle, &vSub, &vTr, &vNext}) {
    if (!it->on) continue;
    gBrush->SetColor(it->color);
    DrawItem(*it, gBrush.Get());
  }
  if (vKind == CUR_MSG) {
    gBrush->SetColor(vCur.color);
    DrawItem(vCur, gBrush.Get());
  }
  gRT->EndDraw();
  memcpy(gText.data(), gBits, N * 4);

  // 3. Background with the text layer over it.
  DrawBackground();
  BlendLayer(gText, 0, 256);
  memcpy(gBase.data(), gBits, N * 4);
}

// Hover buttons from the right: 0 quit, 1 lock, 2 karaoke (a microphone; opens the main window).
static D2D1_RECT_F ButtonRect(int i) {
  float r = gW / gScale - 4 - 6 - i * 28;
  return D2D1::RectF(r - 26, 8, r, 34);
}

// The microphone's cradle: a half circle under the head, centered on (0, 0).
static ComPtr<ID2D1PathGeometry> gMicArc;
static ID2D1PathGeometry* MicArc() {
  if (gMicArc) return gMicArc.Get();
  ComPtr<ID2D1GeometrySink> sk;
  if (FAILED(gD2D->CreatePathGeometry(&gMicArc)) || FAILED(gMicArc->Open(&sk))) return gMicArc.Get();
  sk->BeginFigure({-6, -2}, D2D1_FIGURE_BEGIN_HOLLOW);
  sk->AddArc(D2D1::ArcSegment({6, -2}, {6, 6}, 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
  sk->EndFigure(D2D1_FIGURE_END_OPEN);
  sk->Close();
  return gMicArc.Get();
}

static void DrawButton(int i) {
  D2D1_RECT_F r = ButtonRect(i);
  gBrush->SetColor(D2D1::ColorF(0, 0, 0, gHoverBtn == i ? 0.75f : 0.45f));
  gRT->FillRoundedRectangle(D2D1::RoundedRect(r, 8, 8), gBrush.Get());
  float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
  gBrush->SetColor(D2D1::ColorF(1, 1, 1, 1));
  if (i == 0) {
    gRT->DrawLine({cx - 4.5f, cy - 4.5f}, {cx + 4.5f, cy + 4.5f}, gBrush.Get(), 1.8f);
    gRT->DrawLine({cx + 4.5f, cy - 4.5f}, {cx - 4.5f, cy + 4.5f}, gBrush.Get(), 1.8f);
  } else if (i == 1) {
    gRT->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 3.5f, cy - 7, cx + 3.5f, cy + 1), 3.5f, 3.5f), gBrush.Get(), 1.8f);
    gRT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 5.5f, cy - 1.5f, cx + 5.5f, cy + 6.5f), 1.5f, 1.5f), gBrush.Get());
  } else {
    gRT->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - 3, cy - 8, cx + 3, cy + 1.5f), 3, 3), gBrush.Get());
    D2D1_MATRIX_3X2_F old;
    gRT->GetTransform(&old);
    gRT->SetTransform(D2D1::Matrix3x2F::Translation(cx, cy) * old);
    gRT->DrawGeometry(MicArc(), gBrush.Get(), 1.6f);
    gRT->SetTransform(old);
    gRT->DrawLine({cx, cy + 4}, {cx, cy + 7.5f}, gBrush.Get(), 1.6f);
    gRT->DrawLine({cx - 3.5f, cy + 7.5f}, {cx + 3.5f, cy + 7.5f}, gBrush.Get(), 1.6f);
  }
}

static void DrawHover() {
  float Wd = gW / gScale, Hd = gH / gScale;
  gBrush->SetColor(D2D1::ColorF(1, 1, 1, 0.25f));
  gRT->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(4.5f, 4.5f, Wd - 4.5f, Hd - 4.5f), (float)S.radius, (float)S.radius),
                            gBrush.Get(), 1);
  for (int i = 0; i < 3; i++) DrawButton(i);
}

// ---------------- Rising words (overlay and main window) ----------------

void DrawRisingWords(ID2D1RenderTarget* rt, IDWriteTextLayout* layout, D2D1_POINT_2F at, const std::vector<WordRect>& boxes,
                     ID2D1Brush* const* fill, const float* rise, const float* glow, D2D1_COLOR_F glowColor, float glowR,
                     float outline, D2D1_COLOR_F outlineColor, ID2D1SolidColorBrush* tmp) {
  size_t n = boxes.size();
  if (!n) return;
  UINT32 all = boxes.back().pos + boxes.back().len;
  // Runs of neighbouring words on one row at the same height: drawn with one clip each.
  struct Run { size_t a, b; float rise; };
  std::vector<Run> runs;
  for (size_t i = 0; i < n; i++) {
    if (!runs.empty() && std::fabs(boxes[i].top - boxes[runs.back().a].top) < 0.5f &&
        std::fabs(rise[i] - runs.back().rise) < 0.01f)
      runs.back().b = i + 1;
    else
      runs.push_back({i, i + 1, rise[i]});
  }
  auto clip = [&](size_t a, size_t b, float r, float pad) {
    const WordRect &f = boxes[a], &l = boxes[b - 1];
    rt->PushAxisAlignedClip(D2D1::RectF(at.x + f.left - pad, at.y + f.top - r - pad, at.x + l.left + l.width + pad,
                                        at.y + f.top + f.height + pad),
                            D2D1_ANTIALIAS_MODE_ALIASED);
  };
  static const float D8[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {0.7f, 0.7f}, {-0.7f, 0.7f}, {0.7f, -0.7f}, {-0.7f, -0.7f}};

  // 1. A soft glow around held words: four rings of faint copies.
  bool anyGlow = false;
  for (size_t i = 0; i < n; i++) anyGlow |= glow[i] > 0.01f;
  ComPtr<ID2D1SolidColorBrush> none;  // the other words: their copies would be cut off by the clip
  if (anyGlow) rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0), &none);
  if (none) {
    for (size_t i = 0; i < n; i++) {
      if (glow[i] <= 0.01f) continue;
      layout->SetDrawingEffect(none.Get(), {0, all});
      layout->SetDrawingEffect(tmp, {boxes[i].pos, boxes[i].len});
      clip(i, i + 1, rise[i], glowR * 1.5f);
      for (float ring : {1.f, 0.7f, 0.45f, 0.2f}) {  // outer rings: 16 directions, so they blur instead of doubling
        bool wide = ring > 0.5f;
        float a = glowColor.a * glow[i] * (0.11f - ring * 0.06f) * (wide ? 0.6f : 1.f);
        tmp->SetColor(D2D1::ColorF(glowColor.r, glowColor.g, glowColor.b, a));
        for (int k = 0; k < (wide ? 16 : 8); k++) {
          float ang = k * (wide ? 0.3927f : 0.7854f) + ring;
          rt->DrawTextLayout({at.x + std::cos(ang) * glowR * ring, at.y - rise[i] + std::sin(ang) * glowR * ring}, layout, tmp);
        }
      }
      rt->PopAxisAlignedClip();
    }
  }
  // 2. Outline.
  if (outline > 0) {
    layout->SetDrawingEffect(tmp, {0, all});
    tmp->SetColor(outlineColor);
    int nd = outline <= 1 ? 4 : 8;
    for (auto& r : runs) {
      clip(r.a, r.b, r.rise, outline);
      for (int k = 0; k < nd; k++) rt->DrawTextLayout({at.x + D8[k][0] * outline, at.y - r.rise + D8[k][1] * outline}, layout, tmp);
      rt->PopAxisAlignedClip();
    }
  }
  // 3. The words.
  for (size_t i = 0; i < n; i++) layout->SetDrawingEffect(fill[i], {boxes[i].pos, boxes[i].len});
  for (auto& r : runs) {
    clip(r.a, r.b, r.rise, 0);
    rt->DrawTextLayout({at.x, at.y - r.rise}, layout, tmp);
    rt->PopAxisAlignedClip();
  }
}

float Hop(float t) {
  if (t <= 0 || t >= 1) return 0;
  return 0.5f - 0.5f * std::cos(6.2831853f * t);  // eases in and out at both ends: no jolt
}

void WordMotion(const Word& w, int64_t lp, float lift, float& rise, float& glow) {
  // Only the word being sung hops: a short word's hop ends by the time the next one starts.
  rise = std::round(lift * Hop((float)(lp - w.start) / WordHopMs(w)) * 4) / 4;  // quarter pixels: fewer redraws
  float f = Clamp01((float)(lp - w.start) / (float)std::max(1, w.end - w.start));
  float held = Clamp01((w.end - w.start - 350) / 600.f);  // only long notes glow
  glow = held * std::min(1.f, 1.6f * std::sin(3.14159265f * f));
}

// Karaoke progress of the current line, in half percents per word. True when it changed since the last frame.
static bool UpdateProgress(int64_t lp) {
  bool changed = false;
  if (vKind == CUR_KARAOKE && gActive >= 0) {
    const Line& l = gLines[gActive].line;
    for (size_t i = 0; i < vBoxes.size() && i < l.words.size(); i++) {
      const Word& w = l.words[i];
      float f = Clamp01((float)(lp - w.start) / (float)std::max(1, w.end - w.start));
      float p = std::round((f * 106 - 6) * 2) / 2;
      if (vP[i] != p) { vP[i] = p; changed = true; }
      if (lp >= w.start && lp < w.start + WordHopMs(w)) changed = true;  // hopping
    }
  } else if (vKind == CUR_DOTS && gPlaying) {
    changed = true;  // breathing dots
  }
  return changed;
}

// The parts that change every frame: the karaoke fill or the interlude dots (inside BeginDraw/EndDraw).
static void DrawLive(int64_t lp) {
  if (vKind == CUR_KARAOKE) {
    size_t n = vBoxes.size();
    std::vector<ID2D1Brush*> fill(n);
    std::vector<float> rise(n), glow(n);
    const Line* l = gActive >= 0 ? &gLines[gActive].line : nullptr;
    float lift = std::max(4.f, S.fontSize * 0.14f);
    for (size_t i = 0; i < n; i++) {
      const WordRect& b = vBoxes[i];
      float p = vP[i];
      if (p >= 100) fill[i] = gSungB.Get();
      else if (p <= -6) fill[i] = gUnsungB.Get();
      else {
        if (!vGrad[i]) gRT->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({0, 0}, {1, 0}), gStops.Get(), &vGrad[i]);
        float x0 = vCur.x + b.left + b.width * p / 100;
        vGrad[i]->SetStartPoint({x0, 0});
        vGrad[i]->SetEndPoint({x0 + std::max(0.5f, b.width * 0.06f), 0});
        fill[i] = vGrad[i].Get();
      }
      if (l && i < l->words.size()) WordMotion(l->words[i], lp, lift, rise[i], glow[i]);
    }
    DrawRisingWords(gRT.Get(), vCur.layout.Get(), {vCur.x, vCur.y}, vBoxes, fill.data(), rise.data(), glow.data(),
                    Rgb(S.sungColor, 1), std::max(4.f, S.fontSize * 0.16f), (float)S.outline, Rgb(S.outlineColor, 1), gBrush.Get());
  } else if (vKind == CUR_DOTS) {
    const DLine* l = gActive >= 0 ? &gLines[gActive] : nullptr;
    double start = l ? l->line.time : 0, end = l ? l->line.end : (gLines.empty() ? 1 : gLines[0].line.time);
    DrawDots(Clamp01((float)((lp - start) / std::max(1.0, end - start - 400))), gPlaying, nullptr);
  }
}

static bool AnimationsOn() {
  BOOL on = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);  // Windows: Accessibility > Animation effects
  return on != FALSE;
}

// Called before the view moves on to the next line: keeps the lines on screen now (fully drawn) to animate out.
static void StartLineAnimation(int64_t lp) {
  if (!gDib || gText.size() != (size_t)gW * gH) return;
  memcpy(gBits, gText.data(), gText.size() * 4);
  UpdateProgress(lp);
  gRT->BeginDraw();
  DrawLive(lp);
  gRT->EndDraw();
  gOld.assign(gBits, gBits + gText.size());
  gOldNextY = vNext.on ? vNext.y : -1;
  gOldNextText = vNext.on ? vNextText : L"";
  gAnim = true;
  gAnimStart = GetTickCount64();
}

// Draws `layer` over the surface scaled by s around x = ax, with its row srcY landing on row dstY (opacity a, 0-256).
// Rows above `top` are left out on both sides (the song title stays put).
static void BlendLayerScaled(const std::vector<uint32_t>& layer, float s, float ax, float srcY, float dstY, int a, int top) {
  if (a <= 0 || s <= 0.01f || layer.size() != (size_t)gW * gH) return;
  int y0 = std::max(top, (int)std::floor(dstY + (top - srcY) * s));
  int y1 = std::min(gH, (int)std::ceil(dstY + (gH - srcY) * s));
  float inv = 1 / s;
  for (int y = y0; y < y1; y++) {
    float sy = srcY + (y + 0.5f - dstY) * inv - 0.5f;
    int iy = (int)std::floor(sy);
    float fy = sy - iy;
    if (iy < top - 1 || iy >= gH) continue;
    uint32_t* dst = gBits + (size_t)y * gW;
    int x0 = std::max(0, (int)std::floor(ax + (0 - ax) * s)), x1 = std::min(gW, (int)std::ceil(ax + (gW - ax) * s));
    for (int x = x0; x < x1; x++) {
      float sx = ax + (x + 0.5f - ax) * inv - 0.5f;
      int ix = (int)std::floor(sx);
      float fx = sx - ix;
      uint32_t c[4] = {0, 0, 0, 0};
      for (int k = 0; k < 4; k++) {
        int px = ix + (k & 1), py = iy + (k >> 1);
        if (px >= 0 && px < gW && py >= top && py < gH) c[k] = layer[(size_t)py * gW + px];
      }
      if (!(c[0] | c[1] | c[2] | c[3])) continue;
      float w[4] = {(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
      float ch[4] = {0, 0, 0, 0};  // b g r a
      for (int k = 0; k < 4; k++)
        for (int j = 0; j < 4; j++) ch[j] += ((c[k] >> (8 * j)) & 255) * w[k];
      float m = a / 256.f;
      uint32_t sa = (uint32_t)(ch[3] * m + 0.5f);
      if (!sa) continue;
      uint32_t ia = 255 - std::min(sa, 255u), d = dst[x], out = 0;
      for (int j = 0; j < 4; j++) {
        uint32_t v = (uint32_t)(ch[j] * m + 0.5f) + (((d >> (8 * j)) & 255) * ia) / 255;
        out |= std::min(v, 255u) << (8 * j);
      }
      dst[x] = out;
    }
  }
}

static float EaseOut(float t) { return 1 - (1 - t) * (1 - t) * (1 - t); }

// Draws the animated part over the cached base and shows it. Skips the work when nothing changed.
static void Paint(int64_t lp, bool force) {
  if (!gDib || gBase.empty()) return;
  bool changed = force || gHoverDirty;
  gHoverDirty = false;
  if (UpdateProgress(lp)) changed = true;
  float t = 1;
  if (gAnim) {
    t = (GetTickCount64() - gAnimStart) / kAnimMs;
    if (t >= 1) {  // done: back to the cached base
      gAnim = false;
      std::vector<uint32_t>().swap(gOld);
      std::vector<uint32_t>().swap(gScratch);
    }
    changed = true;
  }
  if (!changed) return;

  size_t N = (size_t)gW * gH;
  if (gAnim) {
    // New lines: the text layer plus this frame's karaoke. Like a scrolling list, the old "next" line grows into
    // the current line's place while the old lines move up and fade.
    memcpy(gBits, gText.data(), N * 4);
    gRT->BeginDraw();
    DrawLive(lp);
    gRT->EndDraw();
    gScratch.assign(gBits, gBits + N);
    float e = EaseOut(Clamp01(t));
    float curY = vCur.y, fromY, s0;
    bool grows = vKind == CUR_KARAOKE && gOldNextY >= 0 && gActive >= 0 && gLines[gActive].line.text == gOldNextText;
    if (grows) { fromY = gOldNextY; s0 = 0.6f; }  // the next line is drawn at 0.6 of the size
    else { fromY = curY + S.fontSize * 0.9f; s0 = 0.92f; }
    float Wd = gW / gScale;
    float ax = (S.align == 0 ? 26 : S.align == 2 ? Wd - 26 : Wd / 2) * gScale;
    int top = 0;  // the title stays put: rows above the gap under it are not moved
    if (vTitle.on) top = (int)((vTitle.y + vTitle.h + std::max(0.f, curY - vTitle.y - vTitle.h) / 2) * gScale);
    DrawBackground();
    if (top > 0) BlendLayer(gText, 0, 256, top);
    BlendLayerScaled(gOld, 1, ax, (float)top, top + (curY - fromY) * e * gScale, (int)(256 * Clamp01(1 - t / 0.32f)), top);
    float sc = s0 + (1 - s0) * e;
    BlendLayerScaled(gScratch, sc, ax, curY * gScale, (fromY + (curY - fromY) * e) * gScale,
                     (int)(256 * Clamp01(t / 0.3f)), top);
    gRT->BeginDraw();
  } else {
    memcpy(gBits, gBase.data(), N * 4);
    gRT->BeginDraw();
    DrawLive(lp);
  }
  if (gHover && !S.locked) DrawHover();
  else if (gLockPeek) DrawButton(1);  // locked: only the lock button, while the cursor is on it
  gRT->EndDraw();

  POINT dst{gX, gY}, src{0, 0};
  SIZE sz{gW, gH};
  BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
  UpdateLayeredWindow(gOv, nullptr, &dst, &sz, gMemDC, &src, 0, &bf, ULW_ALPHA);
}

// The overlay and the main window take turns: the overlay shows only while it is on and the main window is closed.
bool OverlayOn() { return S.visible && !UiIsOpen(); }

static void UpdateTimer() {
  bool need = gOv && OverlayOn() && ((gHasTrack && gPlaying && !gLines.empty()) || gAnim);
  UINT iv = S.fps >= 60 || gAnim ? 15 : 33;  // line animations always run at 60 fps
  if (need && (!gTimerOn || gTimerIv != iv)) {
    SetTimer(gMain, TIMER_FRAME, iv, nullptr);
    gTimerOn = true;
    gTimerIv = iv;
  } else if (!need && gTimerOn) {
    KillTimer(gMain, TIMER_FRAME);
    gTimerOn = false;
  }
  // Locked, the overlay gets no mouse messages: watch the cursor to show the lock button when it is on it.
  static bool peekOn;
  bool peek = gOv && S.locked && OverlayOn();
  if (peek != peekOn) {
    peekOn = peek;
    if (peek) SetTimer(gMain, TIMER_PEEK, 100, nullptr);
    else KillTimer(gMain, TIMER_PEEK);
  }
}

static void Tick() {
  if (gOv && OverlayOn()) {
    int64_t lp = Pos();
    if (!gLines.empty()) {
      int idx = FindActive(lp);
      if (idx != gActive) {
        // Moving on by a line or two while playing animates; a seek, new track or settings change doesn't.
        if (gPlaying && !gDirty && gActive >= -1 && idx > gActive && idx - gActive <= 2 && AnimationsOn())
          StartLineAnimation(lp);
        gActive = idx;
        gDirty = true;
      }
    }
    if (gDirty || !gDib) {
      gDirty = false;
      if (EnsureSurface()) {
        BuildView();
        RenderBase();
        Paint(lp, true);
      }
    } else {
      Paint(lp, false);
    }
  }
  UpdateTimer();
}

void SettingsChanged(bool saveNow) {
  if (saveNow) {
    KillTimer(gMain, TIMER_SAVE);
    Save();
  } else {
    SetTimer(gMain, TIMER_SAVE, 600, nullptr);
  }
  gDirty = true;
  Tick();
  UiOnSettings();
}
static void Changed() { SettingsChanged(true); }

// ---------------- Overlay window ----------------

static float MinW() { return 320 * gScale; }
static float MinH() { return 80 * gScale; }

static void DefaultBounds() {
  HMONITOR mon = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
  MONITORINFO mi{sizeof(mi)};
  GetMonitorInfoW(mon, &mi);
  RECT wa = mi.rcWork;
  float k = GetDpiForSystem() / 96.f;
  gW = std::min((int)(820 * k), (int)(wa.right - wa.left - 40 * k));
  gH = (int)(170 * k);
  gX = wa.left + (wa.right - wa.left - gW) / 2;
  gY = wa.bottom - gH - (int)(40 * k);
}

static void InitBounds() {
  if (S.hasBounds) {
    POINT probe{S.x + 40, S.y + 20};
    HMONITOR mon = MonitorFromPoint(probe, MONITOR_DEFAULTTONULL);
    if (mon) {
      gX = S.x; gY = S.y; gW = S.w; gH = S.h;
      return;
    }
  }
  DefaultBounds();
}

static void SaveBounds() {
  S.x = gX; S.y = gY; S.w = gW; S.h = gH;
  S.hasBounds = true;
  Save();
}

static int ButtonAt(POINT p) {
  float x = p.x / gScale, y = p.y / gScale;
  for (int i = 0; i < 3; i++) {
    if (S.locked && i != 1) continue;  // locked: only the lock button, which unlocks
    D2D1_RECT_F r = ButtonRect(i);
    if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return i;
  }
  return -1;
}

// Bit mask of the window edges under p: 1 left, 2 right, 4 top, 8 bottom.
static int EdgeAt(POINT p) {
  int z = (int)(7 * gScale), e = 0;
  if (p.x < z) e |= 1;
  if (p.x >= gW - z) e |= 2;
  if (p.y < z) e |= 4;
  if (p.y >= gH - z) e |= 8;
  return e;
}

static void ApplyLockStyle() {
  if (!gOv) return;
  LONG_PTR ex = GetWindowLongPtrW(gOv, GWL_EXSTYLE);
  ex = S.locked && !gLockPeek ? (ex | WS_EX_TRANSPARENT) : (ex & ~WS_EX_TRANSPARENT);
  SetWindowLongPtrW(gOv, GWL_EXSTYLE, ex);
}

// Locked: while the cursor is on the lock button, the overlay stops being click-through and shows that button.
static void CheckLockPeek() {
  bool peek = false;
  if (gOv && S.locked && OverlayOn() && !gDrag) {
    POINT c;
    GetCursorPos(&c);
    c.x -= gX;
    c.y -= gY;
    peek = ButtonAt(c) == 1;
  }
  if (peek == gLockPeek) return;
  gLockPeek = peek;
  ApplyLockStyle();
  if (!peek) gHover = false;
  gHoverBtn = peek ? 1 : -1;
  gHoverDirty = true;
  Paint(Pos(), false);
}

static void DoDrag() {
  POINT c;
  GetCursorPos(&c);
  int dx = c.x - gDragStart.x, dy = c.y - gDragStart.y;
  RECT r = gDragRect;  // left, top, right, bottom
  if (gDragEdge == 0) {
    gX = r.left + dx;
    gY = r.top + dy;
    SetWindowPos(gOv, nullptr, gX, gY, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    return;
  }
  if (gDragEdge & 1) r.left = std::min<LONG>(r.left + dx, r.right - (LONG)MinW());
  if (gDragEdge & 2) r.right = std::max<LONG>(r.right + dx, r.left + (LONG)MinW());
  if (gDragEdge & 4) r.top = std::min<LONG>(r.top + dy, r.bottom - (LONG)MinH());
  if (gDragEdge & 8) r.bottom = std::max<LONG>(r.bottom + dy, r.top + (LONG)MinH());
  gX = r.left; gY = r.top; gW = r.right - r.left; gH = r.bottom - r.top;
  gDirty = true;
  Tick();
}

static LRESULT CALLBACK OverlayProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_SETCURSOR: {
      POINT p;
      GetCursorPos(&p);
      ScreenToClient(h, &p);
      int e = gDrag ? gDragEdge : (ButtonAt(p) >= 0 ? 0 : EdgeAt(p));
      LPCWSTR c = IDC_ARROW;
      if ((e & 3) && (e & 12)) c = ((e & 1) == (e >> 2 & 1)) ? IDC_SIZENWSE : IDC_SIZENESW;
      else if (e & 3) c = IDC_SIZEWE;
      else if (e & 12) c = IDC_SIZENS;
      SetCursor(LoadCursorW(nullptr, c));
      return TRUE;
    }
    case WM_MOUSEMOVE: {
      if (!gTracking) {
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        gTracking = true;
      }
      if (gDrag) { DoDrag(); return 0; }
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      int b = ButtonAt(p);
      if (!gHover || b != gHoverBtn) {
        gHover = true;
        gHoverBtn = b;
        gHoverDirty = true;
        Paint(Pos(), false);
      }
      return 0;
    }
    case WM_MOUSELEAVE:
      gTracking = false;
      if (!gDrag) {
        gHover = false;
        gHoverBtn = -1;
        gHoverDirty = true;
        Paint(Pos(), false);
      }
      return 0;
    case WM_LBUTTONDOWN: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      gPressBtn = ButtonAt(p);
      if (gPressBtn < 0 && S.locked) return 0;  // locked: only the lock button can be clicked
      if (gPressBtn < 0) {
        gDragEdge = EdgeAt(p);
        gDrag = true;
        GetCursorPos(&gDragStart);
        gDragRect = {gX, gY, gX + gW, gY + gH};
      }
      SetCapture(h);
      return 0;
    }
    case WM_LBUTTONUP: {
      POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
      int pressed = gPressBtn;
      bool dragged = gDrag;
      gPressBtn = -1;
      gDrag = false;
      ReleaseCapture();
      if (dragged) SaveBounds();
      if (pressed >= 0 && ButtonAt(p) == pressed) {
        if (pressed == 0) QuitApp();
        else if (pressed == 1) SetLocked(!S.locked);
        else UiOpen();
      }
      return 0;
    }
    case WM_CAPTURECHANGED:
      if (gDrag) { gDrag = false; SaveBounds(); }
      gPressBtn = -1;
      return 0;
    case WM_RBUTTONUP:
      ShowMenu();
      return 0;
    case WM_DPICHANGED: {
      const RECT* r = (const RECT*)lp;
      gScale = HIWORD(wp) / 96.f;
      gX = r->left; gY = r->top; gW = r->right - r->left; gH = r->bottom - r->top;
      gDirty = true;
      Tick();
      return 0;
    }
  }
  return DefWindowProcW(h, msg, wp, lp);
}

static void CreateOverlay() {
  InitBounds();
  DWORD ex = WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (S.locked ? WS_EX_TRANSPARENT : 0);
  gOv = CreateWindowExW(ex, L"LyricDeskOverlay", L"LyricDesk Overlay", WS_POPUP, gX, gY, gW, gH, nullptr, nullptr, gInst, nullptr);
  gScale = GetDpiForWindow(gOv) / 96.f;
}

// Shows or hides the overlay window to match OverlayOn().
void OverlayRefresh() {
  if (OverlayOn() && !gQuitting) {
    if (!gOv) CreateOverlay();
    if (!IsWindowVisible(gOv)) {
      gDirty = true;
      Tick();
      ShowWindow(gOv, SW_SHOWNOACTIVATE);
    }
  } else if (gOv && IsWindowVisible(gOv)) {
    ShowWindow(gOv, SW_HIDE);
    FreeSurface();
    gHover = false;
  }
  UpdateTimer();
}

void SetVisible(bool v) {
  S.visible = v;
  if (v) UiCloseSoon();  // showing the overlay closes the main window; the overlay appears once it is gone
  OverlayRefresh();
  Save();
  TrimMemory();
  UiOnSettings();
}

void SetLocked(bool v) {
  S.locked = v;
  gLockPeek = false;
  gHover = false;
  ApplyLockStyle();
  Changed();
}

// ---------------- Menu ----------------

enum {
  ID_TITLE = 1, ID_SHOW, ID_LOCK, ID_FONT, ID_C_SUNG, ID_C_UNSUNG, ID_C_BG, ID_C_OUTLINE, ID_SHOWNEXT, ID_SHOWTITLE,
  ID_FPS60, ID_PLAY, ID_NEXTT, ID_PREV, ID_OPENINI, ID_QUIT, ID_RETRY, ID_RESETPOS, ID_AUTOSTART,
  ID_OPENUI, ID_SETTINGS, ID_OVSETTINGS,
  // Ranges are 1000 apart so values like "100%" never reach the next range.
  ID_PRESET = 1000, ID_SIZE = 2000, ID_BGOP = 3000, ID_UNOP = 4000, ID_OUTLINE = 5000, ID_SHADOW = 6000,
  ID_RADIUS = 7000, ID_ALIGN = 8000, ID_ROM = 8100, ID_TROFF = 8200, ID_TR = 8300, ID_OFF = 9000, ID_WEIGHT = 10000,
};

static const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool AutoStartOn() {
  return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"LyricDesk", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

void SetAutoStart(bool on) {
  HKEY k;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
  if (on) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring v = L"\"" + std::wstring(exe) + L"\" --tray";  // start quietly with Windows
    RegSetValueExW(k, L"LyricDesk", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * 2));
  } else {
    RegDeleteValueW(k, L"LyricDesk");
  }
  RegCloseKey(k);
}

static void Add(HMENU m, UINT id, const std::wstring& text, bool checked = false, bool enabled = true) {
  AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0) | (enabled ? 0 : MF_GRAYED), id, text.c_str());
}
static void Sep(HMENU m) { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); }
static void Sub(HMENU m, HMENU sub, const std::wstring& text) { AppendMenuW(m, MF_POPUP, (UINT_PTR)sub, text.c_str()); }

bool PickColor(uint32_t& c, HWND owner) {
  static COLORREF custom[16] = {RGB(255, 255, 255), RGB(255, 216, 77), RGB(30, 215, 96), RGB(92, 225, 255),
                                RGB(255, 92, 138), RGB(177, 140, 255), RGB(255, 159, 67), RGB(20, 20, 28), RGB(0, 0, 0)};
  CHOOSECOLORW cc{sizeof(cc)};
  cc.hwndOwner = owner ? owner : gMain;
  cc.rgbResult = RGB((c >> 16) & 255, (c >> 8) & 255, c & 255);
  cc.lpCustColors = custom;
  cc.Flags = CC_RGBINIT | CC_FULLOPEN;
  if (!ChooseColorW(&cc)) return false;
  c = (GetRValue(cc.rgbResult) << 16) | (GetGValue(cc.rgbResult) << 8) | GetBValue(cc.rgbResult);
  return true;
}

bool PickFont(std::wstring& family, int* sizePx, int& weight, HWND owner) {
  LOGFONTW lf{};
  wcsncpy_s(lf.lfFaceName, family.c_str(), _TRUNCATE);
  lf.lfWeight = weight;
  HDC dc = GetDC(nullptr);
  lf.lfHeight = -MulDiv(sizePx ? *sizePx : 24, GetDeviceCaps(dc, LOGPIXELSY), 96);
  ReleaseDC(nullptr, dc);
  CHOOSEFONTW cf{sizeof(cf)};
  cf.hwndOwner = owner ? owner : gMain;
  cf.lpLogFont = &lf;
  cf.Flags = CF_SCREENFONTS | CF_INITTOLOGFONTSTRUCT | CF_NOVERTFONTS | CF_LIMITSIZE;
  cf.nSizeMin = 11;
  cf.nSizeMax = 72;
  if (!ChooseFontW(&cf)) return false;
  if (sizePx) *sizePx = std::clamp(MulDiv(cf.iPointSize, 96, 720), 14, 96);
  // The dialog speaks GDI names ("Segoe UI Semibold"); DirectWrite wants family + weight.
  ComPtr<IDWriteGdiInterop> gi;
  ComPtr<IDWriteFont> font;
  ComPtr<IDWriteFontFamily> fam;
  ComPtr<IDWriteLocalizedStrings> names;
  if (SUCCEEDED(gDW->GetGdiInterop(&gi)) && SUCCEEDED(gi->CreateFontFromLOGFONT(&lf, &font)) &&
      SUCCEEDED(font->GetFontFamily(&fam)) && SUCCEEDED(fam->GetFamilyNames(&names))) {
    UINT32 idx = 0, len = 0;
    BOOL exists = FALSE;
    names->FindLocaleName(L"en-us", &idx, &exists);
    if (!exists) idx = 0;
    names->GetStringLength(idx, &len);
    std::wstring n(len + 1, L'\0');
    names->GetString(idx, n.data(), len + 1);
    n.resize(len);
    family = n;
    weight = std::clamp((int)font->GetWeight(), 300, 900);
  } else {
    family = lf.lfFaceName;
    weight = std::clamp((int)lf.lfWeight, 300, 900);
  }
  return true;
}

void ResetOverlayPosition() {
  S.hasBounds = false;
  if (gOv) {
    DefaultBounds();
    SaveBounds();
    SetWindowPos(gOv, nullptr, gX, gY, gW, gH, SWP_NOZORDER | SWP_NOACTIVATE);
  }
}

void OpenSettingsFile() {
  Save();
  std::wstring line = L"notepad.exe \"" + SettingsPath() + L"\"";
  STARTUPINFOW si{sizeof(si)};
  PROCESS_INFORMATION pi{};
  if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
  }
}

void LyricsOptionsChanged() {
  MaybeRomanize();
  MaybeTranslate();
  RebuildLines();
  Save();
  Tick();
  UiOnLyrics();
  UiOnSettings();
}

void RetryExtras() {
  if (gLyr.status == LyrStatus::Error && gHasTrack) OnTrackChanged();
  if (gRom.status == X_ERROR) gRom = Extra();
  if (gTr.status == X_ERROR) gTr = Extra();
  LyricsOptionsChanged();
}

void QuitApp() {
  gQuitting = true;
  UiClose();
  PostQuitMessage(0);
}

static std::wstring Pct(int v) { return std::to_wstring(v) + L"%"; }

void ShowMenu() {
  HMENU m = CreatePopupMenu();
  std::wstring head = gHasTrack ? L"♪ " + gTrack.title + L" — " + gTrack.artist : L"Nothing playing in Spotify";
  if (head.size() > 60) head = head.substr(0, 59) + L"…";
  Add(m, ID_TITLE, head, false, false);
  Add(m, ID_OPENUI, L"Show LyricDesk");
  Add(m, ID_SETTINGS, L"Settings…");
  bool err = gRom.status == X_ERROR || gTr.status == X_ERROR || gLyr.status == LyrStatus::Error;
  if (err) {
    std::string e = gLyr.status == LyrStatus::Error ? gLyr.error : gRom.status == X_ERROR ? gRom.err : gTr.err;
    Add(m, ID_RETRY, L"⚠ " + Widen(e) + L"  — retry");
  }
  Sep(m);
  Add(m, ID_SHOW, L"Show overlay\tCtrl+Alt+O", OverlayOn());
  Add(m, ID_LOCK, L"Lock overlay (click-through)\tCtrl+Alt+L", S.locked, OverlayOn());
  Add(m, ID_OVSETTINGS, L"Overlay settings…");
  Add(m, ID_RESETPOS, L"Move overlay to the default place");
  Sep(m);

  HMENU look = CreatePopupMenu();
  HMENU pre = CreatePopupMenu();
  for (int i = 0; i < 6; i++) Add(pre, ID_PRESET + i, kPresets[i].name);
  Sub(look, pre, L"Preset");
  Add(look, ID_FONT, L"Font…  (" + S.font + L", " + std::to_wstring(S.fontSize) + L"px)");
  HMENU size = CreatePopupMenu();
  for (int v : {14, 16, 18, 20, 22, 24, 28, 32, 36, 40, 48, 56, 64, 72, 80, 96}) Add(size, ID_SIZE + v, std::to_wstring(v) + L" px", S.fontSize == v);
  Sub(look, size, L"Text size");
  HMENU weight = CreatePopupMenu();
  const wchar_t* wn[] = {L"Light", L"Regular", L"Medium", L"Semibold", L"Bold", L"Extra bold", L"Black"};
  for (int i = 0; i < 7; i++) Add(weight, ID_WEIGHT + 300 + i * 100, wn[i], S.fontWeight == 300 + i * 100);
  Sub(look, weight, L"Text weight");
  HMENU al = CreatePopupMenu();
  Add(al, ID_ALIGN + 0, L"Left", S.align == 0);
  Add(al, ID_ALIGN + 1, L"Center", S.align == 1);
  Add(al, ID_ALIGN + 2, L"Right", S.align == 2);
  Sub(look, al, L"Alignment");
  Sep(look);
  Add(look, ID_C_SUNG, L"Highlight color (sung)…");
  Add(look, ID_C_UNSUNG, L"Text color (not yet sung)…");
  HMENU un = CreatePopupMenu();
  for (int v : {20, 30, 45, 60, 75, 90, 100}) Add(un, ID_UNOP + v, Pct(v), S.unsungOpacity == v);
  Sub(look, un, L"Not-yet-sung opacity");
  Add(look, ID_C_BG, L"Background color…");
  HMENU bg = CreatePopupMenu();
  for (int v : {0, 15, 30, 50, 72, 85, 92, 100}) Add(bg, ID_BGOP + v, Pct(v), S.bgOpacity == v);
  Sub(look, bg, L"Background opacity");
  HMENU rad = CreatePopupMenu();
  for (int v : {0, 8, 12, 16, 20, 28, 40}) Add(rad, ID_RADIUS + v, std::to_wstring(v) + L" px", S.radius == v);
  Sub(look, rad, L"Corner radius");
  Add(look, ID_C_OUTLINE, L"Outline color…");
  HMENU ol = CreatePopupMenu();
  for (int v = 0; v <= 6; v++) Add(ol, ID_OUTLINE + v, v ? std::to_wstring(v) + L" px" : L"None", S.outline == v);
  Sub(look, ol, L"Outline");
  HMENU sh = CreatePopupMenu();
  for (int v : {0, 25, 40, 50, 70, 100}) Add(sh, ID_SHADOW + v, v ? Pct(v) : L"None", S.shadow == v);
  Sub(look, sh, L"Shadow");
  Sep(look);
  Add(look, ID_SHOWNEXT, L"Show next line", S.showNext);
  Add(look, ID_SHOWTITLE, L"Show song title", S.showTitle);
  Add(look, ID_FPS60, L"Smoother animation (60 fps, more CPU)", S.fps >= 60);
  Sub(m, look, L"Look");

  HMENU rom = CreatePopupMenu();
  Add(rom, ID_ROM + 0, L"Off", S.romanization == 0);
  Add(rom, ID_ROM + 1, L"Below the lyrics", S.romanization == 1);
  Add(rom, ID_ROM + 2, L"Replace the lyrics", S.romanization == 2);
  Sub(m, rom, L"Romanization (Korean, Japanese, Chinese…)");
  HMENU tr = CreatePopupMenu();
  Add(tr, ID_TROFF, L"Off", !S.translate);
  Sep(tr);
  for (int i = 0; i < 22; i++) Add(tr, ID_TR + i, kLangs[i].name, S.translate && S.lang == kLangs[i].code);
  Sub(m, tr, L"Translation");
  HMENU off = CreatePopupMenu();
  const wchar_t* on[] = {L"− 0.5 s", L"− 0.1 s", L"Reset to 0", L"+ 0.1 s", L"+ 0.5 s"};
  for (int i = 0; i < 5; i++) Add(off, ID_OFF + i, on[i]);
  wchar_t offTitle[64];
  swprintf(offTitle, 64, L"Sync offset (%+.1f s)", S.offsetMs / 1000.0);
  Sub(m, off, offTitle);
  Sep(m);
  Add(m, ID_PLAY, gPlaying ? L"Pause" : L"Play", false, gHasTrack);
  Add(m, ID_NEXTT, L"Next", false, gHasTrack);
  Add(m, ID_PREV, L"Previous", false, gHasTrack);
  Sep(m);
  Add(m, ID_AUTOSTART, L"Start with Windows", AutoStartOn());
  Add(m, ID_OPENINI, L"Open settings file");
  Add(m, ID_QUIT, L"Quit");

  POINT pt;
  GetCursorPos(&pt);
  SetForegroundWindow(gMain);
  UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, pt.x, pt.y, 0, gMain, nullptr);
  PostMessageW(gMain, WM_NULL, 0, 0);
  DestroyMenu(m);  // destroys the submenus too

  bool relyrics = false;
  if (cmd == ID_OPENUI) { UiOpen(); cmd = 0; }
  else if (cmd == ID_SETTINGS) { UiOpen(L"lyrics"); cmd = 0; }
  else if (cmd == ID_OVSETTINGS) { UiOpen(L"overlay"); cmd = 0; }
  else if (cmd == ID_SHOW) { SetVisible(!OverlayOn()); cmd = 0; }
  else if (cmd == ID_LOCK) { SetLocked(!S.locked); cmd = 0; }
  else if (cmd == ID_RESETPOS) { ResetOverlayPosition(); cmd = 0; }
  else if (cmd == ID_FONT) { if (!PickFont(S.font, &S.fontSize, S.fontWeight, nullptr)) cmd = 0; }
  else if (cmd == ID_C_SUNG) { if (!PickColor(S.sungColor, nullptr)) cmd = 0; }
  else if (cmd == ID_C_UNSUNG) { if (!PickColor(S.unsungColor, nullptr)) cmd = 0; }
  else if (cmd == ID_C_BG) { if (!PickColor(S.bgColor, nullptr)) cmd = 0; }
  else if (cmd == ID_C_OUTLINE) {
    if (!PickColor(S.outlineColor, nullptr)) cmd = 0;
    else if (!S.outline) S.outline = 2;
  }
  else if (cmd == ID_SHOWNEXT) S.showNext = !S.showNext;
  else if (cmd == ID_SHOWTITLE) S.showTitle = !S.showTitle;
  else if (cmd == ID_FPS60) S.fps = S.fps >= 60 ? 30 : 60;
  else if (cmd == ID_PLAY) { PlayerCommand("toggle"); cmd = 0; }
  else if (cmd == ID_NEXTT) { PlayerCommand("next"); cmd = 0; }
  else if (cmd == ID_PREV) { PlayerCommand("previous"); cmd = 0; }
  else if (cmd == ID_AUTOSTART) { SetAutoStart(!AutoStartOn()); cmd = 0; }
  else if (cmd == ID_OPENINI) { OpenSettingsFile(); cmd = 0; }
  else if (cmd == ID_QUIT) { QuitApp(); cmd = 0; }
  else if (cmd == ID_RETRY) { RetryExtras(); cmd = 0; }
  else if (cmd >= ID_WEIGHT) S.fontWeight = cmd - ID_WEIGHT;
  else if (cmd >= ID_OFF) {
    static const int d[] = {-500, -100, 0, 100, 500};
    int i = cmd - ID_OFF;
    S.offsetMs = i == 2 ? 0 : std::clamp(S.offsetMs + d[i], -5000, 5000);
  }
  else if (cmd >= ID_TR) { S.translate = true; S.lang = kLangs[cmd - ID_TR].code; relyrics = true; }
  else if (cmd == ID_TROFF) { S.translate = false; relyrics = true; }
  else if (cmd >= ID_ROM) { S.romanization = cmd - ID_ROM; relyrics = true; }
  else if (cmd >= ID_ALIGN) S.align = cmd - ID_ALIGN;
  else if (cmd >= ID_RADIUS) S.radius = cmd - ID_RADIUS;
  else if (cmd >= ID_SHADOW) S.shadow = cmd - ID_SHADOW;
  else if (cmd >= ID_OUTLINE) S.outline = cmd - ID_OUTLINE;
  else if (cmd >= ID_UNOP) S.unsungOpacity = cmd - ID_UNOP;
  else if (cmd >= ID_BGOP) S.bgOpacity = cmd - ID_BGOP;
  else if (cmd >= ID_SIZE) S.fontSize = cmd - ID_SIZE;
  else if (cmd >= ID_PRESET) ApplyPreset(S, cmd - ID_PRESET);

  if (relyrics) LyricsOptionsChanged();
  else if (cmd) Changed();
  TrimMemory();
}

// ---------------- Settings file changes ----------------

static void CheckIniChanged() {
  FILETIME t = SettingsFileTime();
  if (CompareFileTime(&t, &gIniTime) == 0) return;
  gIniTime = t;
  Settings old = S;
  LoadSettings(S);
  if (S.locked != old.locked) ApplyLockStyle();
  if (S.visible != old.visible) SetVisible(S.visible);
  if (gOv && S.hasBounds && (S.x != old.x || S.y != old.y || S.w != old.w || S.h != old.h)) {
    gX = S.x; gY = S.y; gW = std::max(S.w, (int)MinW()); gH = std::max(S.h, (int)MinH());
    SetWindowPos(gOv, nullptr, gX, gY, gW, gH, SWP_NOZORDER | SWP_NOACTIVATE);
  }
  MaybeRomanize();
  MaybeTranslate();
  RebuildLines();
  Tick();
  UiOnLyrics();
  UiOnSettings();
}

// ---------------- Tray icon (fallback when the resource is missing) ----------------

static HICON MakeIcon(int size) {
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = size;
  bi.bmiHeader.biHeight = -size;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  uint32_t* px = nullptr;
  HDC dc = GetDC(nullptr);
  HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&px, nullptr, 0);
  ReleaseDC(nullptr, dc);
  if (!color) return nullptr;
  auto clampf = [](float v, float a, float b) { return std::max(a, std::min(b, v)); };
  float c = size / 2.f, R = size / 2.f - 0.5f, barR = size * 0.055f;
  struct Bar { float y, x0, x1; } bars[3] = {
      {c - size * 0.2f, c - size * 0.24f, c + size * 0.2f},
      {c, c - size * 0.24f, c + size * 0.08f},
      {c + size * 0.2f, c - size * 0.24f, c + size * 0.14f}};
  for (int y = 0; y < size; y++) {
    for (int x = 0; x < size; x++) {
      float fx = x + 0.5f, fy = y + 0.5f;
      float disc = clampf(R - std::hypot(fx - c, fy - c) + 0.5f, 0, 1);
      uint32_t out = 0;
      if (disc > 0) {
        float t = clampf((fx + fy) / (2.f * size), 0, 1);
        float r = 255 + (124 - 255) * t, g = 92.f, b = 138 + (255 - 138) * t;
        float bar = 0;
        for (auto& br : bars) {
          float cx = clampf(fx, br.x0, br.x1);
          bar = std::max(bar, clampf(0.5f - (std::hypot(fx - cx, fy - br.y) - barR), 0, 1));
        }
        r += (255 - r) * bar;
        g += (255 - g) * bar;
        b += (255 - b) * bar;
        out = ((uint32_t)(disc * 255) << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
      }
      px[y * size + x] = out;
    }
  }
  HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
  ICONINFO ii{TRUE, 0, 0, mask, color};
  HICON icon = CreateIconIndirect(&ii);
  DeleteObject(mask);
  DeleteObject(color);
  return icon;
}

static void AddTray() {
  gNid = NOTIFYICONDATAW{sizeof(gNid)};
  gNid.hWnd = gMain;
  gNid.uID = 1;
  gNid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  gNid.uCallbackMessage = WM_APP_TRAY;
  gNid.hIcon = gIcon;
  wcscpy_s(gNid.szTip, L"LyricDesk");
  Shell_NotifyIconW(NIM_ADD, &gNid);
}

// ---------------- Main window (hidden): tray, hotkeys, timers, background results ----------------

static LRESULT CALLBACK MainProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_APP_MEDIA: {
      auto* d = (MediaSample*)lp;
      OnMedia(d);
      delete d;
      return 0;
    }
    case WM_APP_LYRICS: {
      auto* m = (LyricsMsg*)lp;
      if (gHasTrack && m->key == gTrack.key && m->key == gLyrKey) {
        gLyr = std::move(m->res);
        MaybeRomanize();
        MaybeTranslate();
        RebuildLines();
        Tick();
        UiOnLyrics();
      }
      delete m;
      SetTimer(gMain, TIMER_TRIM, 3000, nullptr);
      return 0;
    }
    case WM_APP_ROMAN:
    case WM_APP_TRANS: {
      auto* m = (ExtraMsg*)lp;
      Extra& x = msg == WM_APP_ROMAN ? gRom : gTr;
      bool current = m->key == gLyrKey && x.key == m->key && x.status == X_LOADING &&
                     (msg == WM_APP_ROMAN || m->lang == S.lang);
      if (current) {
        x.status = !m->ok ? X_ERROR : m->same ? X_SKIP : X_DONE;
        x.lines = std::move(m->lines);
        x.err = m->err;
        RebuildLines();
        Tick();
        UiOnLyrics();
      }
      delete m;
      return 0;
    }
    case WM_APP_TRAY:
      if (LOWORD(lp) == WM_LBUTTONUP) UiOpen();
      else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) ShowMenu();
      return 0;
    case WM_APP_SHOW:
      UiOpen();
      return 0;
    case WM_HOTKEY:
      if (wp == 1) SetVisible(!OverlayOn());
      else if (wp == 2 && OverlayOn()) SetLocked(!S.locked);
      return 0;
    case WM_TIMER:
      if (wp == TIMER_FRAME) Tick();
      else if (wp == TIMER_TRIM) { TrimMemory(); SetTimer(gMain, TIMER_TRIM, 5000, nullptr); }
      else if (wp == TIMER_WATCH) CheckIniChanged();
      else if (wp == TIMER_SAVE) { KillTimer(gMain, TIMER_SAVE); Save(); }
      else if (wp == TIMER_PEEK) CheckLockPeek();
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  if (msg == gTaskbarCreated && msg) { AddTray(); return 0; }  // Explorer restarted
  return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  HANDLE single = CreateMutexW(nullptr, TRUE, LD_MUTEX);
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND other = FindWindowW(L"LyricDeskMain", nullptr);
    if (other) PostMessageW(other, WM_APP_SHOW, 0, 0);
    return 0;
  }
  (void)single;
  gInst = inst;
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

  LoadSettings(S);
  gIniTime = SettingsFileTime();

  D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, gD2D.GetAddressOf());
  DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)gDW.GetAddressOf());
  // Software rendering: no GPU driver gets loaded into the process.
  D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  if (FAILED(gD2D->CreateDCRenderTarget(&props, &gRT))) return 1;
  gRT->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  gRT->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &gBrush);
  gRT->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &gSungB);
  gRT->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &gUnsungB);

  WNDCLASSW wc{};
  wc.lpfnWndProc = MainProc;
  wc.hInstance = inst;
  wc.lpszClassName = L"LyricDeskMain";
  RegisterClassW(&wc);
  wc.lpfnWndProc = OverlayProc;
  wc.lpszClassName = L"LyricDeskOverlay";
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  RegisterClassW(&wc);
  UiRegisterClass();

  gMain = CreateWindowExW(WS_EX_TOOLWINDOW, L"LyricDeskMain", L"LyricDesk", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
  gTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
  int ic = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
  if (FAILED(LoadIconWithScaleDown(inst, MAKEINTRESOURCEW(1), ic, ic, &gIcon))) gIcon = MakeIcon(ic);
  AddTray();
  RegisterHotKey(gMain, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'O');
  RegisterHotKey(gMain, 2, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'L');

  MediaStart(gMain, WM_APP_MEDIA);
  SetTimer(gMain, TIMER_TRIM, 5000, nullptr);
  SetTimer(gMain, TIMER_WATCH, 2000, nullptr);
  // Started by hand: show the main window. Started with Windows (--tray): only the overlay and tray icon.
  if (AutoStartOn()) SetAutoStart(true);  // refreshes an older entry that lacks --tray
  if (!wcsstr(GetCommandLineW(), L"--tray")) UiOpen();
  OverlayRefresh();  // only when the main window did not open

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  Shell_NotifyIconW(NIM_DELETE, &gNid);
  gQuitting = true;
  UiClose();
  Save();
  ExitProcess(0);  // background threads may be waiting on the network
}
