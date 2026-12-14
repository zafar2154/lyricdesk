// Lyrics (LRCLIB + LRC parser with per-word timing), romanization and translation.
#pragma once
#include "util.h"

struct Word {
  std::wstring text;
  int start = 0, end = 0;  // ms
};

struct Line {
  int time = 0, end = 0;  // ms
  std::wstring text;
  bool interlude = false;
  std::vector<Word> words;
};

enum class LyrStatus { Loading, Synced, Plain, Instrumental, None, Error };

struct LyricsResult {
  LyrStatus status = LyrStatus::None;
  std::vector<Line> lines;          // only for Synced
  std::vector<std::wstring> plain;  // only for Plain: one entry per line
  std::string error;
};

struct TrackInfo {
  std::wstring title, artist, album;
  int64_t durationMs = 0;
};

LyricsResult FetchLyrics(const TrackInfo& t);
std::vector<Line> ParseLrc(const std::wstring& lrc, int64_t durationMs);

// A copy of `line` showing `text` (e.g. romaji), with word timings spread over the line's sung span.
Line RetimedLine(const Line& line, const std::wstring& text);

bool NeedsRomanization(const std::vector<std::wstring>& texts);
// out[i] is empty when line i needs no romanization. Korean is done offline; the rest via Google.
bool RomanizeLines(const std::vector<std::wstring>& texts, std::vector<std::wstring>& out, std::string& err);
// Google Translate's free web endpoint. out[i] is empty when the translation equals the original.
bool TranslateLines(const std::vector<std::wstring>& texts, const std::string& lang, std::vector<std::wstring>& out,
                    bool& sameLanguage, std::string& err);
