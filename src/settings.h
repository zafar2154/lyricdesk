// Settings stored in %APPDATA%\LyricDesk\native.ini (plain text, editable by hand).
// On first run the overlay look is imported from the Electron version's config.json.
#pragma once
#include "util.h"

struct Settings {
  // Overlay look
  std::wstring font = L"Segoe UI Variable Display";
  int fontSize = 34;        // DIP (CSS px)
  int fontWeight = 800;
  uint32_t sungColor = 0xFFFFFF;    // 0xRRGGBB
  uint32_t unsungColor = 0xFFFFFF;
  int unsungOpacity = 45;   // %
  uint32_t bgColor = 0x0C0C12;
  int bgOpacity = 72;       // %
  int radius = 16;
  int outline = 0;          // px
  uint32_t outlineColor = 0x000000;
  int shadow = 50;          // %
  int align = 1;            // 0 left, 1 center, 2 right
  bool showNext = true;
  bool showTitle = false;
  int fps = 30;             // 30 | 60

  // Window
  bool visible = true;
  bool locked = false;
  bool hasBounds = false;
  int x = 0, y = 0, w = 0, h = 0;  // physical pixels

  // Lyrics
  int offsetMs = 0;
  int romanization = 1;     // 0 off, 1 below the lyrics, 2 replace the lyrics
  bool romMain = true, romOverlay = true;
  bool translate = false;
  std::string lang = "id";
  bool trMain = true, trOverlay = true;

  // Main window
  int theme = 0;            // 0 album colors, 1 dark, 2 black, 3 custom
  uint32_t mainBg = 0x1D1B2E;       // custom theme background
  uint32_t mainSung = 0xFFFFFF;     // sung words / active line
  std::wstring mainFont = L"Segoe UI Variable Display";
  int mainSize = 100;       // % (60-160)
  int mainWeight = 800;
  int mainAlign = 0;        // 0 left, 1 center
  bool hasMainBounds = false;
  int mainX = 0, mainY = 0, mainW = 0, mainH = 0;  // physical pixels
  bool mainMax = false;
};

struct Preset {
  const wchar_t* name;
  uint32_t bgColor; int bgOpacity; uint32_t sung, unsung; int unsungOpacity, outline; uint32_t outlineColor; int shadow, radius;
};
extern const Preset kPresets[6];

struct Lang { const char* code; const wchar_t* name; };
extern const Lang kLangs[22];

std::wstring SettingsPath();
void LoadSettings(Settings& s);   // also imports from the Electron config on first run
void SaveSettings(const Settings& s);
FILETIME SettingsFileTime();
void ApplyPreset(Settings& s, int i);
