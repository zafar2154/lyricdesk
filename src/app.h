// State and functions shared between the overlay/tray (main.cpp) and the main window (ui.cpp).
#pragma once
#include "util.h"
#include "lyrics.h"
#include "settings.h"

#include <algorithm>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

struct Track {
  std::wstring key, title, artist, album;
  int64_t durationMs = 0;
};

enum { X_NONE, X_LOADING, X_DONE, X_ERROR, X_SKIP };
struct Extra {  // romanization or translation of the current lyrics
  std::wstring key;
  std::string lang;
  int status = X_NONE;
  std::vector<std::wstring> lines;
  std::string err;
};

struct DLine {
  Line line;
  std::wstring sub, tr;  // romanization (or the original in "replace" mode), translation
};

extern Settings S;
extern HINSTANCE gInst;
extern HWND gMain, gOv;
extern ComPtr<ID2D1Factory> gD2D;
extern ComPtr<IDWriteFactory> gDW;

extern bool gHasTrack, gPlaying;
extern Track gTrack;
extern std::wstring gLyrKey;
extern LyricsResult gLyr;
extern Extra gRom, gTr;
extern std::vector<uint8_t> gArt;  // album art file bytes (only while the main window is open)
extern std::wstring gArtKey;       // track key the art belongs to

int64_t ClockPosition();  // playback position in ms (without the sync offset)
void PlayerCommand(const char* cmd, int64_t arg = 0);  // toggle | next | previous | seek

// Karaoke words that hop as they are sung, and glow on long notes (overlay and main window).
struct WordRect { UINT32 pos, len; float left, top, width, height; };  // a word's range and box in its layout
// One smooth hop, up and back down: height 0..1 over t = 0..1, 0 outside.
float Hop(float t);
// How long word `w` hops when its singing starts (then it rests in place): its own length, 220..500 ms.
inline int WordHopMs(const Word& w) { return std::clamp(w.end - w.start, 220, 500); }
// How high word `w` hops (0..lift) and how much it glows (0..1) at lyric time lp.
void WordMotion(const Word& w, int64_t lp, float lift, float& rise, float& glow);
// Draws `layout` at `at`: word i in fill[i], raised by rise[i], with a glow of glowColor where glow[i] > 0 and,
// when outline > 0, an outline. `tmp` is a scratch brush. Leaves drawing effects set on the layout.
void DrawRisingWords(ID2D1RenderTarget* rt, IDWriteTextLayout* layout, D2D1_POINT_2F at, const std::vector<WordRect>& boxes,
                     ID2D1Brush* const* fill, const float* rise, const float* glow, D2D1_COLOR_F glowColor, float glowR,
                     float outline, D2D1_COLOR_F outlineColor, ID2D1SolidColorBrush* tmp);
// Synced lines with romanization/translation for the overlay or the main window.
std::vector<DLine> BuildDisplay(bool forOverlay);
// Plain-lyrics rows (text, sub, tr) for the main window.
std::vector<DLine> BuildPlain();

void SetVisible(bool v);   // on: also closes the main window
bool OverlayOn();          // switched on and the main window is closed
void OverlayRefresh();     // shows or hides the overlay to match OverlayOn()
void SetLocked(bool v);
void SettingsChanged(bool saveNow);  // redraws everything; saves now or shortly after
void LyricsOptionsChanged();         // romanization/translation options changed
void RetryExtras();
void ResetOverlayPosition();
bool PickColor(uint32_t& c, HWND owner);
bool PickFont(std::wstring& font, int* sizePx, int& weight, HWND owner);
bool AutoStartOn();
void SetAutoStart(bool on);
void OpenSettingsFile();
void TrimMemory();
void ShowMenu();
void QuitApp();

// Main window (ui.cpp)
void UiOpen(const wchar_t* settingsTab = nullptr);  // tab: lyrics | overlay | language | general
void UiClose();
void UiCloseSoon();  // closes the main window from the message loop (safe inside its own handlers)
bool UiIsOpen();
void UiOnTrack();
void UiOnPlayback();
void UiOnLyrics();
void UiOnArt();
void UiOnSettings();
void UiRegisterClass();
