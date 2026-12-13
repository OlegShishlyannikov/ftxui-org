#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "ftxui-org/org_view.hpp"

namespace ftxui_org {

struct MediaDimensions {
  int width_px = 0;
  int height_px = 0;
  int cols = 0;
  int rows = 0;
};

bool IsSupportedMediaPath(std::string_view file_target);
std::string FormatMediaTimestamp(double seconds);

MediaDimensions ComputeFitDimensions(int src_w,
                                     int src_h,
                                     int cell_w,
                                     int cell_h,
                                     int max_cols,
                                     int max_rows,
                                     int attr_width_px = 0,
                                     bool allow_upscale = false);

class MediaManager {
 public:
  MediaManager(std::filesystem::path base_dir,
               std::function<void()> on_frame_ready);
  ~MediaManager();

  MediaManager(const MediaManager&) = delete;
  MediaManager& operator=(const MediaManager&) = delete;

  void SetBaseDir(std::filesystem::path base_dir);
  void SetEnabled(bool enabled);
  void SetPausedAll(bool paused);
  void SetAllowUpscale(bool allow_upscale);
  void SetCellSizeOverride(int cell_w, int cell_h);

  // Must be called on the UI thread before rendering. Returns true if any entry
  // changed cell geometry (meaning OrgViewModel::InvalidateLayout() is needed).
  bool PumpPendingFrames();

  ResolvedMedia Resolve(const LinkSpan& link, int max_cols, int max_rows);
  void OnVisibleChanged(const std::unordered_set<std::string>& visible_keys);
  void TogglePlay(const LinkSpan& link);
  void ToggleMute(const LinkSpan& link);
  void Seek(const LinkSpan& link, double delta_seconds);
  void Shutdown();

  MediaHooks MakeHooks();

 private:
  struct Entry;

  std::filesystem::path ResolvePath(std::string_view file_target) const;
  std::pair<int, int> CurrentCellSize() const;
  void StartWorker(const std::shared_ptr<Entry>& entry);
  void RunWorker(const std::shared_ptr<Entry>& entry);
  void StopEntry(const std::shared_ptr<Entry>& entry);
  void EvictIfNeeded();
  void RefreshActivePlayback();
  void NotifyFrameReady();

  std::filesystem::path base_dir_;
  std::mutex cb_mu_;
  std::function<void()> on_frame_ready_;
  std::atomic<bool> shutting_down_{false};
  bool enabled_ = true;
  bool paused_all_ = false;
  bool allow_upscale_ = false;
  int override_cell_w_ = 0;
  int override_cell_h_ = 0;

  std::list<std::string> lru_;
  std::unordered_map<std::string,
                     std::pair<std::shared_ptr<Entry>, std::list<std::string>::iterator>>
      entries_;
  std::unordered_set<std::string> visible_keys_;
};

}  // namespace ftxui_org
