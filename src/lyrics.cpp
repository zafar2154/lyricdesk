#include "lyrics.h"
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <regex>

static bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }

// ---------------- LRCLIB ----------------

// Returns false on a network/server error. A 404 gives true with a Null result.
static bool Lrclib(const wchar_t* endpoint, const std::vector<std::pair<const char*, std::string>>& params, Json& out) {
  std::string q;
  for (auto& kv : params) {
    if (kv.second.empty()) continue;
    q += q.empty() ? "?" : "&";
    q += kv.first;
    q += '=';
    q += UrlEncode(kv.second);
  }
  HttpResult r = Http(L"GET", L"lrclib.net", std::wstring(L"/api") + endpoint + Widen(q), std::string(), nullptr, 12000);
  out = Json();
  if (r.status == 404) return true;
  if (r.status != 200) return false;
  return ParseJson(r.body, out);
}

// "Song - Remastered 2011", "Song (feat. X)", "Song - Live at ..." -> "Song"
static std::wstring CleanTitle(const std::wstring& title) {
  static const std::wregex paren(
      L"\\s*[(\\[][^)\\]]*(feat\\.|ft\\.|with |remaster|live|version|edit|mix|mono|stereo|bonus)[^)\\]]*[)\\]]",
      std::regex::icase);
  static const std::wregex dash(L"\\s+-\\s+.*(remaster|live|version|edit|mix|mono|stereo|radio|acoustic|from ).*$",
                                std::regex::icase);
  std::wstring t = std::regex_replace(title, paren, L"");
  t = std::regex_replace(t, dash, L"");
  return Trim(t);
}

static bool HasSynced(const Json& r) { return r["syncedLyrics"].NonEmptyStr(); }
static bool HasPlain(const Json& r) { return r["plainLyrics"].NonEmptyStr(); }
static bool IsInstr(const Json& r) { return r["instrumental"].True(); }

static const Json* PickBest(const Json& results, int durationSec) {
  const Json* bestSynced = nullptr;
  const Json* bestPlain = nullptr;
  double dSynced = 1e9, dPlain = 1e9;
  for (const Json& r : results.items) {
    double diff = std::fabs((r["duration"].IsNum() ? r["duration"].n : 0) - durationSec);
    if (durationSec && diff > 8) continue;
    if (HasSynced(r)) {
      if (diff < dSynced) { dSynced = diff; bestSynced = &r; }
    } else if (HasPlain(r) || IsInstr(r)) {
      if (diff < dPlain) { dPlain = diff; bestPlain = &r; }
    }
  }
  return bestSynced ? bestSynced : bestPlain;
}

// ---------------- Consensus timing ----------------
// LRCLIB often holds several uploads of one song, and one of them can be
// shifted by seconds (made for another release, or just badly timed). /get may
// return exactly that one, so its timing is checked against the others.

static bool ReadTime(const std::wstring& s, size_t& i, wchar_t open, wchar_t close, int& ms);

// Line start times keyed by "normalized text#occurrence".
static std::vector<std::pair<std::wstring, int>> Cues(const std::string& lrc) {
  std::vector<std::pair<std::wstring, int>> out;
  std::wstring s = Widen(lrc);
  size_t a = 0;
  while (a < s.size()) {
    size_t b = s.find(L'\n', a);
    if (b == std::wstring::npos) b = s.size();
    std::wstring line = s.substr(a, b - a);
    a = b + 1;
    size_t i = 0;
    std::vector<int> times;
    int ms;
    while (ReadTime(line, i, L'[', L']', ms)) times.push_back(ms);
    std::wstring key;
    for (; i < line.size(); i++) {
      if (line[i] == L'<') {  // skip word tags
        size_t k = i;
        if (ReadTime(line, k, L'<', L'>', ms)) { i = k - 1; continue; }
      }
      if (std::iswalnum(line[i])) key += (wchar_t)std::towlower(line[i]);
    }
    if (key.empty()) continue;
    for (int t : times) out.push_back({key, t});
  }
  std::stable_sort(out.begin(), out.end(), [](auto& x, auto& y) { return x.second < y.second; });
  std::vector<std::pair<std::wstring, int>> keyed;
  keyed.reserve(out.size());
  for (auto& c : out) {
    int n = 0;
    for (auto& k : keyed)
      if (k.first.compare(0, c.first.size(), c.first) == 0 && k.first.size() > c.first.size() &&
          k.first[c.first.size()] == L'#')
        n++;
    keyed.push_back({c.first + L"#" + std::to_wstring(n), c.second});
  }
  return keyed;
}

// Median shift of b against a over the lines they share; false if too few match.
static bool Shift(const std::vector<std::pair<std::wstring, int>>& a,
                  const std::vector<std::pair<std::wstring, int>>& b, int& out) {
  std::vector<int> d;
  for (auto& x : a)
    for (auto& y : b)
      if (x.first == y.first) { d.push_back(y.second - x.second); break; }
  if (d.size() < 4 || d.size() * 2 < std::min(a.size(), b.size())) return false;
  std::nth_element(d.begin(), d.begin() + d.size() / 2, d.end());
  out = d[d.size() / 2];
  return true;
}

// The candidate whose timing most others agree with (within 400 ms). `prefer`
// wins unless a clearly larger group disagrees with it.
static const Json* Consensus(const std::vector<const Json*>& cands, const Json* prefer) {
  constexpr int kAgree = 400;
  std::vector<std::vector<std::pair<std::wstring, int>>> cues;
  for (const Json* c : cands) cues.push_back(Cues((*c)["syncedLyrics"].s));
  size_t n = cands.size(), best = SIZE_MAX, pi = SIZE_MAX;
  std::vector<int> agree(n, 0);
  for (size_t i = 0; i < n; i++) {
    if (cands[i] == prefer) pi = i;
    for (size_t j = 0; j < n; j++) {
      int d;
      if (i != j && Shift(cues[i], cues[j], d) && std::abs(d) <= kAgree) agree[i]++;
    }
    if (best == SIZE_MAX || agree[i] > agree[best]) best = i;
  }
  if (pi == SIZE_MAX || best == SIZE_MAX) return best == SIZE_MAX ? prefer : cands[best];
  int d;
  bool sameAsBest = pi == best || (Shift(cues[pi], cues[best], d) && std::abs(d) <= kAgree);
  if (sameAsBest || agree[best] < 2 || agree[best] <= agree[pi]) return prefer;
  return cands[best];
}

// `prefer` checked against the synced search results of the same length.
static const Json* PickConsensus(const Json& results, int durationSec, const Json* prefer) {
  std::vector<const Json*> c;
  if (prefer) c.push_back(prefer);
  for (const Json& r : results.items) {
    if (c.size() >= 16) break;
    if (!HasSynced(r)) continue;
    if (durationSec && !(r["duration"].IsNum() && std::fabs(r["duration"].n - durationSec) <= 2)) continue;
    if (prefer && r["id"].IsNum() && (*prefer)["id"].IsNum() && r["id"].n == (*prefer)["id"].n) continue;
    c.push_back(&r);
  }
  return c.size() < 3 ? prefer : Consensus(c, prefer);
}

LyricsResult FetchLyrics(const TrackInfo& t) {
  LyricsResult res;
  std::string title = Narrow(t.title);
  // Spotify reports several artists as "A, B": search with the first one.
  std::wstring artistW = t.artist.substr(0, t.artist.find(L", "));
  std::string artist = Narrow(artistW);
  int durationSec = (int)std::llround(t.durationMs / 1000.0);

  bool anyOk = false;
  Json rec;  // best record so far (Null = none)
  Json j;
  if (Lrclib(L"/get", {{"track_name", title}, {"artist_name", artist}, {"album_name", Narrow(t.album)},
                       {"duration", durationSec ? std::to_string(durationSec) : std::string()}}, j)) {
    anyOk = true;
    if (j.type == Json::Obj) rec = j;
  }
  if (rec.type == Json::Obj && HasSynced(rec) && Lrclib(L"/search", {{"track_name", title}, {"artist_name", artist}}, j) &&
      j.type == Json::Arr) {
    const Json* pick = PickConsensus(j, durationSec, &rec);
    if (pick != &rec) { Json chosen = *pick; rec = std::move(chosen); }
  }
  if (!(rec.type == Json::Obj && (HasSynced(rec) || IsInstr(rec)))) {
    std::wstring cleaned = CleanTitle(t.title);
    std::vector<std::vector<std::pair<const char*, std::string>>> queries;
    queries.push_back({{"track_name", title}, {"artist_name", artist}});
    if (!cleaned.empty() && cleaned != t.title) queries.push_back({{"track_name", Narrow(cleaned)}, {"artist_name", artist}});
    queries.push_back({{"q", Narrow((cleaned.empty() ? t.title : cleaned) + L" " + artistW)}});
    for (auto& q : queries) {
      if (!Lrclib(L"/search", q, j)) continue;
      anyOk = true;
      const Json* best = j.type == Json::Arr ? PickBest(j, durationSec) : nullptr;
      if (best && HasSynced(*best)) best = PickConsensus(j, durationSec, best);
      if (best && (HasSynced(*best) || IsInstr(*best))) { rec = *best; break; }
      if (best && rec.type != Json::Obj) rec = *best;
    }
  }

  if (rec.type != Json::Obj) {
    if (!anyOk) { res.status = LyrStatus::Error; res.error = "Could not reach LRCLIB."; }
    else res.status = LyrStatus::None;
  } else if (IsInstr(rec)) {
    res.status = LyrStatus::Instrumental;
  } else if (HasSynced(rec)) {
    res.lines = ParseLrc(Widen(rec["syncedLyrics"].s), t.durationMs);
    res.status = res.lines.empty() ? LyrStatus::None : LyrStatus::Synced;
  } else if (HasPlain(rec)) {
    res.status = LyrStatus::Plain;
    std::wstring text = Widen(rec["plainLyrics"].s);
    size_t a = 0;
    for (;;) {
      size_t b = text.find(L'\n', a);
      std::wstring line = text.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a);
      if (!line.empty() && line.back() == L'\r') line.pop_back();
      res.plain.push_back(line);
      if (b == std::wstring::npos) break;
      a = b + 1;
    }
  } else {
    res.status = LyrStatus::None;
  }
  return res;
}

// ---------------- LRC parsing ----------------

// Reads "[mm:ss.xx]" (or "<mm:ss.xx>") at s[i]; advances i past it.
static bool ReadTime(const std::wstring& s, size_t& i, wchar_t open, wchar_t close, int& ms) {
  size_t j = i;
  if (j >= s.size() || s[j] != open) return false;
  j++;
  int mins = 0, nd = 0;
  while (j < s.size() && IsDigit(s[j]) && nd < 3) { mins = mins * 10 + (s[j] - L'0'); j++; nd++; }
  if (!nd || j >= s.size() || s[j] != L':') return false;
  j++;
  int secs = 0;
  nd = 0;
  while (j < s.size() && IsDigit(s[j]) && nd < 2) { secs = secs * 10 + (s[j] - L'0'); j++; nd++; }
  if (!nd) return false;
  double frac = 0;
  if (j + 1 < s.size() && (s[j] == L'.' || s[j] == L':') && IsDigit(s[j + 1])) {
    j++;
    double scale = 0.1;
    nd = 0;
    while (j < s.size() && IsDigit(s[j]) && nd < 3) { frac += (s[j] - L'0') * scale; scale /= 10; j++; nd++; }
  }
  if (j >= s.size() || s[j] != close) return false;
  ms = (int)std::llround((mins * 60.0 + secs + frac) * 1000);
  i = j + 1;
  return true;
}

static size_t FindWordTag(const std::wstring& s, size_t from) {
  for (size_t k = s.find(L'<', from); k != std::wstring::npos; k = s.find(L'<', k + 1)) {
    size_t i = k;
    int ms;
    if (ReadTime(s, i, L'<', L'>', ms)) return k;
  }
  return std::wstring::npos;
}

struct Tagged {
  std::wstring text;
  bool hasStart = false;
  int start = 0;
  bool hasEnd = false;
  int endTag = 0;
};

struct RawLine {
  int time = 0;
  int shift = 0;
  std::wstring text;
  std::vector<Tagged> tagged;
};

static bool IsCjk(wchar_t c) {
  return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF);
}

// "\S+\s*" tokens.
static std::vector<std::wstring> Tokens(const std::wstring& text) {
  std::vector<std::wstring> out;
  size_t i = 0;
  while (i < text.size() && iswspace(text[i])) i++;
  while (i < text.size()) {
    size_t a = i;
    while (i < text.size() && !iswspace(text[i])) i++;
    while (i < text.size() && iswspace(text[i])) i++;
    out.push_back(text.substr(a, i - a));
  }
  return out;
}

static std::vector<std::wstring> SplitWords(const std::wstring& text) {
  bool space = std::any_of(text.begin(), text.end(), [](wchar_t c) { return iswspace(c) != 0; });
  bool cjk = std::any_of(text.begin(), text.end(), IsCjk);
  if (space || !cjk) return Tokens(text);
  std::vector<std::wstring> out;  // one "word" per character
  for (size_t i = 0; i < text.size(); i++) {
    if (IS_HIGH_SURROGATE(text[i]) && i + 1 < text.size()) { out.push_back(text.substr(i, 2)); i++; }
    else out.push_back(text.substr(i, 1));
  }
  return out;
}

// Rough syllable count of one word: sung time follows syllables much more than letters
// ("strength" is one, "idea" three). Each CJK character or Hangul block is a syllable.
static int Syllables(const std::wstring& word) {
  static const wchar_t* vowels = L"aeiouyàáâãäåæèéêëìíîïòóôõöøùúûüýÿāăąēĕėęěīĭįōŏőœūŭůűų"
                                 L"аеёиоуыэюяєіїαεηιουωάέήίόύώ";
  int syl = 0, letters = 0;
  bool prevVowel = false;
  for (wchar_t c : word) {
    if ((c >= 0xAC00 && c <= 0xD7A3) || IsCjk(c)) { syl++; prevVowel = false; continue; }
    if (!iswalnum(c)) { prevVowel = false; continue; }
    letters++;
    bool v = wcschr(vowels, (wchar_t)towlower(c)) != nullptr;
    if (v && !prevVowel) syl++;
    prevVowel = v;
  }
  if (!syl && letters) syl = std::max(1, letters / 3);  // "hmm", digits, scripts without listed vowels
  return syl;
}

static double LineSyllables(const std::vector<std::wstring>& parts) {
  double n = 0;
  for (auto& p : parts) n += Syllables(p);
  return n;
}

// Share of the line's sung time per word: syllables, a little for length, and the last word,
// which singers tend to hold, gets a bit more.
static std::vector<double> WordWeights(const std::vector<std::wstring>& parts) {
  std::vector<double> w;
  for (auto& p : parts) {
    int syl = Syllables(p);
    w.push_back(syl ? syl + 0.08 * Trim(p).size() : 0.0);
  }
  for (size_t i = w.size(); i-- > 0;) {
    if (w[i] > 0) { w[i] += 0.6; break; }
  }
  return w;
}

static std::vector<Word> BuildWords(const RawLine& l, int lineEnd, double pace) {
  std::vector<Word> words;
  if (!l.tagged.empty()) {
    struct T { std::wstring text; int start; int endTag; };
    std::vector<T> tg;
    for (size_t i = 0; i < l.tagged.size(); i++) {
      const Tagged& w = l.tagged[i];
      std::wstring text = w.text;
      if (i == 0) {
        size_t a = 0;
        while (a < text.size() && iswspace(text[a])) a++;
        text = text.substr(a);
      }
      tg.push_back({text, w.hasStart ? std::max(0, w.start + l.shift) : l.time, w.hasEnd ? w.endTag + l.shift : 0});
    }
    for (size_t i = 0; i < tg.size(); i++) {
      int end = tg[i].endTag ? tg[i].endTag
                : i + 1 < tg.size() ? tg[i + 1].start
                                    : std::min(lineEnd, tg[i].start + 1200);
      if (!tg[i].text.empty()) words.push_back({tg[i].text, tg[i].start, std::max(end, tg[i].start + 60)});
    }
    return words;
  }

  // Estimate: the line is sung at the song's own pace (ms per syllable, worked out in ParseLrc),
  // capped by the gap to the next line, and split by syllables.
  std::vector<std::wstring> parts = SplitWords(l.text);
  std::vector<double> w = WordWeights(parts);
  double total = 0;
  for (double x : w) total += x;
  if (total <= 0) {  // only symbols ("♪", "..."): spread evenly
    w.assign(parts.size(), 1.0);
    total = (double)parts.size();
  }
  double gap = lineEnd - l.time;
  double cap = std::max(gap * 0.92, gap - 250);
  double sung = std::max(std::min(300.0, gap), std::min(cap, LineSyllables(parts) * pace + 150));
  double t = l.time;
  for (size_t i = 0; i < parts.size(); i++) {
    double d = sung * w[i] / total;
    words.push_back({parts[i], (int)std::llround(t), (int)std::llround(t + d)});
    t += d;
  }
  return words;
}

static void ParseEnhanced(const std::wstring& body, RawLine& raw) {
  size_t k = FindWordTag(body, 0);
  if (k == std::wstring::npos) {
    raw.text = Trim(body);
    return;
  }
  std::wstring prefix = body.substr(0, k);
  if (!Trim(prefix).empty()) raw.tagged.push_back({prefix});
  while (k != std::wstring::npos) {
    size_t i = k;
    int ms = 0;
    ReadTime(body, i, L'<', L'>', ms);
    size_t m = body.find(L'<', i);
    std::wstring text = body.substr(i, m == std::wstring::npos ? std::wstring::npos : m - i);
    if (!text.empty()) {
      Tagged t;
      t.text = text;
      t.hasStart = true;
      t.start = ms;
      raw.tagged.push_back(t);
    } else if (!raw.tagged.empty()) {
      raw.tagged.back().hasEnd = true;
      raw.tagged.back().endTag = ms;
    }
    k = m == std::wstring::npos ? m : FindWordTag(body, m);
  }
  std::wstring all;
  for (auto& t : raw.tagged) all += t.text;
  raw.text = Trim(all);
}

std::vector<Line> ParseLrc(const std::wstring& lrc, int64_t durationMs) {
  static const std::wregex offsetRe(L"^\\[offset:\\s*([+-]?\\d+)\\s*\\]", std::regex::icase);
  int offset = 0;
  std::vector<RawLine> raw;

  size_t pos = 0;
  while (pos <= lrc.size()) {
    size_t nl = lrc.find(L'\n', pos);
    std::wstring line = Trim(lrc.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos));
    pos = nl == std::wstring::npos ? lrc.size() + 1 : nl + 1;
    if (line.empty()) continue;
    std::wsmatch m;
    if (std::regex_search(line, m, offsetRe)) {
      offset = _wtoi(m[1].str().c_str());
      continue;
    }
    std::vector<int> stamps;
    size_t i = 0;
    int ms;
    while (ReadTime(line, i, L'[', L']', ms)) stamps.push_back(ms);
    if (stamps.empty()) continue;  // metadata like [ar:...]
    RawLine base;
    ParseEnhanced(line.substr(i), base);
    // Word tags are absolute times for the first stamp; repeated stamps shift them.
    for (int t : stamps) {
      RawLine r = base;
      r.time = t;
      r.shift = t - stamps[0];
      raw.push_back(std::move(r));
    }
  }

  // Positive [offset] means lyrics should appear earlier.
  for (auto& l : raw) {
    l.shift -= offset;
    l.time = std::max(0, l.time - offset);
  }
  std::stable_sort(raw.begin(), raw.end(), [](const RawLine& a, const RawLine& b) { return a.time < b.time; });

  std::vector<int> ends(raw.size());
  for (size_t i = 0; i < raw.size(); i++) {
    ends[i] = durationMs ? (int)durationMs : raw[i].time + 6000;
    for (size_t j = i + 1; j < raw.size(); j++) {
      if (raw[j].time > raw[i].time) { ends[i] = raw[j].time; break; }
    }
  }

  // The song's pace in ms per syllable. Most lines are sung through most of the gap to the next one,
  // while lines before a pause have long gaps: a low percentile of gap/syllables finds the singing pace.
  std::vector<double> rates;
  for (size_t i = 0; i < raw.size(); i++) {
    if (raw[i].text.empty() || !raw[i].tagged.empty()) continue;
    double syl = LineSyllables(SplitWords(raw[i].text));
    if (syl >= 3) rates.push_back((ends[i] - raw[i].time) / syl);
  }
  double pace = 260;
  if (rates.size() >= 4) {
    size_t k = rates.size() * 35 / 100;
    std::nth_element(rates.begin(), rates.begin() + k, rates.end());
    pace = std::clamp(rates[k] * 0.9, 120.0, 520.0);
  }

  std::vector<Line> lines;
  for (size_t i = 0; i < raw.size(); i++) {
    const RawLine& l = raw[i];
    Line out;
    out.time = l.time;
    out.end = ends[i];
    if (l.text.empty()) {
      out.interlude = true;
    } else {
      out.text = l.text;
      out.words = BuildWords(l, ends[i], pace);
    }
    lines.push_back(std::move(out));
  }

  // Merge consecutive interludes; drop trailing interludes.
  std::vector<Line> merged;
  for (auto& l : lines) {
    if (l.interlude && !merged.empty() && merged.back().interlude) merged.back().end = l.end;
    else merged.push_back(std::move(l));
  }
  while (!merged.empty() && merged.back().interlude) merged.pop_back();
  return merged;
}

Line RetimedLine(const Line& line, const std::wstring& text) {
  Line out = line;
  out.text = text;
  out.words.clear();
  std::vector<std::wstring> parts = Tokens(text);
  int start = line.words.empty() ? line.time : line.words.front().start;
  int end = line.words.empty() ? line.end : line.words.back().end;
  std::vector<double> w = WordWeights(parts);
  double total = 0;
  for (double x : w) total += x;
  if (total <= 0) {  // nothing readable: spread evenly
    w.assign(parts.size(), 1.0);
    total = (double)parts.size();
  }
  double t = start;
  for (size_t i = 0; i < parts.size(); i++) {
    double d = (end - start) * w[i] / total;
    out.words.push_back({parts[i], (int)std::llround(t), (int)std::llround(t + d)});
    t += d;
  }
  return out;
}

// ---------------- Scripts ----------------

template <class F>
static void ForEachCodePoint(const std::wstring& s, F f) {
  for (size_t i = 0; i < s.size(); i++) {
    uint32_t c = s[i];
    if (IS_HIGH_SURROGATE(s[i]) && i + 1 < s.size() && IS_LOW_SURROGATE(s[i + 1])) {
      c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00);
      i++;
    }
    f(c);
  }
}

// Letters outside the Latin script (Hangul, kana, Han, Cyrillic, Thai, ...).
static bool IsNonLatin(uint32_t c) {
  if (c < 0x370) return false;                        // Latin, IPA, combining marks
  if (c >= 0x1E00 && c <= 0x1EFF) return false;       // Latin Extended Additional
  if (c >= 0x2000 && c <= 0x2BFF) return false;       // punctuation, symbols, arrows
  if (c >= 0x2C60 && c <= 0x2C7F) return false;       // Latin Extended-C
  if (c >= 0x3000 && c <= 0x303F) return false;       // CJK punctuation
  if (c >= 0xA720 && c <= 0xA7FF) return false;       // Latin Extended-D
  if (c >= 0xAB30 && c <= 0xAB6F) return false;       // Latin Extended-E
  if (c >= 0xD800 && c <= 0xF8FF) return false;       // surrogates, private use
  if (c >= 0xFE00 && c <= 0xFE6F) return false;       // variation selectors, small forms
  if (c >= 0xFF01 && c <= 0xFF65) return false;       // fullwidth Latin and punctuation
  if (c >= 0xFFE0 && c <= 0xFFFF) return false;
  if (c >= 0x1F000 && c <= 0x1FAFF) return false;     // emoji
  if (c >= 0xE0000) return false;
  return true;
}

static bool HasNonLatin(const std::wstring& s) {
  bool r = false;
  ForEachCodePoint(s, [&](uint32_t c) { r = r || IsNonLatin(c); });
  return r;
}
static bool HasHangul(const std::wstring& s) {
  return std::any_of(s.begin(), s.end(), [](wchar_t c) { return c >= 0xAC00 && c <= 0xD7A3; });
}
static bool HasKana(const std::wstring& s) {
  return std::any_of(s.begin(), s.end(), [](wchar_t c) {
    return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x31F0 && c <= 0x31FF) || (c >= 0xFF66 && c <= 0xFF9F);
  });
}

bool NeedsRomanization(const std::vector<std::wstring>& texts) {
  return std::any_of(texts.begin(), texts.end(), HasNonLatin);
}

// ---------------- Korean (Revised Romanization, offline) ----------------

static const wchar_t* INITIAL[] = {L"g", L"kk", L"n", L"d", L"tt", L"r", L"m", L"b", L"pp", L"s", L"ss", L"", L"j", L"jj", L"ch", L"k", L"t", L"p", L"h"};
static const wchar_t* VOWEL[] = {L"a", L"ae", L"ya", L"yae", L"eo", L"e", L"yeo", L"ye", L"o", L"wa", L"wae", L"oe", L"yo", L"u", L"wo", L"we", L"wi", L"yu", L"eu", L"ui", L"i"};
// Final consonant index -> how it sounds at the end of a syllable.
static const wchar_t* FINAL[] = {L"", L"k", L"k", L"k", L"n", L"n", L"n", L"t", L"l", L"k", L"m", L"l", L"l", L"l", L"p", L"l", L"m", L"p", L"p", L"t", L"t", L"ng", L"t", L"t", L"k", L"t", L"p", L"t"};
// Liaison: final index -> {final left behind, initial carried to the next syllable}; -1 = none.
static const int CARRY[28][2] = {
    {-1, -1}, {0, 0}, {0, 1}, {1, 10}, {0, 2}, {4, 12}, {0, 2}, {0, 3}, {0, 5}, {8, 0},
    {8, 6}, {8, 7}, {8, 9}, {8, 16}, {8, 17}, {0, 5}, {0, 6}, {0, 7}, {17, 9}, {0, 9},
    {0, 10}, {-1, -1}, {0, 12}, {0, 14}, {0, 15}, {0, 16}, {0, 17}, {0, 11}};

static std::wstring RomanizeHangulWord(const std::wstring& word) {
  struct Syl { int l, v, t; };
  std::vector<Syl> syl;
  for (wchar_t ch : word) {
    int c = ch - 0xAC00;
    syl.push_back({c / 588, (c % 588) / 28, c % 28});
  }
  auto aspirate = [](int l) { return l == 0 ? 15 : l == 3 ? 16 : l == 12 ? 14 : -1; };
  for (size_t i = 0; i + 1 < syl.size(); i++) {
    Syl& a = syl[i];
    Syl& b = syl[i + 1];
    if (!a.t) continue;
    bool hFinal = a.t == 6 || a.t == 15 || a.t == 27;
    if (hFinal && aspirate(b.l) >= 0) {
      b.l = aspirate(b.l);  // 좋다 -> jota
      a.t = a.t == 6 ? 4 : a.t == 15 ? 8 : 0;
    } else if (b.l == 11 && b.v == 20 && (a.t == 7 || a.t == 25 || a.t == 13)) {
      b.l = a.t == 7 ? 12 : 14;  // palatalization: 같이 -> gachi
      a.t = a.t == 13 ? 8 : 0;
    } else if (b.l == 11 && a.t != 21 && CARRY[a.t][0] >= 0) {
      int left = CARRY[a.t][0], carried = CARRY[a.t][1];  // 먹어 -> meogeo
      a.t = left;
      b.l = carried;
    }
  }
  std::wstring out;
  for (size_t i = 0; i < syl.size(); i++) {
    const Syl& s = syl[i];
    std::wstring init = INITIAL[s.l];
    std::wstring prevFinal = i > 0 ? FINAL[syl[i - 1].t] : L"";
    if (s.l == 5 && (prevFinal == L"l" || prevFinal == L"n")) init = L"l";
    else if (s.l == 5 && !prevFinal.empty()) init = L"n";
    std::wstring fin = FINAL[s.t];
    if (i + 1 < syl.size() && !fin.empty()) {
      int nl = syl[i + 1].l;
      bool nasalNext = nl == 2 || nl == 6 || (nl == 5 && fin != L"l" && fin != L"n");
      if (nasalNext) {
        if (fin == L"k") fin = L"ng";
        else if (fin == L"t") fin = L"n";
        else if (fin == L"p") fin = L"m";
      }
      if (fin == L"n" && nl == 5) fin = L"l";  // 신라 -> silla
    }
    out += init + VOWEL[s.v] + fin;
  }
  return out;
}

static std::wstring RomanizeKorean(const std::wstring& text) {
  std::wstring out;
  size_t i = 0;
  while (i < text.size()) {
    if (text[i] >= 0xAC00 && text[i] <= 0xD7A3) {
      size_t a = i;
      while (i < text.size() && text[i] >= 0xAC00 && text[i] <= 0xD7A3) i++;
      out += RomanizeHangulWord(text.substr(a, i - a));
    } else {
      out += text[i++];
    }
  }
  return out;
}

// ---------------- Google (Japanese, Chinese, others) ----------------

static const wchar_t* GOOGLE = L"translate.googleapis.com";
static const wchar_t* FORM = L"application/x-www-form-urlencoded;charset=UTF-8";
static const wchar_t SEP_MARK = 0x23CE;  // survives Google's romanizer (plain newlines get merged for Japanese)

static bool GoogleCall(const std::wstring& path, const std::wstring& text, Json& j, const char* what, std::string& err) {
  HttpResult r = Http(L"POST", GOOGLE, path, "q=" + UrlEncode(Narrow(text)), FORM);
  if (r.status == 0) { err = r.error; return false; }
  if (r.status == 429) { err = std::string("The ") + what + " service is busy. Try again in a minute."; return false; }
  if (r.status != 200) { err = std::string("The ") + what + " service failed (" + std::to_string(r.status) + ")."; return false; }
  if (!ParseJson(r.body, j)) { err = std::string("Unexpected answer from the ") + what + " service."; return false; }
  return true;
}

// Returns false on a network error; `parts` is empty when the separators got lost.
static bool GoogleRomanize(const std::vector<std::wstring>& texts, std::vector<std::wstring>& parts, std::string& err) {
  std::wstring joined;
  for (size_t i = 0; i < texts.size(); i++) {
    if (i) { joined += L'\n'; joined += SEP_MARK; joined += L'\n'; }
    joined += texts[i];
  }
  Json j;
  if (!GoogleCall(L"/translate_a/single?client=gtx&sl=auto&tl=en&dt=rm", joined, j, "romanization", err)) return false;
  std::wstring rm;
  for (const Json& seg : j[0].items)
    if (seg[3].IsStr()) rm += Widen(seg[3].s);
  parts.clear();
  size_t a = 0;
  for (;;) {
    size_t b = rm.find(SEP_MARK, a);
    parts.push_back(Trim(rm.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a)));
    if (b == std::wstring::npos) break;
    a = b + 1;
  }
  if (parts.size() != texts.size()) parts.clear();
  return true;
}

static bool RomanizeRemote(const std::vector<std::wstring>& texts, std::vector<std::wstring>& out, std::string& err) {
  out.assign(texts.size(), L"");
  size_t i = 0;
  while (i < texts.size()) {
    size_t j = i, len = 0;
    while (j < texts.size() && (j == i || len + texts[j].size() < 3000)) len += texts[j++].size() + 3;
    std::vector<std::wstring> batch(texts.begin() + i, texts.begin() + j), parts;
    if (!GoogleRomanize(batch, parts, err)) return false;
    if (parts.empty()) {
      // Separator got lost: one line per request.
      for (auto& t : batch) {
        std::vector<std::wstring> one;
        if (!GoogleRomanize({t}, one, err)) return false;
        parts.push_back(one.empty() ? L"" : one[0]);
      }
    }
    for (size_t k = 0; k < parts.size(); k++) out[i + k] = parts[k];
    i = j;
  }
  return true;
}

bool RomanizeLines(const std::vector<std::wstring>& texts, std::vector<std::wstring>& out, std::string& err) {
  out.assign(texts.size(), L"");
  std::vector<size_t> remoteIdx;
  for (size_t i = 0; i < texts.size(); i++) {
    if (!HasNonLatin(texts[i])) continue;
    if (HasHangul(texts[i]) && !HasKana(texts[i])) out[i] = RomanizeKorean(texts[i]);
    else remoteIdx.push_back(i);
  }
  if (!remoteIdx.empty()) {
    // Whole-song context, so kanji-only lines in Japanese songs are read as Japanese.
    std::vector<std::wstring> remoteTexts, remote;
    for (size_t i : remoteIdx) remoteTexts.push_back(texts[i]);
    if (!RomanizeRemote(remoteTexts, remote, err)) return false;
    for (size_t k = 0; k < remoteIdx.size(); k++) out[remoteIdx[k]] = remote[k];
  }
  return true;
}

// ---------------- Translation ----------------

static bool Gtx(const std::wstring& text, const std::string& target, std::wstring& translated, std::string& source, std::string& err) {
  Json j;
  std::wstring path = L"/translate_a/single?client=gtx&sl=auto&dt=t&tl=" + Widen(UrlEncode(target));
  if (!GoogleCall(path, text, j, "translation", err)) return false;
  translated.clear();
  for (const Json& seg : j[0].items)
    if (seg[0].IsStr()) translated += Widen(seg[0].s);
  source = j[2].IsStr() ? j[2].s : "";
  return true;
}

static std::string BaseLang(std::string l) {
  for (auto& c : l) c = (char)tolower((unsigned char)c);
  return l.substr(0, l.find('-'));
}

static std::wstring Norm(const std::wstring& s) {
  std::wstring o;
  for (wchar_t c : s)
    if (iswalnum(c)) o += (wchar_t)towlower(c);
  return o;
}

bool TranslateLines(const std::vector<std::wstring>& texts, const std::string& lang, std::vector<std::wstring>& out,
                    bool& sameLanguage, std::string& err) {
  std::vector<std::wstring> unique;
  for (auto& t : texts) {
    std::wstring s = Trim(t);
    if (!s.empty() && std::find(unique.begin(), unique.end(), s) == unique.end()) unique.push_back(s);
  }
  std::vector<std::pair<std::wstring, std::wstring>> map;
  std::string source;

  // Batches joined by newlines; the endpoint keeps line breaks.
  std::vector<std::vector<std::wstring>> batches(1);
  size_t len = 0;
  for (auto& t : unique) {
    if (!batches.back().empty() && len + t.size() > 3500) { batches.emplace_back(); len = 0; }
    batches.back().push_back(t);
    len += t.size() + 1;
  }
  for (auto& batch : batches) {
    if (batch.empty()) continue;
    std::wstring joined, tr;
    for (size_t i = 0; i < batch.size(); i++) joined += (i ? L"\n" : L"") + batch[i];
    std::string src;
    if (!Gtx(joined, lang, tr, src, err)) return false;
    if (source.empty()) source = src;
    if (!tr.empty() && tr.back() == L'\n') tr.pop_back();
    std::vector<std::wstring> parts;
    size_t a = 0;
    for (;;) {
      size_t b = tr.find(L'\n', a);
      parts.push_back(tr.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a));
      if (b == std::wstring::npos) break;
      a = b + 1;
    }
    if (parts.size() == batch.size()) {
      for (size_t i = 0; i < batch.size(); i++) map.push_back({batch[i], Trim(parts[i])});
    } else {
      // Line count drifted: translate line by line.
      for (auto& t : batch) {
        std::wstring one;
        std::string s2;
        if (!Gtx(t, lang, one, s2, err)) return false;
        map.push_back({t, Trim(one)});
      }
    }
  }
  sameLanguage = !source.empty() && BaseLang(source) == BaseLang(lang);
  out.assign(texts.size(), L"");
  for (size_t i = 0; i < texts.size(); i++) {
    std::wstring key = Trim(texts[i]);
    for (auto& kv : map) {
      if (kv.first != key) continue;
      // Hide translations identical to the original (names, mixed-language lines).
      if (!kv.second.empty() && Norm(kv.second) != Norm(texts[i])) out[i] = kv.second;
      break;
    }
  }
  return true;
}
