#include "settings.h"
#include <algorithm>
#include <cmath>

static const uint32_t KEEP = 0xFFFFFFFF;

const Preset kPresets[6] = {
    {L"Dark box", 0x0C0C12, 72, 0xFFFFFF, 0xFFFFFF, 45, 0, 0x000000, 50, 16},
    {L"Solid black", 0x000000, 92, 0xFFFFFF, 0xFFFFFF, 50, 0, 0x000000, 0, 12},
    {L"Karaoke", 0x000000, 55, 0xFFD84D, 0xFFFFFF, 90, 2, 0x000000, 40, 16},
    {L"Outline only", KEEP, 0, 0xFFFFFF, 0xFFFFFF, 65, 3, 0x000000, 70, -1},
    {L"Light box", 0xF4F4F7, 90, 0x14141C, 0x14141C, 40, 0, 0x000000, 0, 16},
    {L"Neon", 0x0A0014, 70, 0xFF5CD6, 0xD7CCFF, 55, 0, 0x000000, 60, 20},
};

const Lang kLangs[22] = {
    {"id", L"Indonesian"}, {"en", L"English"}, {"ms", L"Malay"}, {"jw", L"Javanese"}, {"su", L"Sundanese"},
    {"ja", L"Japanese"}, {"ko", L"Korean"}, {"zh-CN", L"Chinese (Simplified)"}, {"zh-TW", L"Chinese (Traditional)"},
    {"th", L"Thai"}, {"vi", L"Vietnamese"}, {"tl", L"Filipino"}, {"hi", L"Hindi"}, {"ar", L"Arabic"},
    {"es", L"Spanish"}, {"pt", L"Portuguese"}, {"fr", L"French"}, {"de", L"German"}, {"it", L"Italian"},
    {"nl", L"Dutch"}, {"ru", L"Russian"}, {"tr", L"Turkish"},
};

void ApplyPreset(Settings& s, int i) {
  const Preset& p = kPresets[i];
  if (p.bgColor != KEEP) s.bgColor = p.bgColor;
  s.bgOpacity = p.bgOpacity;
  s.sungColor = p.sung;
  s.unsungColor = p.unsung;
  s.unsungOpacity = p.unsungOpacity;
  s.outline = p.outline;
  s.outlineColor = p.outlineColor;
  s.shadow = p.shadow;
  if (p.radius >= 0) s.radius = p.radius;
}

static std::wstring AppDataDir() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
  return std::wstring(buf, n) + L"\\LyricDesk";
}

std::wstring SettingsPath() { return AppDataDir() + L"\\native.ini"; }

FILETIME SettingsFileTime() {
  WIN32_FILE_ATTRIBUTE_DATA d{};
  GetFileAttributesExW(SettingsPath().c_str(), GetFileExInfoStandard, &d);
  return d.ftLastWriteTime;
}

static std::wstring FormatColor(uint32_t c) {
  wchar_t b[16];
  swprintf(b, 16, L"#%06x", c & 0xFFFFFF);
  return b;
}

static bool ParseColor(const std::wstring& v, uint32_t& out) {
  if (v.size() != 7 || v[0] != L'#') return false;
  wchar_t* end = nullptr;
  unsigned long n = wcstoul(v.c_str() + 1, &end, 16);
  if (!end || *end) return false;
  out = (uint32_t)n;
  return true;
}

// ---------------- INI ----------------

static std::wstring IniStr(const wchar_t* sec, const wchar_t* key, const std::wstring& def) {
  wchar_t buf[256];
  GetPrivateProfileStringW(sec, key, def.c_str(), buf, 256, SettingsPath().c_str());
  return Trim(buf);
}

static int IniInt(const wchar_t* sec, const wchar_t* key, int def, int lo, int hi) {
  std::wstring v = IniStr(sec, key, L"");
  if (v.empty()) return def;
  return std::clamp(_wtoi(v.c_str()), lo, hi);
}

static bool IniBool(const wchar_t* sec, const wchar_t* key, bool def) {
  std::wstring v = IniStr(sec, key, L"");
  if (v.empty()) return def;
  return v == L"1" || v == L"true" || v == L"yes" || v == L"on";
}

static void IniColor(const wchar_t* sec, const wchar_t* key, uint32_t& c) {
  ParseColor(IniStr(sec, key, L""), c);
}

static void Put(const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
  WritePrivateProfileStringW(sec, key, v.c_str(), SettingsPath().c_str());
}
static void Put(const wchar_t* sec, const wchar_t* key, int v) { Put(sec, key, std::to_wstring(v)); }

// ---------------- Import from the Electron version ----------------

static void ImportElectron(Settings& s, bool mainOnly) {
  HANDLE f = CreateFileW((AppDataDir() + L"\\config.json").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         nullptr, OPEN_EXISTING, 0, nullptr);
  if (f == INVALID_HANDLE_VALUE) return;
  std::string text;
  DWORD size = GetFileSize(f, nullptr), read = 0;
  if (size != INVALID_FILE_SIZE && size < 4 * 1024 * 1024) {
    text.resize(size);
    if (!ReadFile(f, text.data(), size, &read, nullptr)) read = 0;
    text.resize(read);
  }
  CloseHandle(f);
  Json j;
  if (!ParseJson(text, j)) return;

  // Main window look
  const Json& p = j["prefs"];
  if (p["theme"].IsStr()) {
    const std::string& t = p["theme"].s;
    s.theme = t == "dark" ? 1 : t == "black" ? 2 : t == "custom" ? 3 : 0;
  }
  if (p["bgColor"].IsStr()) ParseColor(Widen(p["bgColor"].s), s.mainBg);
  if (p["sungColor"].IsStr()) ParseColor(Widen(p["sungColor"].s), s.mainSung);
  if (p["font"].NonEmptyStr()) s.mainFont = Widen(p["font"].s);
  if (p["fontSize"].IsNum()) s.mainSize = std::clamp((int)p["fontSize"].n, 60, 160);
  if (p["fontWeight"].IsNum()) s.mainWeight = std::clamp((int)p["fontWeight"].n, 300, 900);
  if (p["align"].IsStr()) s.mainAlign = p["align"].s == "center" ? 1 : 0;
  const Json& mb = j["mainBounds"];
  if (mb["width"].IsNum() && mb["height"].IsNum() && mb["x"].IsNum() && mb["y"].IsNum()) {
    double k = GetDpiForSystem() / 96.0;
    s.mainX = (int)std::lround(mb["x"].n * k);
    s.mainY = (int)std::lround(mb["y"].n * k);
    s.mainW = (int)std::lround(mb["width"].n * k);
    s.mainH = (int)std::lround(mb["height"].n * k);
    s.hasMainBounds = true;
  }
  if (mainOnly) return;

  const Json& o = j["prefs"]["overlay"];
  auto num = [&](const char* k, int& v, int lo, int hi) { if (o[k].IsNum()) v = std::clamp((int)o[k].n, lo, hi); };
  auto col = [&](const char* k, uint32_t& v) { if (o[k].IsStr()) ParseColor(Widen(o[k].s), v); };
  if (o["font"].NonEmptyStr()) s.font = Widen(o["font"].s);
  num("fontSize", s.fontSize, 14, 96);
  num("fontWeight", s.fontWeight, 300, 900);
  col("sungColor", s.sungColor);
  col("unsungColor", s.unsungColor);
  num("unsungOpacity", s.unsungOpacity, 0, 100);
  col("bgColor", s.bgColor);
  num("bgOpacity", s.bgOpacity, 0, 100);
  num("radius", s.radius, 0, 40);
  num("outline", s.outline, 0, 6);
  col("outlineColor", s.outlineColor);
  num("shadow", s.shadow, 0, 100);
  if (o["align"].IsStr()) s.align = o["align"].s == "left" ? 0 : o["align"].s == "right" ? 2 : 1;
  if (o["showNext"].type == Json::Bool) s.showNext = o["showNext"].b;
  if (o["showTitle"].type == Json::Bool) s.showTitle = o["showTitle"].b;

  if (p["performance"]["overlayFps"].IsNum()) s.fps = p["performance"]["overlayFps"].n >= 60 ? 60 : 30;
  const Json& r = p["romanization"];
  if (r.type == Json::Obj) {
    s.romanization = !r["enabled"].True() ? 0 : r["mode"].s == "replace" ? 2 : 1;
    if (r["main"].type == Json::Bool) s.romMain = r["main"].b;
    if (r["overlay"].type == Json::Bool) s.romOverlay = r["overlay"].b;
  }
  const Json& t = p["translation"];
  if (t.type == Json::Obj) {
    s.translate = t["enabled"].True();
    if (t["lang"].NonEmptyStr()) s.lang = t["lang"].s;
    if (t["main"].type == Json::Bool) s.trMain = t["main"].b;
    if (t["overlay"].type == Json::Bool) s.trOverlay = t["overlay"].b;
  }
  if (j["offsetMs"].IsNum()) s.offsetMs = std::clamp((int)j["offsetMs"].n, -5000, 5000);
  if (j["overlayLocked"].type == Json::Bool) s.locked = j["overlayLocked"].b;

  // Electron stores bounds in DIPs; convert with the system scale.
  const Json& b = j["overlayBounds"];
  if (b["width"].IsNum() && b["height"].IsNum() && b["x"].IsNum() && b["y"].IsNum()) {
    double k = GetDpiForSystem() / 96.0;
    s.x = (int)std::lround(b["x"].n * k);
    s.y = (int)std::lround(b["y"].n * k);
    s.w = (int)std::lround(b["width"].n * k);
    s.h = (int)std::lround(b["height"].n * k);
    s.hasBounds = true;
  }
}

void LoadSettings(Settings& s) {
  if (GetFileAttributesW(SettingsPath().c_str()) == INVALID_FILE_ATTRIBUTES) {
    CreateDirectoryW(AppDataDir().c_str(), nullptr);
    // A UTF-16 byte-order mark makes the INI functions keep non-English font names intact.
    HANDLE f = CreateFileW(SettingsPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
      const wchar_t bom = 0xFEFF;
      DWORD written;
      WriteFile(f, &bom, sizeof(bom), &written, nullptr);
      CloseHandle(f);
    }
    ImportElectron(s, false);
    SaveSettings(s);
    return;
  }
  bool hasMain = !IniStr(L"main", L"theme", L"").empty();
  const wchar_t* O = L"overlay";
  std::wstring font = IniStr(O, L"font", s.font);
  if (!font.empty() && font.size() < 64) s.font = font;
  s.fontSize = IniInt(O, L"fontSize", s.fontSize, 14, 96);
  s.fontWeight = IniInt(O, L"fontWeight", s.fontWeight, 300, 900);
  IniColor(O, L"sungColor", s.sungColor);
  IniColor(O, L"unsungColor", s.unsungColor);
  s.unsungOpacity = IniInt(O, L"unsungOpacity", s.unsungOpacity, 0, 100);
  IniColor(O, L"bgColor", s.bgColor);
  s.bgOpacity = IniInt(O, L"bgOpacity", s.bgOpacity, 0, 100);
  s.radius = IniInt(O, L"radius", s.radius, 0, 40);
  s.outline = IniInt(O, L"outline", s.outline, 0, 6);
  IniColor(O, L"outlineColor", s.outlineColor);
  s.shadow = IniInt(O, L"shadow", s.shadow, 0, 100);
  std::wstring a = IniStr(O, L"align", L"center");
  s.align = a == L"left" ? 0 : a == L"right" ? 2 : 1;
  s.showNext = IniBool(O, L"showNext", s.showNext);
  s.showTitle = IniBool(O, L"showTitle", s.showTitle);
  s.fps = IniInt(O, L"fps", s.fps, 30, 60) >= 60 ? 60 : 30;

  const wchar_t* W = L"window";
  s.visible = IniBool(W, L"visible", s.visible);
  s.locked = IniBool(W, L"locked", s.locked);
  s.w = IniInt(W, L"width", 0, 0, 20000);
  s.h = IniInt(W, L"height", 0, 0, 20000);
  s.x = IniInt(W, L"x", 0, -100000, 100000);
  s.y = IniInt(W, L"y", 0, -100000, 100000);
  s.hasBounds = s.w > 0 && s.h > 0;

  const wchar_t* L_ = L"lyrics";
  s.offsetMs = IniInt(L_, L"offsetMs", s.offsetMs, -5000, 5000);
  std::wstring rm = IniStr(L_, L"romanization", L"below");
  s.romanization = rm == L"off" ? 0 : rm == L"replace" ? 2 : 1;
  s.translate = IniBool(L_, L"translate", s.translate);
  std::string lang = Narrow(IniStr(L_, L"translateTo", Widen(s.lang)));
  if (!lang.empty() && lang.size() <= 8) s.lang = lang;
  s.romMain = IniBool(L_, L"romanizeMain", s.romMain);
  s.romOverlay = IniBool(L_, L"romanizeOverlay", s.romOverlay);
  s.trMain = IniBool(L_, L"translateMain", s.trMain);
  s.trOverlay = IniBool(L_, L"translateOverlay", s.trOverlay);

  if (!hasMain) {
    // Settings file from before the main window existed: take its look from the Electron version once.
    ImportElectron(s, true);
    SaveSettings(s);
    return;
  }
  const wchar_t* M = L"main";
  std::wstring th = IniStr(M, L"theme", L"album");
  s.theme = th == L"dark" ? 1 : th == L"black" ? 2 : th == L"custom" ? 3 : 0;
  IniColor(M, L"bgColor", s.mainBg);
  IniColor(M, L"sungColor", s.mainSung);
  std::wstring mf = IniStr(M, L"font", s.mainFont);
  if (!mf.empty() && mf.size() < 64) s.mainFont = mf;
  s.mainSize = IniInt(M, L"fontSize", s.mainSize, 60, 160);
  s.mainWeight = IniInt(M, L"fontWeight", s.mainWeight, 300, 900);
  s.mainAlign = IniStr(M, L"align", L"left") == L"center" ? 1 : 0;
  s.mainW = IniInt(M, L"width", 0, 0, 20000);
  s.mainH = IniInt(M, L"height", 0, 0, 20000);
  s.mainX = IniInt(M, L"x", 0, -100000, 100000);
  s.mainY = IniInt(M, L"y", 0, -100000, 100000);
  s.hasMainBounds = s.mainW > 0 && s.mainH > 0;
  s.mainMax = IniBool(M, L"maximized", false);
}

void SaveSettings(const Settings& s) {
  const wchar_t* O = L"overlay";
  Put(O, L"font", s.font);
  Put(O, L"fontSize", s.fontSize);
  Put(O, L"fontWeight", s.fontWeight);
  Put(O, L"sungColor", FormatColor(s.sungColor));
  Put(O, L"unsungColor", FormatColor(s.unsungColor));
  Put(O, L"unsungOpacity", s.unsungOpacity);
  Put(O, L"bgColor", FormatColor(s.bgColor));
  Put(O, L"bgOpacity", s.bgOpacity);
  Put(O, L"radius", s.radius);
  Put(O, L"outline", s.outline);
  Put(O, L"outlineColor", FormatColor(s.outlineColor));
  Put(O, L"shadow", s.shadow);
  Put(O, L"align", s.align == 0 ? L"left" : s.align == 2 ? L"right" : L"center");
  Put(O, L"showNext", s.showNext ? 1 : 0);
  Put(O, L"showTitle", s.showTitle ? 1 : 0);
  Put(O, L"fps", s.fps);

  const wchar_t* W = L"window";
  Put(W, L"visible", s.visible ? 1 : 0);
  Put(W, L"locked", s.locked ? 1 : 0);
  if (s.hasBounds) {
    Put(W, L"x", s.x);
    Put(W, L"y", s.y);
    Put(W, L"width", s.w);
    Put(W, L"height", s.h);
  }

  const wchar_t* L_ = L"lyrics";
  Put(L_, L"offsetMs", s.offsetMs);
  Put(L_, L"romanization", s.romanization == 0 ? L"off" : s.romanization == 2 ? L"replace" : L"below");
  Put(L_, L"translate", s.translate ? 1 : 0);
  Put(L_, L"translateTo", Widen(s.lang));
  Put(L_, L"romanizeMain", s.romMain ? 1 : 0);
  Put(L_, L"romanizeOverlay", s.romOverlay ? 1 : 0);
  Put(L_, L"translateMain", s.trMain ? 1 : 0);
  Put(L_, L"translateOverlay", s.trOverlay ? 1 : 0);

  const wchar_t* M = L"main";
  const wchar_t* themes[] = {L"album", L"dark", L"black", L"custom"};
  Put(M, L"theme", themes[std::clamp(s.theme, 0, 3)]);
  Put(M, L"bgColor", FormatColor(s.mainBg));
  Put(M, L"sungColor", FormatColor(s.mainSung));
  Put(M, L"font", s.mainFont);
  Put(M, L"fontSize", s.mainSize);
  Put(M, L"fontWeight", s.mainWeight);
  Put(M, L"align", s.mainAlign ? L"center" : L"left");
  if (s.hasMainBounds) {
    Put(M, L"x", s.mainX);
    Put(M, L"y", s.mainY);
    Put(M, L"width", s.mainW);
    Put(M, L"height", s.mainH);
  }
  Put(M, L"maximized", s.mainMax ? 1 : 0);
}
