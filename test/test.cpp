// Quick checks for the lyrics pipeline (network + parsing). Not part of the app.
#include "../src/lyrics.h"
#include <cstdio>
static void Out(const std::wstring& s) { std::string u = Narrow(s); fwrite(u.data(), 1, u.size(), stdout); fputc('\n', stdout); }
int main() {
  SetConsoleOutputCP(CP_UTF8);
  auto lines = ParseLrc(L"[offset:+100]\n[00:01.00]Hello <00:01.50>world\n[00:05.00][00:20.00]Two stamps\n[00:09.00]\n[00:12.00]\u7231\u4F60", 30000);
  for (auto& l : lines) { printf("%6d-%6d %s words=%zu: ", l.time, l.end, l.interlude ? "(interlude)" : "", l.words.size()); Out(l.text); }
  std::vector<std::wstring> ko = {L"\uC0AC\uB791\uD574\uC694", L"\uAC19\uC774 \uAC00\uC694", L"\uC88B\uB2E4"}, out;  // 사랑해요 / 같이 가요 / 좋다
  std::string err;
  printf("needs=%d\n", NeedsRomanization(ko));
  RomanizeLines(ko, out, err); for (auto& o : out) Out(L"  ko: " + o);
  std::vector<std::wstring> ja = {L"\u541B\u306E\u540D\u306F", L"Hello", L"\u5915\u713C\u3051"};  // 君の名は / Hello / 夕焼け
  printf("ja ok=%d ", RomanizeLines(ja, out, err)); puts(err.c_str()); for (auto& o : out) Out(L"  ja: " + o);
  bool same = false;
  std::vector<std::wstring> en = {L"I love you", L"", L"See you tomorrow"};
  printf("tr ok=%d same=%d ", TranslateLines(en, "id", out, same, err), same); puts(err.c_str()); for (auto& o : out) Out(L"  id: " + o);
  TrackInfo t{L"Jiwa Yang Bersedih", L"Ghea Indrawari", L"", 0};
  auto r = FetchLyrics(t);
  printf("lrclib status=%d lines=%zu err=%s\n", (int)r.status, r.lines.size(), r.error.c_str());
  for (size_t i = 0; i < r.lines.size() && i < 3; i++) Out(L"  " + r.lines[i].text);
}
