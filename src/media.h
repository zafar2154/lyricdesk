// Reads the Spotify desktop app through Windows' media session (SMTC) on a background thread.
#pragma once
#include "util.h"

struct MediaSample {
  bool ok = false;
  std::wstring error;
  bool found = false;
  std::wstring title, artist, album;
  bool playing = false;
  int64_t positionMs = 0, durationMs = 0;
  int64_t lastUpdated = 0;  // Unix ms when Spotify reported positionMs
  int64_t now = 0;          // Unix ms when this sample was taken
  std::vector<uint8_t> art; // album art file (JPEG/PNG), sent once per track while wanted
};

// Posts `msg` to `hwnd` with a heap MediaSample* in lParam (the receiver deletes it) about twice a second.
void MediaStart(HWND hwnd, UINT msg);
// "toggle" | "next" | "previous" | "seek <ms>"
void MediaCommand(const std::string& cmd);
// Album art is only read while the main window is open.
void MediaWantArt(bool on);
