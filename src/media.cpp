#include "ftxui-org/media.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/pixfmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_log.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "ftxui-kitty/dom/graphics.hpp"

namespace ftxui_org {

namespace {

constexpr size_t kMaxCachedEntries = 24;
constexpr size_t kMaxActiveVideos = 4;
constexpr int kMaxKittyCells = 330;  // Safe bound below kRowColumnDiacritics (331).
constexpr double kMinFrameDelaySec = 1.0 / 30.0;
constexpr double kMaxFrameDelaySec = 1.0;
constexpr double kDefaultFrameDelaySec = 1.0 / 24.0;
constexpr int kAudioSampleRate = 48000;
constexpr int kAudioChannels = 2;
constexpr int kAudioFrameBytes = kAudioChannels * static_cast<int>(sizeof(float));
constexpr int kAudioBytesPerSec = kAudioSampleRate * kAudioFrameBytes;
constexpr int kMaxAudioQueuedBytes = kAudioBytesPerSec * 2;

std::once_flag g_av_log_once;
std::once_flag g_sdl_audio_once;
bool g_sdl_audio_ok = false;

void SilenceFfmpegLogs() {
  std::call_once(g_av_log_once, [] { av_log_set_level(AV_LOG_QUIET); });
}

bool EnsureSdlAudioInitialized() {
  std::call_once(g_sdl_audio_once, [] {
    SDL_SetLogPriorities(SDL_LOG_PRIORITY_INVALID);
    g_sdl_audio_ok = SDL_InitSubSystem(SDL_INIT_AUDIO);
  });
  return g_sdl_audio_ok;
}

std::string ToLowerAscii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char c : sv) {
    out.push_back(
        static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

std::string StripFilePrefix(std::string_view target) {
  if (target.starts_with("file:")) {
    target.remove_prefix(5);
  }
  if (const size_t sep = target.rfind("::"); sep != std::string_view::npos) {
    target = target.substr(0, sep);
  }
  return std::string(target);
}

AVPixelFormat NormalizePixelFormat(AVPixelFormat fmt, int* full_range) {
  switch (fmt) {
    case AV_PIX_FMT_YUVJ420P:
      *full_range = 1;
      return AV_PIX_FMT_YUV420P;
    case AV_PIX_FMT_YUVJ422P:
      *full_range = 1;
      return AV_PIX_FMT_YUV422P;
    case AV_PIX_FMT_YUVJ444P:
      *full_range = 1;
      return AV_PIX_FMT_YUV444P;
    case AV_PIX_FMT_YUVJ440P:
      *full_range = 1;
      return AV_PIX_FMT_YUV440P;
    default:
      return fmt;
  }
}

struct FfmpegDecoder {
  AVFormatContext* fmt = nullptr;
  AVCodecContext* codec = nullptr;
  SwsContext* sws = nullptr;
  AVCodecContext* audio_codec = nullptr;
  SwrContext* swr = nullptr;
  AVFrame* audio_frame = nullptr;
  SDL_AudioStream* audio_stream = nullptr;
  AVPacket* pkt = nullptr;
  int stream_idx = -1;
  int audio_stream_idx = -1;
  bool has_audio = false;
  AVRational time_base{1, 1000};
  AVRational audio_time_base{1, 48000};
  double duration_sec = 0.0;
  double default_delay_sec = kDefaultFrameDelaySec;
  double audio_written_pts_sec = 0.0;
  bool audio_clock_valid = false;
  int sws_src_w = 0;
  int sws_src_h = 0;
  AVPixelFormat sws_src_fmt = AV_PIX_FMT_NONE;
  int sws_dst_w = 0;
  int sws_dst_h = 0;
  int swr_src_rate = 0;
  int swr_src_channels = 0;
  AVSampleFormat swr_src_fmt = AV_SAMPLE_FMT_NONE;
  std::vector<uint8_t> audio_buf;

  ~FfmpegDecoder() { Close(); }

  void Close() {
    if (audio_stream) {
      SDL_DestroyAudioStream(audio_stream);
      audio_stream = nullptr;
    }
    if (swr) {
      swr_free(&swr);
    }
    if (audio_frame) {
      av_frame_free(&audio_frame);
    }
    if (audio_codec) {
      avcodec_free_context(&audio_codec);
    }
    if (sws) {
      sws_freeContext(sws);
      sws = nullptr;
    }
    if (pkt) {
      av_packet_free(&pkt);
    }
    if (codec) {
      avcodec_free_context(&codec);
    }
    if (fmt) {
      avformat_close_input(&fmt);
    }
    stream_idx = -1;
    audio_stream_idx = -1;
    has_audio = false;
    audio_clock_valid = false;
  }

  bool Open(const std::filesystem::path& path) {
    SilenceFfmpegLogs();
    const std::string path_str = path.string();
    if (avformat_open_input(&fmt, path_str.c_str(), nullptr, nullptr) < 0) {
      Close();
      return false;
    }
    if (avformat_find_stream_info(fmt, nullptr) < 0) {
      Close();
      return false;
    }
    const AVCodec* dec = nullptr;
    stream_idx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &dec, 0);
    if (stream_idx < 0 || !dec) {
      Close();
      return false;
    }
    AVStream* st = fmt->streams[stream_idx];
    time_base = st->time_base;
    if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
      duration_sec = static_cast<double>(st->duration) * av_q2d(time_base);
    } else if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) {
      duration_sec = static_cast<double>(fmt->duration) /
                     static_cast<double>(AV_TIME_BASE);
    }

    AVRational rate = av_guess_frame_rate(fmt, st, nullptr);
    if (rate.num > 0 && rate.den > 0) {
      const double fps = av_q2d(rate);
      if (fps > 0.1 && std::isfinite(fps)) {
        default_delay_sec =
            std::clamp(1.0 / fps, kMinFrameDelaySec, kMaxFrameDelaySec);
      }
    }

    codec = avcodec_alloc_context3(dec);
    if (!codec) {
      Close();
      return false;
    }
    if (avcodec_parameters_to_context(codec, st->codecpar) < 0) {
      Close();
      return false;
    }
    codec->thread_count = 2;
    if (avcodec_open2(codec, dec, nullptr) < 0) {
      Close();
      return false;
    }
    pkt = av_packet_alloc();
    if (!pkt) {
      Close();
      return false;
    }

    const AVCodec* adec = nullptr;
    const int aidx =
        av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, stream_idx, &adec, 0);
    if (aidx >= 0 && adec) {
      AVCodecContext* actx = avcodec_alloc_context3(adec);
      AVFrame* aframe = av_frame_alloc();
      if (actx && aframe &&
          avcodec_parameters_to_context(actx, fmt->streams[aidx]->codecpar) >= 0 &&
          avcodec_open2(actx, adec, nullptr) >= 0) {
        audio_stream_idx = aidx;
        audio_codec = actx;
        audio_frame = aframe;
        audio_time_base = fmt->streams[aidx]->time_base;
        has_audio = true;
      } else {
        if (aframe) av_frame_free(&aframe);
        if (actx) avcodec_free_context(&actx);
      }
    }
    return true;
  }

  bool ResumeAudio() {
    if (!has_audio || !EnsureSdlAudioInitialized()) {
      return false;
    }
    if (!audio_stream) {
      SDL_AudioSpec spec{};
      spec.format = SDL_AUDIO_F32;
      spec.channels = kAudioChannels;
      spec.freq = kAudioSampleRate;
      audio_stream = SDL_OpenAudioDeviceStream(
          SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
      if (!audio_stream) {
        return false;
      }
    }
    return SDL_ResumeAudioStreamDevice(audio_stream);
  }

  void PauseAndClearAudio() {
    if (audio_stream) {
      SDL_PauseAudioStreamDevice(audio_stream);
      SDL_ClearAudioStream(audio_stream);
    }
    audio_clock_valid = false;
  }

  bool AudioClockSec(double& out_sec) const {
    if (!audio_stream || !audio_clock_valid) {
      return false;
    }
    const int queued = SDL_GetAudioStreamQueued(audio_stream);
    if (queued < 0) {
      return false;
    }
    out_sec = audio_written_pts_sec -
              static_cast<double>(queued) / static_cast<double>(kAudioBytesPerSec);
    return std::isfinite(out_sec);
  }

  void DrainAudioPacket(const AVPacket* apkt) {
    if (!audio_codec || !audio_frame || !audio_stream) {
      return;
    }
    if (avcodec_send_packet(audio_codec, apkt) < 0) {
      return;
    }
    while (avcodec_receive_frame(audio_codec, audio_frame) == 0) {
      const int rate = audio_frame->sample_rate > 0 ? audio_frame->sample_rate
                                                    : audio_codec->sample_rate;
      const int channels = std::max(1, audio_frame->ch_layout.nb_channels);
      const auto src_fmt = static_cast<AVSampleFormat>(audio_frame->format);
      if (rate <= 0 || src_fmt == AV_SAMPLE_FMT_NONE ||
          audio_frame->nb_samples <= 0) {
        av_frame_unref(audio_frame);
        continue;
      }
      if (!swr || swr_src_rate != rate || swr_src_channels != channels ||
          swr_src_fmt != src_fmt) {
        if (swr) swr_free(&swr);
        AVChannelLayout out_layout{};
        av_channel_layout_default(&out_layout, kAudioChannels);
        AVChannelLayout src_layout{};
        if (audio_frame->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
          av_channel_layout_default(&src_layout, channels);
        } else {
          av_channel_layout_copy(&src_layout, &audio_frame->ch_layout);
        }
        const int rc = swr_alloc_set_opts2(
            &swr, &out_layout, AV_SAMPLE_FMT_FLT, kAudioSampleRate, &src_layout,
            src_fmt, rate, 0, nullptr);
        av_channel_layout_uninit(&out_layout);
        av_channel_layout_uninit(&src_layout);
        if (rc < 0 || !swr || swr_init(swr) < 0) {
          if (swr) swr_free(&swr);
          av_frame_unref(audio_frame);
          continue;
        }
        swr_src_rate = rate;
        swr_src_channels = channels;
        swr_src_fmt = src_fmt;
      }

      const int max_out = swr_get_out_samples(swr, audio_frame->nb_samples);
      if (max_out > 0 &&
          SDL_GetAudioStreamQueued(audio_stream) < kMaxAudioQueuedBytes) {
        audio_buf.resize(static_cast<size_t>(max_out) *
                         static_cast<size_t>(kAudioFrameBytes));
        uint8_t* dst[1] = {audio_buf.data()};
        const int converted =
            swr_convert(swr, dst, max_out,
                        const_cast<const uint8_t**>(audio_frame->extended_data),
                        audio_frame->nb_samples);
        if (converted > 0) {
          SDL_PutAudioStreamData(audio_stream, audio_buf.data(),
                                 converted * kAudioFrameBytes);
          const int64_t ts =
              (audio_frame->best_effort_timestamp != AV_NOPTS_VALUE)
                  ? audio_frame->best_effort_timestamp
                  : audio_frame->pts;
          if (ts != AV_NOPTS_VALUE) {
            audio_written_pts_sec =
                static_cast<double>(ts) * av_q2d(audio_time_base) +
                static_cast<double>(audio_frame->nb_samples) /
                    static_cast<double>(rate);
          } else {
            audio_written_pts_sec += static_cast<double>(converted) /
                                     static_cast<double>(kAudioSampleRate);
          }
          audio_clock_valid = true;
        }
      }
      av_frame_unref(audio_frame);
    }
  }

  double FramePtsSec(const AVFrame* frame, double fallback) const {
    const int64_t ts =
        (frame->best_effort_timestamp != AV_NOPTS_VALUE)
            ? frame->best_effort_timestamp
            : frame->pts;
    if (ts == AV_NOPTS_VALUE) {
      return fallback;
    }
    const double sec = static_cast<double>(ts) * av_q2d(time_base);
    return (std::isfinite(sec) && sec >= 0.0) ? sec : fallback;
  }

  double FrameDurationSec(const AVFrame* frame) const {
    if (frame->duration > 0) {
      const double d = static_cast<double>(frame->duration) * av_q2d(time_base);
      if (std::isfinite(d) && d > 0.0) {
        return std::clamp(d, kMinFrameDelaySec, kMaxFrameDelaySec);
      }
    }
    return default_delay_sec;
  }

  // Returns 1 on decoded frame, 0 on EOF, -1 on fatal error.
  int DecodeNext(AVFrame* out_frame, bool decode_audio = false) {
    for (;;) {
      const int rec = avcodec_receive_frame(codec, out_frame);
      if (rec == 0) {
        return 1;
      }
      if (rec == AVERROR_EOF) {
        return 0;
      }
      if (rec != AVERROR(EAGAIN)) {
        return -1;
      }
      for (;;) {
        const int rd = av_read_frame(fmt, pkt);
        if (rd < 0) {
          if (rd == AVERROR_EOF) {
            avcodec_send_packet(codec, nullptr);
            break;
          }
          return -1;
        }
        if (pkt->stream_index == audio_stream_idx) {
          if (decode_audio) {
            DrainAudioPacket(pkt);
          }
          av_packet_unref(pkt);
          continue;
        }
        if (pkt->stream_index != stream_idx) {
          av_packet_unref(pkt);
          continue;
        }
        const int send = avcodec_send_packet(codec, pkt);
        av_packet_unref(pkt);
        if (send < 0 && send != AVERROR(EAGAIN)) {
          return -1;
        }
        break;
      }
    }
  }

  bool SeekTo(double seconds) {
    const double clamped = std::max(0.0, seconds);
    const int64_t target_ts =
        (time_base.num > 0)
            ? static_cast<int64_t>(std::llround(clamped / av_q2d(time_base)))
            : 0;
    if (av_seek_frame(fmt, stream_idx, target_ts, AVSEEK_FLAG_BACKWARD) < 0) {
      if (av_seek_frame(fmt, -1,
                        static_cast<int64_t>(clamped * AV_TIME_BASE),
                        AVSEEK_FLAG_BACKWARD) < 0) {
        return false;
      }
    }
    avcodec_flush_buffers(codec);
    if (audio_codec) {
      avcodec_flush_buffers(audio_codec);
    }
    if (audio_stream) {
      SDL_ClearAudioStream(audio_stream);
    }
    audio_clock_valid = false;
    return true;
  }

  bool ScaleToRgba(const AVFrame* frame,
                   int dst_w,
                   int dst_h,
                   std::vector<uint8_t>& out) {
    if (!frame || frame->width <= 0 || frame->height <= 0 || dst_w <= 0 ||
        dst_h <= 0) {
      return false;
    }
    int full_range = (frame->color_range == AVCOL_RANGE_JPEG) ? 1 : 0;
    const AVPixelFormat src_fmt = NormalizePixelFormat(
        static_cast<AVPixelFormat>(frame->format), &full_range);
    if (src_fmt == AV_PIX_FMT_NONE) {
      return false;
    }
    if (!sws || sws_src_w != frame->width || sws_src_h != frame->height ||
        sws_src_fmt != src_fmt || sws_dst_w != dst_w || sws_dst_h != dst_h) {
      if (sws) sws_freeContext(sws);
      sws = sws_getContext(frame->width, frame->height, src_fmt, dst_w, dst_h,
                           AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr,
                           nullptr);
      if (!sws) {
        return false;
      }
      if (full_range) {
        const int* coeffs = sws_getCoefficients(SWS_CS_DEFAULT);
        sws_setColorspaceDetails(sws, coeffs, 1, coeffs, 1, 0, 1 << 16,
                                 1 << 16);
      }
      sws_src_w = frame->width;
      sws_src_h = frame->height;
      sws_src_fmt = src_fmt;
      sws_dst_w = dst_w;
      sws_dst_h = dst_h;
    }
    out.resize(static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4);
    uint8_t* dst_data[4] = {out.data(), nullptr, nullptr, nullptr};
    int dst_linesize[4] = {dst_w * 4, 0, 0, 0};
    const int scaled_h = sws_scale(sws, frame->data, frame->linesize, 0,
                                   frame->height, dst_data, dst_linesize);
    return scaled_h > 0;
  }
};

}  // namespace

struct MediaManager::Entry {
  std::string key;
  std::string target;
  std::filesystem::path path;
  std::filesystem::file_time_type mtime{};
  bool has_mtime = false;
  int attr_width_px = 0;
  bool allow_upscale = false;

  // Owned exclusively by the UI thread.
  std::shared_ptr<ftxui::KittyImage> image;
  int cols = 0;
  int rows = 0;
  int last_max_cols = 0;
  int last_max_rows = 0;
  int last_cell_w = 0;
  int last_cell_h = 0;
  bool is_animated = false;
  bool has_audio = false;
  bool muted = true;
  bool missing = false;
  bool paused = false;
  double pts_sec = 0.0;
  double duration_sec = 0.0;

  // Synchronized between UI thread and worker thread.
  std::mutex mu;
  std::condition_variable cv;
  int desired_max_cols = 0;
  int desired_max_rows = 0;
  int cell_w = 10;
  int cell_h = 20;
  bool resize_needed = false;
  bool active_playback = false;
  bool audio_enabled = false;
  bool stop = false;
  bool worker_done = false;
  std::optional<double> pending_seek_delta;

  // Staging update swapped into `image` on the UI thread.
  bool has_update = false;
  bool st_missing = false;
  bool st_is_animated = false;
  bool st_has_audio = false;
  bool st_has_pixels = false;
  int st_w = 0;
  int st_h = 0;
  int st_cols = 0;
  int st_rows = 0;
  double st_pts = 0.0;
  double st_duration = 0.0;
  std::vector<uint8_t> st_rgba;

  std::thread worker;
};

bool IsSupportedMediaPath(std::string_view file_target) {
  const std::string raw = StripFilePrefix(file_target);
  const std::filesystem::path p(raw);
  const std::string ext = ToLowerAscii(p.extension().string());
  static const std::unordered_set<std::string_view> kExts = {
      ".png", ".jpg", ".jpeg", ".webp", ".avif", ".bmp", ".tif", ".tiff",
      ".gif", ".mp4", ".webm", ".mkv",  ".mov",  ".m4v", ".avi",
  };
  return kExts.contains(ext);
}

std::string FormatMediaTimestamp(double seconds) {
  if (!std::isfinite(seconds) || seconds < 0.0) {
    seconds = 0.0;
  }
  const int total = static_cast<int>(std::floor(seconds + 0.0001));
  const int hrs = total / 3600;
  const int mins = (total % 3600) / 60;
  const int secs = total % 60;
  char buf[32];
  if (hrs > 0) {
    std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", hrs, mins, secs);
  } else {
    std::snprintf(buf, sizeof(buf), "%d:%02d", mins, secs);
  }
  return buf;
}

MediaDimensions ComputeFitDimensions(int src_w,
                                     int src_h,
                                     int cell_w,
                                     int cell_h,
                                     int max_cols,
                                     int max_rows,
                                     int attr_width_px,
                                     bool allow_upscale) {
  if (src_w <= 0 || src_h <= 0) {
    return {};
  }
  const int cw = cell_w > 0 ? cell_w : 10;
  const int ch = cell_h > 0 ? cell_h : 20;
  const int mc = std::clamp(max_cols, 1, kMaxKittyCells);
  const int mr = std::clamp(max_rows, 1, kMaxKittyCells);
  const int max_w_px = std::max(2, mc * cw);
  const int max_h_px = std::max(2, mr * ch);

  double scale = 1.0;
  if (attr_width_px > 0) {
    const int desired_w = std::clamp(attr_width_px, 2, max_w_px);
    scale = static_cast<double>(desired_w) / static_cast<double>(src_w);
    scale = std::min(scale, static_cast<double>(max_h_px) /
                                static_cast<double>(src_h));
  } else {
    scale = std::min(
        static_cast<double>(max_w_px) / static_cast<double>(src_w),
        static_cast<double>(max_h_px) / static_cast<double>(src_h));
    if (!allow_upscale) {
      scale = std::min(1.0, scale);
    }
  }

  int w = std::clamp(static_cast<int>(std::lround(src_w * scale)), 2, max_w_px);
  int h = std::clamp(static_cast<int>(std::lround(src_h * scale)), 2, max_h_px);
  if (w > 2) w &= ~1;
  if (h > 2) h &= ~1;

  const int cols = std::clamp((w + cw - 1) / cw, 1, kMaxKittyCells);
  const int rows = std::clamp((h + ch - 1) / ch, 1, kMaxKittyCells);
  return {w, h, cols, rows};
}

MediaManager::MediaManager(std::filesystem::path base_dir,
                           std::function<void()> on_frame_ready)
    : base_dir_(std::move(base_dir)),
      on_frame_ready_(std::move(on_frame_ready)) {}

MediaManager::~MediaManager() {
  Shutdown();
}

void MediaManager::Shutdown() {
  shutting_down_.store(true, std::memory_order_release);
  {
    const std::lock_guard<std::mutex> lock(cb_mu_);
    on_frame_ready_ = nullptr;
  }
  std::vector<std::shared_ptr<Entry>> to_stop;
  to_stop.reserve(entries_.size());
  for (auto& [k, pair] : entries_) {
    (void)k;
    to_stop.push_back(std::move(pair.first));
  }
  entries_.clear();
  lru_.clear();
  visible_keys_.clear();

  for (const auto& entry : to_stop) {
    const std::lock_guard<std::mutex> lock(entry->mu);
    entry->stop = true;
    entry->cv.notify_all();
  }
  for (const auto& entry : to_stop) {
    if (entry->worker.joinable()) {
      entry->worker.join();
    }
  }
}

void MediaManager::SetBaseDir(std::filesystem::path base_dir) {
  base_dir_ = std::move(base_dir);
}

void MediaManager::SetEnabled(bool enabled) {
  if (enabled_ == enabled) {
    return;
  }
  enabled_ = enabled;
  RefreshActivePlayback();
}

void MediaManager::SetPausedAll(bool paused) {
  if (paused_all_ == paused) {
    return;
  }
  paused_all_ = paused;
  RefreshActivePlayback();
}

void MediaManager::SetAllowUpscale(bool allow_upscale) {
  allow_upscale_ = allow_upscale;
}

void MediaManager::SetCellSizeOverride(int cell_w, int cell_h) {
  override_cell_w_ = cell_w;
  override_cell_h_ = cell_h;
}

std::pair<int, int> MediaManager::CurrentCellSize() const {
  if (override_cell_w_ > 0 && override_cell_h_ > 0) {
    return {override_cell_w_, override_cell_h_};
  }
  const ftxui::Dimensions cell = ftxui::KittyCellPixelSize();
  return {cell.dimx > 0 ? cell.dimx : 10, cell.dimy > 0 ? cell.dimy : 20};
}

std::filesystem::path MediaManager::ResolvePath(
    std::string_view file_target) const {
  std::string raw = StripFilePrefix(file_target);
  if (raw == "~" || raw.starts_with("~/")) {
    if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
      raw = std::string(home) + raw.substr(1);
    }
  }
  std::filesystem::path p(raw);
  if (p.is_relative() && !base_dir_.empty()) {
    p = base_dir_ / p;
  }
  return p.lexically_normal();
}

void MediaManager::NotifyFrameReady() {
  if (shutting_down_.load(std::memory_order_acquire)) {
    return;
  }
  std::function<void()> cb;
  {
    const std::lock_guard<std::mutex> lock(cb_mu_);
    cb = on_frame_ready_;
  }
  if (cb) {
    cb();
  }
}

void MediaManager::StopEntry(const std::shared_ptr<Entry>& entry) {
  {
    const std::lock_guard<std::mutex> lock(entry->mu);
    entry->stop = true;
    entry->cv.notify_all();
  }
  if (entry->worker.joinable()) {
    entry->worker.join();
  }
}

void MediaManager::EvictIfNeeded() {
  while (entries_.size() > kMaxCachedEntries && !lru_.empty()) {
    auto victim_it = std::prev(lru_.end());
    // Prefer evicting an entry that is not currently visible in the viewport.
    for (auto it = lru_.rbegin(); it != lru_.rend(); ++it) {
      if (!visible_keys_.contains(*it)) {
        victim_it = std::next(it).base();
        break;
      }
    }
    const std::string key = *victim_it;
    lru_.erase(victim_it);
    auto map_it = entries_.find(key);
    if (map_it != entries_.end()) {
      auto entry = std::move(map_it->second.first);
      entries_.erase(map_it);
      StopEntry(entry);
    }
  }
}

void MediaManager::StartWorker(const std::shared_ptr<Entry>& entry) {
  if (entry->worker.joinable()) {
    entry->worker.join();
  }
  {
    const std::lock_guard<std::mutex> lock(entry->mu);
    entry->stop = false;
    entry->worker_done = false;
  }
  entry->worker = std::thread([this, entry] { RunWorker(entry); });
}

void MediaManager::RunWorker(const std::shared_ptr<Entry>& entry) {
  auto publish = [&](bool missing, bool is_animated, bool has_audio,
                     const MediaDimensions* dim, std::vector<uint8_t>* rgba,
                     double pts, double duration) {
    {
      const std::lock_guard<std::mutex> lock(entry->mu);
      entry->has_update = true;
      entry->st_missing = missing;
      entry->st_is_animated = is_animated;
      entry->st_has_audio = has_audio;
      entry->st_pts = pts;
      entry->st_duration = duration;
      if (dim && rgba) {
        entry->st_has_pixels = true;
        entry->st_w = dim->width_px;
        entry->st_h = dim->height_px;
        entry->st_cols = dim->cols;
        entry->st_rows = dim->rows;
        entry->st_rgba.swap(*rgba);
      }
    }
    NotifyFrameReady();
  };

  auto mark_done = [&]() {
    const std::lock_guard<std::mutex> lock(entry->mu);
    entry->worker_done = true;
  };

  FfmpegDecoder dec;
  if (!dec.Open(entry->path)) {
    publish(/*missing=*/true, false, false, nullptr, nullptr, 0.0, 0.0);
    mark_done();
    return;
  }

  AVFrame* current = av_frame_alloc();
  AVFrame* queued = av_frame_alloc();
  if (!current || !queued) {
    if (current) av_frame_free(&current);
    if (queued) av_frame_free(&queued);
    publish(/*missing=*/true, false, false, nullptr, nullptr, 0.0, 0.0);
    mark_done();
    return;
  }

  auto read_fit_params = [&]() {
    const std::lock_guard<std::mutex> lock(entry->mu);
    entry->resize_needed = false;
    return std::tuple<int, int, int, int>{
        entry->desired_max_cols, entry->desired_max_rows, entry->cell_w,
        entry->cell_h};
  };

  if (dec.DecodeNext(current) != 1) {
    av_frame_free(&current);
    av_frame_free(&queued);
    publish(/*missing=*/true, false, false, nullptr, nullptr, 0.0, 0.0);
    mark_done();
    return;
  }

  double cur_pts = dec.FramePtsSec(current, 0.0);
  double cur_delay = dec.FrameDurationSec(current);
  std::vector<uint8_t> rgba;
  {
    const auto [mc, mr, cw, ch] = read_fit_params();
    const MediaDimensions dim = ComputeFitDimensions(
        current->width, current->height, cw, ch, mc, mr, entry->attr_width_px,
        entry->allow_upscale);
    if (dec.ScaleToRgba(current, dim.width_px, dim.height_px, rgba)) {
      publish(false, false, dec.has_audio, &dim, &rgba, cur_pts,
              dec.duration_sec);
    } else {
      av_frame_free(&current);
      av_frame_free(&queued);
      publish(true, false, false, nullptr, nullptr, 0.0, 0.0);
      mark_done();
      return;
    }
  }

  bool has_queued = (dec.DecodeNext(queued) == 1);
  if (!has_queued) {
    // Static image: free codec/file descriptors and exit the thread right away.
    av_frame_free(&current);
    av_frame_free(&queued);
    mark_done();
    return;
  }

  double queued_pts = dec.FramePtsSec(queued, cur_pts + cur_delay);
  if (queued_pts > cur_pts) {
    cur_delay = std::clamp(queued_pts - cur_pts, kMinFrameDelaySec,
                           kMaxFrameDelaySec);
  }
  publish(false, /*is_animated=*/true, dec.has_audio, nullptr, nullptr, cur_pts,
          dec.duration_sec);

  using Clock = std::chrono::steady_clock;
  auto next_deadline =
      Clock::now() + std::chrono::duration_cast<Clock::duration>(
                         std::chrono::duration<double>(cur_delay));
  bool audio_active = false;
  bool audio_failed = false;
  bool last_audio_enabled = false;

  for (;;) {
    bool do_resize = false;
    bool do_play = false;
    bool want_audio = false;
    std::optional<double> seek_delta;
    {
      std::unique_lock<std::mutex> lock(entry->mu);
      if (!entry->stop && !entry->resize_needed &&
          !entry->pending_seek_delta.has_value() && !entry->active_playback) {
        lock.unlock();
        if (audio_active) {
          dec.PauseAndClearAudio();
          audio_active = false;
        }
        lock.lock();
        entry->cv.wait(lock, [&] {
          return entry->stop || entry->resize_needed ||
                 entry->pending_seek_delta.has_value() ||
                 entry->active_playback;
        });
        next_deadline = Clock::now();
      }
      if (entry->stop) {
        break;
      }
      if (!entry->audio_enabled) {
        audio_failed = false;
      } else if (!last_audio_enabled) {
        // Retry audio device on an explicit unmute transition.
        audio_failed = false;
      }
      last_audio_enabled = entry->audio_enabled;
      want_audio = entry->active_playback && entry->audio_enabled &&
                   dec.has_audio && !audio_failed;
      if (entry->pending_seek_delta.has_value()) {
        seek_delta = entry->pending_seek_delta;
        entry->pending_seek_delta.reset();
      } else if (entry->resize_needed) {
        do_resize = true;
      } else if (want_audio != audio_active) {
        // Handle mute/unmute transitions immediately below.
      } else if (entry->active_playback) {
        if (Clock::now() < next_deadline) {
          entry->cv.wait_until(lock, next_deadline, [&] {
            return entry->stop || entry->resize_needed ||
                   entry->pending_seek_delta.has_value() ||
                   !entry->active_playback ||
                   (entry->audio_enabled && dec.has_audio && !audio_failed) !=
                       audio_active;
          });
          continue;
        }
        do_play = true;
      }
    }

    if (!want_audio && audio_active) {
      dec.PauseAndClearAudio();
      audio_active = false;
    } else if (want_audio && !audio_active) {
      if (dec.ResumeAudio()) {
        audio_active = true;
        if (!seek_delta.has_value()) {
          // Align interleaved audio packets straight to the visible frame.
          seek_delta = 0.0;
        }
      } else {
        // Prevent 100% CPU busy-spin when no audio device is available.
        audio_failed = true;
      }
    }

    if (seek_delta.has_value()) {
      double target = cur_pts + *seek_delta;
      if (dec.duration_sec > 0.0) {
        target = std::clamp(target, 0.0, std::max(0.0, dec.duration_sec - 0.05));
      } else {
        target = std::max(0.0, target);
      }
      has_queued = false;
      av_frame_unref(queued);
      if (dec.SeekTo(target)) {
        av_frame_unref(current);
        if (dec.DecodeNext(current, /*decode_audio=*/audio_active) == 1) {
          cur_pts = dec.FramePtsSec(current, target);
          cur_delay = dec.FrameDurationSec(current);
          const auto [mc, mr, cw, ch] = read_fit_params();
          const MediaDimensions dim = ComputeFitDimensions(
              current->width, current->height, cw, ch, mc, mr,
              entry->attr_width_px, entry->allow_upscale);
          if (dec.ScaleToRgba(current, dim.width_px, dim.height_px, rgba)) {
            publish(false, true, dec.has_audio, &dim, &rgba, cur_pts,
                    dec.duration_sec);
          }
          next_deadline =
              Clock::now() + std::chrono::duration_cast<Clock::duration>(
                                 std::chrono::duration<double>(cur_delay));
        }
      }
      continue;
    }

    if (do_resize) {
      const auto [mc, mr, cw, ch] = read_fit_params();
      const MediaDimensions dim = ComputeFitDimensions(
          current->width, current->height, cw, ch, mc, mr, entry->attr_width_px,
          entry->allow_upscale);
      if (dec.ScaleToRgba(current, dim.width_px, dim.height_px, rgba)) {
        publish(false, true, dec.has_audio, &dim, &rgba, cur_pts,
                dec.duration_sec);
      }
      continue;
    }

    if (do_play) {
      bool got_frame = false;
      bool looped = false;
      if (has_queued) {
        std::swap(current, queued);
        av_frame_unref(queued);
        has_queued = false;
        got_frame = true;
      } else {
        av_frame_unref(current);
        const int r = dec.DecodeNext(current, /*decode_audio=*/audio_active);
        if (r == 1) {
          got_frame = true;
        } else if (r == 0) {
          if (dec.SeekTo(0.0) &&
              dec.DecodeNext(current, /*decode_audio=*/audio_active) == 1) {
            got_frame = true;
            looped = true;
          }
        }
      }
      if (!got_frame) {
        dec.PauseAndClearAudio();
        audio_active = false;
        std::unique_lock<std::mutex> lock(entry->mu);
        entry->active_playback = false;
        continue;
      }
      const double prev_pts = cur_pts;
      cur_pts = dec.FramePtsSec(current, looped ? 0.0 : prev_pts + cur_delay);
      if (!looped && cur_pts > prev_pts) {
        cur_delay = std::clamp(cur_pts - prev_pts, kMinFrameDelaySec,
                               kMaxFrameDelaySec);
      } else {
        cur_delay = dec.FrameDurationSec(current);
      }
      double paced_delay = cur_delay;
      double audio_clock = 0.0;
      if (audio_active && !looped && dec.AudioClockSec(audio_clock)) {
        const double diff = cur_pts - audio_clock;
        if (std::abs(diff) < 0.75) {
          paced_delay =
              std::clamp(cur_delay + diff * 0.5, 0.005, kMaxFrameDelaySec);
        }
      }
      const auto [mc, mr, cw, ch] = read_fit_params();
      const MediaDimensions dim = ComputeFitDimensions(
          current->width, current->height, cw, ch, mc, mr, entry->attr_width_px,
          entry->allow_upscale);
      if (dec.ScaleToRgba(current, dim.width_px, dim.height_px, rgba)) {
        publish(false, true, dec.has_audio, &dim, &rgba, cur_pts,
                dec.duration_sec);
      }
      next_deadline =
          Clock::now() + std::chrono::duration_cast<Clock::duration>(
                             std::chrono::duration<double>(paced_delay));
    }
  }

  av_frame_free(&current);
  av_frame_free(&queued);
  mark_done();
}

bool MediaManager::PumpPendingFrames() {
  bool layout_changed = false;
  bool animated_discovered = false;
  for (auto& [key, pair] : entries_) {
    (void)key;
    auto& entry = pair.first;
    bool has_update = false;
    bool st_missing = false;
    bool st_is_animated = false;
    bool st_has_audio = false;
    bool st_has_pixels = false;
    int st_w = 0;
    int st_h = 0;
    int st_cols = 0;
    int st_rows = 0;
    double st_pts = 0.0;
    double st_duration = 0.0;
    std::vector<uint8_t> pixels;
    {
      const std::lock_guard<std::mutex> lock(entry->mu);
      if (!entry->has_update) {
        continue;
      }
      has_update = true;
      entry->has_update = false;
      st_missing = entry->st_missing;
      st_is_animated = entry->st_is_animated;
      st_has_audio = entry->st_has_audio;
      st_has_pixels = entry->st_has_pixels;
      entry->st_has_pixels = false;
      st_w = entry->st_w;
      st_h = entry->st_h;
      st_cols = entry->st_cols;
      st_rows = entry->st_rows;
      st_pts = entry->st_pts;
      st_duration = entry->st_duration;
      if (st_has_pixels) {
        pixels.swap(entry->st_rgba);
      }
    }
    if (!has_update) {
      continue;
    }
    if (entry->missing != st_missing) {
      entry->missing = st_missing;
      layout_changed = true;
    }
    if (!entry->is_animated && st_is_animated) {
      entry->is_animated = true;
      animated_discovered = true;
      layout_changed = true;
    }
    entry->has_audio = st_has_audio;
    entry->pts_sec = st_pts;
    entry->duration_sec = st_duration;
    if (st_has_pixels) {
      if (!entry->image) {
        entry->image = ftxui::MakeKittyRGBA(st_w, st_h, std::move(pixels));
      } else {
        entry->image->width_px = st_w;
        entry->image->height_px = st_h;
        entry->image->format = ftxui::KittyFormat::RGBA;
        entry->image->bytes.swap(pixels);
        ++entry->image->revision;
      }
      if (entry->cols != st_cols || entry->rows != st_rows) {
        entry->cols = st_cols;
        entry->rows = st_rows;
        layout_changed = true;
      }
    }
  }
  if (animated_discovered) {
    RefreshActivePlayback();
  }
  return layout_changed;
}

ResolvedMedia MediaManager::Resolve(const LinkSpan& link,
                                    int max_cols,
                                    int max_rows) {
  if (!enabled_ || shutting_down_.load(std::memory_order_acquire)) {
    return {};
  }
  const auto [cw, ch] = CurrentCellSize();
  const int mc = std::clamp(max_cols, 1, kMaxKittyCells);
  const int mr = std::clamp(max_rows, 1, kMaxKittyCells);
  const std::filesystem::path resolved_path = ResolvePath(link.target);

  std::error_code ec;
  const bool exists = std::filesystem::is_regular_file(resolved_path, ec);
  std::filesystem::file_time_type mtime{};
  if (exists) {
    mtime = std::filesystem::last_write_time(resolved_path, ec);
  }

  const std::string cache_key =
      link.target + "\x1f" + std::to_string(link.attr_width_px) + "\x1f" +
      std::to_string(mc) + "x" + std::to_string(mr) +
      (allow_upscale_ ? "u" : "n");

  auto it = entries_.find(cache_key);
  if (it != entries_.end()) {
    auto& entry = it->second.first;
    lru_.splice(lru_.begin(), lru_, it->second.second);
    const bool stale = (entry->path != resolved_path) ||
                       (entry->has_mtime != exists) ||
                       (exists && entry->mtime != mtime);
    if (stale) {
      auto old = std::move(entry);
      lru_.erase(it->second.second);
      entries_.erase(it);
      StopEntry(old);
      it = entries_.end();
    }
  }

  if (it == entries_.end()) {
    auto entry = std::make_shared<Entry>();
    entry->key = cache_key;
    entry->target = link.target;
    entry->path = resolved_path;
    entry->mtime = mtime;
    entry->has_mtime = exists;
    entry->attr_width_px = link.attr_width_px;
    entry->allow_upscale = allow_upscale_;
    entry->last_max_cols = mc;
    entry->last_max_rows = mr;
    entry->last_cell_w = cw;
    entry->last_cell_h = ch;
    entry->desired_max_cols = mc;
    entry->desired_max_rows = mr;
    entry->cell_w = cw;
    entry->cell_h = ch;
    entry->missing = !exists;

    lru_.push_front(cache_key);
    auto [inserted, _] =
        entries_.emplace(cache_key, std::make_pair(entry, lru_.begin()));
    it = inserted;
    if (exists) {
      StartWorker(entry);
    }
    EvictIfNeeded();
  } else {
    auto& entry = it->second.first;
    if (!entry->missing &&
        (entry->last_cell_w != cw || entry->last_cell_h != ch)) {
      entry->last_cell_w = cw;
      entry->last_cell_h = ch;
      bool restart_static = false;
      {
        const std::lock_guard<std::mutex> lock(entry->mu);
        entry->cell_w = cw;
        entry->cell_h = ch;
        entry->resize_needed = true;
        restart_static = entry->worker_done;
        entry->cv.notify_all();
      }
      if (restart_static) {
        StartWorker(entry);
      }
    }
  }

  const auto& entry = it->second.first;
  ResolvedMedia out;
  out.image = entry->image;
  out.cols = entry->cols;
  out.rows = entry->rows;
  out.is_animated = entry->is_animated;
  out.has_audio = entry->has_audio;
  out.muted = entry->muted;
  out.paused = entry->paused;
  out.missing = entry->missing;
  if (entry->is_animated) {
    std::string ts = FormatMediaTimestamp(entry->pts_sec);
    if (entry->duration_sec > 0.0) {
      ts += "/" + FormatMediaTimestamp(entry->duration_sec);
    }
    if (entry->paused) {
      ts = "paused " + ts;
    }
    if (entry->has_audio && entry->muted) {
      ts += " muted";
    }
    out.status_suffix = std::move(ts);
  } else if (entry->missing) {
    out.status_suffix = "missing";
  }
  return out;
}

void MediaManager::RefreshActivePlayback() {
  size_t active_count = 0;
  for (const auto& key : lru_) {
    auto it = entries_.find(key);
    if (it == entries_.end()) continue;
    auto& entry = it->second.first;
    const bool want = enabled_ && !paused_all_ && entry->is_animated &&
                      visible_keys_.contains(entry->target) && !entry->paused &&
                      active_count < kMaxActiveVideos;
    if (want) {
      ++active_count;
    }
    const bool want_audio = want && entry->has_audio && !entry->muted;
    const std::lock_guard<std::mutex> lock(entry->mu);
    if (entry->active_playback != want || entry->audio_enabled != want_audio) {
      entry->active_playback = want;
      entry->audio_enabled = want_audio;
      entry->cv.notify_all();
    }
  }
}

void MediaManager::OnVisibleChanged(
    const std::unordered_set<std::string>& visible_keys) {
  visible_keys_ = visible_keys;
  RefreshActivePlayback();
}

void MediaManager::TogglePlay(const LinkSpan& link) {
  bool toggled = false;
  for (auto& [k, pair] : entries_) {
    (void)k;
    auto& entry = pair.first;
    if (entry->target != link.target || !entry->is_animated) continue;
    entry->paused = !entry->paused;
    toggled = true;
  }
  if (toggled) {
    RefreshActivePlayback();
  }
}

void MediaManager::ToggleMute(const LinkSpan& link) {
  bool found = false;
  bool next_muted = true;
  for (auto& [k, pair] : entries_) {
    (void)k;
    auto& entry = pair.first;
    if (entry->target == link.target && entry->has_audio) {
      next_muted = !entry->muted;
      found = true;
      break;
    }
  }
  if (!found) return;
  if (!next_muted) {
    for (auto& [k, pair] : entries_) {
      (void)k;
      pair.first->muted = true;
    }
  }
  for (auto& [k, pair] : entries_) {
    (void)k;
    if (pair.first->target == link.target && pair.first->has_audio) {
      pair.first->muted = next_muted;
    }
  }
  RefreshActivePlayback();
}

void MediaManager::Seek(const LinkSpan& link, double delta_seconds) {
  for (auto& [k, pair] : entries_) {
    (void)k;
    auto& entry = pair.first;
    if (entry->target != link.target || !entry->is_animated) continue;
    const std::lock_guard<std::mutex> lock(entry->mu);
    entry->pending_seek_delta =
        entry->pending_seek_delta.value_or(0.0) + delta_seconds;
    entry->cv.notify_all();
  }
}

MediaHooks MediaManager::MakeHooks() {
  MediaHooks hooks;
  hooks.is_media_link = [](const LinkSpan& link) {
    return IsSupportedMediaPath(link.target);
  };
  hooks.resolve = [this](const LinkSpan& link, int max_cols, int max_rows) {
    return Resolve(link, max_cols, max_rows);
  };
  hooks.on_visible_changed =
      [this](const std::unordered_set<std::string>& visible) {
        OnVisibleChanged(visible);
      };
  hooks.on_toggle_play = [this](const LinkSpan& link) { TogglePlay(link); };
  hooks.on_toggle_mute = [this](const LinkSpan& link) { ToggleMute(link); };
  hooks.on_seek = [this](const LinkSpan& link, double delta_seconds) {
    Seek(link, delta_seconds);
  };
  return hooks;
}

}  // namespace ftxui_org
