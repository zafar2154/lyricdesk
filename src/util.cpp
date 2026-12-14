#include "util.h"
#include <winhttp.h>
#include <cstdlib>
#include <cstring>
#include <cwctype>

std::wstring Widen(const std::string& s) {
  if (s.empty()) return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  std::wstring w(n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
  return w;
}

std::string Narrow(const std::wstring& w) {
  if (w.empty()) return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
  return s;
}

std::string UrlEncode(const std::string& in) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  out.reserve(in.size() * 3);
  for (unsigned char c : in) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

std::wstring Trim(const std::wstring& s) {
  size_t a = 0, b = s.size();
  while (a < b && iswspace(s[a])) a++;
  while (b > a && iswspace(s[b - 1])) b--;
  return s.substr(a, b - a);
}

int64_t NowMs() {
  FILETIME ft;
  GetSystemTimePreciseAsFileTime(&ft);
  int64_t t = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
  return (t - 116444736000000000LL) / 10000;
}

// ---------------- JSON ----------------

static const Json kNull;

const Json& Json::operator[](const char* key) const {
  if (type != Obj) return kNull;
  for (size_t i = 0; i < keys.size(); i++)
    if (keys[i] == key) return items[i];
  return kNull;
}

const Json& Json::operator[](size_t i) const {
  if (type != Arr || i >= items.size()) return kNull;
  return items[i];
}

namespace {
struct Parser {
  const char* p;
  const char* e;

  void Ws() {
    while (p < e && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
  }

  bool Hex4(unsigned& v) {
    if (e - p < 4) return false;
    v = 0;
    for (int i = 0; i < 4; i++) {
      char c = *p++;
      v <<= 4;
      if (c >= '0' && c <= '9') v |= c - '0';
      else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
      else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
      else return false;
    }
    return true;
  }

  static void PutUtf8(std::string& o, unsigned cp) {
    if (cp < 0x80) o += (char)cp;
    else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 63)); }
    else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
    else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 63)); o += (char)(0x80 | ((cp >> 6) & 63)); o += (char)(0x80 | (cp & 63)); }
  }

  bool Str(std::string& out) {
    if (p >= e || *p != '"') return false;
    p++;
    while (p < e) {
      char c = *p++;
      if (c == '"') return true;
      if (c != '\\') { out += c; continue; }
      if (p >= e) return false;
      char x = *p++;
      switch (x) {
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'u': {
          unsigned cp;
          if (!Hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            p += 2;
            unsigned lo;
            if (!Hex4(lo)) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          PutUtf8(out, cp);
          break;
        }
        default: out += x; break;
      }
    }
    return false;
  }

  bool Lit(const char* word) {
    size_t n = strlen(word);
    if ((size_t)(e - p) < n || strncmp(p, word, n) != 0) return false;
    p += n;
    return true;
  }

  bool Val(Json& j, int depth) {
    if (depth > 64) return false;
    Ws();
    if (p >= e) return false;
    char c = *p;
    if (c == '{') {
      p++;
      j.type = Json::Obj;
      Ws();
      if (p < e && *p == '}') { p++; return true; }
      for (;;) {
        Ws();
        std::string k;
        if (!Str(k)) return false;
        Ws();
        if (p >= e || *p != ':') return false;
        p++;
        j.keys.push_back(std::move(k));
        j.items.emplace_back();
        if (!Val(j.items.back(), depth + 1)) return false;
        Ws();
        if (p < e && *p == ',') { p++; continue; }
        if (p < e && *p == '}') { p++; return true; }
        return false;
      }
    }
    if (c == '[') {
      p++;
      j.type = Json::Arr;
      Ws();
      if (p < e && *p == ']') { p++; return true; }
      for (;;) {
        j.items.emplace_back();
        if (!Val(j.items.back(), depth + 1)) return false;
        Ws();
        if (p < e && *p == ',') { p++; continue; }
        if (p < e && *p == ']') { p++; return true; }
        return false;
      }
    }
    if (c == '"') { j.type = Json::Str; return Str(j.s); }
    if (Lit("true")) { j.type = Json::Bool; j.b = true; return true; }
    if (Lit("false")) { j.type = Json::Bool; j.b = false; return true; }
    if (Lit("null")) { j.type = Json::Null; return true; }
    if (c == '-' || (c >= '0' && c <= '9')) {
      char buf[64];
      size_t n = 0;
      while (p < e && n < sizeof(buf) - 1 && (strchr("+-.eE", *p) || (*p >= '0' && *p <= '9'))) buf[n++] = *p++;
      buf[n] = 0;
      j.type = Json::Num;
      j.n = strtod(buf, nullptr);
      return true;
    }
    return false;
  }
};
}  // namespace

bool ParseJson(const std::string& text, Json& out) {
  out = Json();
  Parser ps{text.data(), text.data() + text.size()};
  return ps.Val(out, 0);
}

// ---------------- HTTP ----------------

static HttpResult HttpOnce(const wchar_t* method, const wchar_t* host, const std::wstring& path,
                           const std::string& body, const wchar_t* contentType, DWORD timeoutMs) {
  HttpResult r;
  HINTERNET ses = WinHttpOpen(L"LyricDesk/0.2 (native desktop lyrics overlay)", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!ses) { r.error = "Network unavailable."; return r; }
  WinHttpSetTimeouts(ses, (int)timeoutMs, (int)timeoutMs, (int)timeoutMs, (int)timeoutMs);
  HINTERNET con = WinHttpConnect(ses, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
  HINTERNET req = con ? WinHttpOpenRequest(con, method, path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                      : nullptr;
  bool ok = false;
  if (req) {
    std::wstring headers;
    if (contentType) headers = std::wstring(L"Content-Type: ") + contentType + L"\r\n";
    ok = WinHttpSendRequest(req, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
                            headers.empty() ? 0 : (DWORD)-1L, (LPVOID)(body.empty() ? nullptr : body.data()),
                            (DWORD)body.size(), (DWORD)body.size(), 0) &&
         WinHttpReceiveResponse(req, nullptr);
  }
  if (ok) {
    DWORD status = 0, len = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &len, WINHTTP_NO_HEADER_INDEX);
    r.status = (int)status;
    for (;;) {
      DWORD avail = 0;
      if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
      size_t old = r.body.size();
      r.body.resize(old + avail);
      DWORD read = 0;
      if (!WinHttpReadData(req, r.body.data() + old, avail, &read)) { r.body.resize(old); break; }
      r.body.resize(old + read);
      if (r.body.size() > 8 * 1024 * 1024) break;
    }
  } else {
    DWORD err = GetLastError();
    r.error = err == ERROR_WINHTTP_TIMEOUT ? "The request timed out." : "Network error (" + std::to_string(err) + ").";
  }
  if (req) WinHttpCloseHandle(req);
  if (con) WinHttpCloseHandle(con);
  WinHttpCloseHandle(ses);
  return r;
}

HttpResult Http(const wchar_t* method, const wchar_t* host, const std::wstring& path, const std::string& body,
                const wchar_t* contentType, DWORD timeoutMs) {
  HttpResult r = HttpOnce(method, host, path, body, contentType, timeoutMs);
  if (r.status == 0 && r.error != "The request timed out.") {
    // Flaky Wi-Fi or a dropped connection: one retry.
    Sleep(1500);
    r = HttpOnce(method, host, path, body, contentType, timeoutMs);
  }
  return r;
}
