#include "media.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <atomic>
#include <cwctype>
#include <deque>
#include <mutex>
#include <thread>

using namespace winrt::Windows::Media::Control;

static HWND sHwnd;
static UINT sMsg;
static HANDLE sWake;
static std::mutex sMu;
static std::deque<std::string> sCmds;
static std::atomic<bool> sWantArt{false};
static std::atomic<bool> sArtRequest{false};

// WinRT DateTime counts 100 ns ticks since 1601 (like FILETIME).
static int64_t ToUnixMs(winrt::Windows::Foundation::DateTime t) {
  int64_t ticks = t.time_since_epoch().count();
  return ticks ? (ticks - 116444736000000000LL) / 10000 : 0;
}

static GlobalSystemMediaTransportControlsSession FindSpotify(const GlobalSystemMediaTransportControlsSessionManager& mgr) {
  for (const auto& s : mgr.GetSessions()) {
    std::wstring id = s.SourceAppUserModelId().c_str();
    for (auto& c : id) c = (wchar_t)towlower(c);
    if (id.find(L"spotify") != std::wstring::npos) return s;
  }
  return nullptr;
}

static std::vector<uint8_t> ReadThumbnail(const GlobalSystemMediaTransportControlsSessionMediaProperties& props) {
  std::vector<uint8_t> out;
  auto ref = props.Thumbnail();
  if (!ref) return out;
  auto stream = ref.OpenReadAsync().get();
  uint32_t size = (uint32_t)stream.Size();
  if (size < 100 || size > 8 * 1024 * 1024) return out;
  winrt::Windows::Storage::Streams::DataReader reader(stream);
  uint32_t n = reader.LoadAsync(size).get();
  out.resize(n);
  reader.ReadBytes(out);
  return out;
}

// Spotify's session events wake the reader at once, so a seek, pause or new track is seen right away
// instead of at the next poll. Polling stays as the fallback.
struct Watch {
  GlobalSystemMediaTransportControlsSession s{nullptr};
  std::wstring id;
  winrt::event_token tl{}, pb{}, mp{};
  void Stop() {
    if (s) {
      try {
        s.TimelinePropertiesChanged(tl);
        s.PlaybackInfoChanged(pb);
        s.MediaPropertiesChanged(mp);
      } catch (...) {
      }
    }
    s = nullptr;
    id.clear();
  }
  void Follow(const GlobalSystemMediaTransportControlsSession& n) {
    std::wstring nid = n ? std::wstring(n.SourceAppUserModelId().c_str()) : std::wstring();
    if (s && n && nid == id) return;
    Stop();
    if (!n) return;
    try {
      tl = n.TimelinePropertiesChanged([](auto&&, auto&&) { SetEvent(sWake); });
      pb = n.PlaybackInfoChanged([](auto&&, auto&&) { SetEvent(sWake); });
      mp = n.MediaPropertiesChanged([](auto&&, auto&&) { SetEvent(sWake); });
      s = n;
      id = nid;
    } catch (...) {
      Stop();
    }
  }
};

static void Run() {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  GlobalSystemMediaTransportControlsSessionManager mgr{nullptr};
  winrt::event_token sessionsTok{};
  std::atomic<bool> sessionsChanged{false};
  Watch watch;
  int64_t lastPoll = 0;
  std::wstring lastKey;
  int seenPolls = 0;
  bool artDone = false;
  for (;;) {
    // Bursts of events are read together, at most about 12 times a second.
    int64_t since = NowMs() - lastPoll;
    if (since >= 0 && since < 80) Sleep((DWORD)(80 - since));
    lastPoll = NowMs();
    auto* smp = new MediaSample();
    try {
      if (!mgr) {
        mgr = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        sessionsTok = mgr.SessionsChanged([&sessionsChanged](auto&&, auto&&) {
          sessionsChanged = true;
          SetEvent(sWake);
        });
      }
      std::deque<std::string> cmds;
      {
        std::lock_guard<std::mutex> lock(sMu);
        cmds.swap(sCmds);
      }
      auto s = FindSpotify(mgr);
      if (sessionsChanged.exchange(false)) watch.Stop();  // Spotify may have restarted: listen to the new session
      watch.Follow(s);
      for (auto& cmd : cmds) {
        if (!s) break;
        try {
          if (cmd == "toggle") s.TryTogglePlayPauseAsync().get();
          else if (cmd == "next") s.TrySkipNextAsync().get();
          else if (cmd == "previous") s.TrySkipPreviousAsync().get();
          else if (cmd.rfind("seek ", 0) == 0) s.TryChangePlaybackPositionAsync(_atoi64(cmd.c_str() + 5) * 10000).get();
        } catch (...) {
        }
      }
      if (s) {
        auto props = s.TryGetMediaPropertiesAsync().get();
        auto info = s.GetPlaybackInfo();
        auto tl = s.GetTimelineProperties();
        smp->found = true;
        smp->title = props.Title().c_str();
        smp->artist = props.Artist().c_str();
        smp->album = props.AlbumTitle().c_str();
        smp->playing = info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
        smp->positionMs = tl.Position().count() / 10000;
        smp->durationMs = tl.EndTime().count() / 10000;
        smp->lastUpdated = ToUnixMs(tl.LastUpdatedTime());

        std::wstring key = smp->title + L"|" + smp->artist + L"|" + smp->album;
        if (key != lastKey) { lastKey = key; seenPolls = 0; artDone = false; }
        seenPolls++;
        if (sArtRequest.exchange(false)) artDone = false;
        // Wait a moment after a track change so the thumbnail belongs to the new track.
        if (sWantArt && !artDone && seenPolls >= 2) {
          try { smp->art = ReadThumbnail(props); } catch (...) {}
          if (!smp->art.empty() || seenPolls > 12) artDone = true;
        }
      }
      smp->ok = true;
    } catch (const winrt::hresult_error& e) {
      smp->ok = false;
      smp->error = e.message().c_str();
      watch.Stop();
      if (mgr) try { mgr.SessionsChanged(sessionsTok); } catch (...) {}
      mgr = nullptr;
    } catch (...) {
      smp->ok = false;
      smp->error = L"Unknown error";
      watch.Stop();
      if (mgr) try { mgr.SessionsChanged(sessionsTok); } catch (...) {}
      mgr = nullptr;
    }
    smp->now = NowMs();
    bool ok = smp->ok;
    if (!PostMessageW(sHwnd, sMsg, 0, (LPARAM)smp)) delete smp;
    WaitForSingleObject(sWake, ok ? 450 : 3000);
  }
}

void MediaStart(HWND hwnd, UINT msg) {
  sHwnd = hwnd;
  sMsg = msg;
  sWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::thread(Run).detach();
}

void MediaWantArt(bool on) {
  sWantArt = on;
  if (on) {
    sArtRequest = true;
    SetEvent(sWake);
  }
}

void MediaCommand(const std::string& cmd) {
  {
    std::lock_guard<std::mutex> lock(sMu);
    sCmds.push_back(cmd);
  }
  SetEvent(sWake);
}
