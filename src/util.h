// Small helpers: UTF-8/UTF-16 conversion, a tiny JSON reader, HTTPS via WinHTTP.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

std::wstring Widen(const std::string& s);
std::string Narrow(const std::wstring& s);
std::string UrlEncode(const std::string& utf8);
std::wstring Trim(const std::wstring& s);
int64_t NowMs(); // Unix time in milliseconds

struct Json {
  enum Type { Null, Bool, Num, Str, Arr, Obj };
  Type type = Null;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<Json> items;        // array items, or object values
  std::vector<std::string> keys;  // object keys (parallel to items)

  const Json& operator[](const char* key) const;
  const Json& operator[](size_t i) const;
  const Json& operator[](int i) const { return (*this)[(size_t)(i < 0 ? SIZE_MAX : i)]; }  // j[0] is not a null key
  size_t size() const { return type == Arr ? items.size() : 0; }
  bool IsStr() const { return type == Str; }
  bool IsNum() const { return type == Num; }
  bool True() const { return type == Bool && b; }
  bool NonEmptyStr() const { return type == Str && !s.empty(); }
};
bool ParseJson(const std::string& text, Json& out);

struct HttpResult {
  int status = 0;     // 0 = network error
  std::string body;
  std::string error;
};
// method "GET"/"POST"; path includes the query string. One automatic retry after a network error.
HttpResult Http(const wchar_t* method, const wchar_t* host, const std::wstring& path,
                const std::string& body = std::string(), const wchar_t* contentType = nullptr,
                DWORD timeoutMs = 15000);
