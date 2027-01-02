#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PROMPT_MEDIA_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PROMPT_MEDIA_H_

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_permission_prompt_policy.h"
#include "components/media_effects/media_device_info.h"
#include "media/audio/audio_device_description.h"
#include "media/capture/video/video_capture_device_info.h"

class PrefService;

namespace capture_mode {
class AudioCapturer;
}

namespace media {
class AudioBus;
class AudioParameters;
}

namespace zan {

#if BUILDFLAG(IS_MAC)
// Read-only macOS TCC microphone authorization query (never triggers a prompt).
bool IsMacMicrophoneCaptureAuthorized();
#endif

struct ZanPromptDeviceEntry {
  std::string id;
  std::string label;
};

// Manages media device enumeration, hotplug updates, Chromium preference
// ranking write-back, and throttled (<= 20 Hz) microphone level capture for
// ZanPromptWidget.
class ZanPromptMedia final : public media_effects::MediaDeviceInfo::Observer {
 public:
  ZanPromptMedia(PrefService* prefs,
                 bool need_camera,
                 bool need_mic,
                 std::vector<std::string> eligible_camera_ids,
                 std::vector<std::string> eligible_mic_ids);
  ZanPromptMedia(const ZanPromptMedia&) = delete;
  ZanPromptMedia& operator=(const ZanPromptMedia&) = delete;
  ~ZanPromptMedia() override;

  // Starts observing MediaDeviceInfo and enumerating current devices.
  void Start(base::RepeatingClosure on_state_changed);

  // Validates `device_id` against the current enumerated list; switches active
  // device (and restarts mic level capture if microphone changed).
  bool SelectDevice(bool is_camera, std::string_view device_id);

  // Writes currently selected camera/mic back to Chromium's preference ranking
  // so the webpage's getUserMedia receives the chosen device.
  void CommitSelectedDevices();

  // Strictly stops audio capture, cancels pending async callbacks, and detaches
  // device observation. Safe to call multiple times.
  void StopCapture();

  std::vector<ZanPromptDeviceEntry> cameras() const;
  std::vector<ZanPromptDeviceEntry> mics() const;
  const std::string& selected_camera_id() const { return selected_camera_id_; }
  const std::string& selected_mic_id() const { return selected_mic_id_; }
  size_t camera_count() const { return cameras_.size(); }
  size_t mic_count() const { return mics_.size(); }
  float mic_level() const { return mic_level_; }
  MicMeterState mic_state() const { return mic_state_tracker_.state(); }

 private:
  // media_effects::MediaDeviceInfo::Observer:
  void OnAudioDevicesChanged(
      const std::optional<std::vector<media::AudioDeviceDescription>>&
          device_infos) override;
  void OnVideoDevicesChanged(
      const std::optional<std::vector<media::VideoCaptureDeviceInfo>>&
          device_infos) override;

  void RefreshAudioDevices(
      const std::optional<std::vector<media::AudioDeviceDescription>>&
          device_infos,
      bool notify);
  void RefreshVideoDevices(
      const std::optional<std::vector<media::VideoCaptureDeviceInfo>>&
          device_infos,
      bool notify);
  void NotifyStateChanged();
  void StartMicCaptureIfAuthorized(const std::string& device_id);
  void StopAudioStream();
  void OnAudioInputParams(const std::string& device_id,
                          const std::optional<media::AudioParameters>& params);
  void OnAudioCaptured(std::unique_ptr<media::AudioBus> audio_bus,
                       base::TimeTicks capture_time);

  raw_ptr<PrefService> prefs_ = nullptr;
  const bool need_camera_ = false;
  const bool need_mic_ = false;
  std::vector<std::string> eligible_camera_ids_;
  std::vector<std::string> eligible_mic_ids_;
  base::RepeatingClosure on_state_changed_;

  std::vector<media::VideoCaptureDeviceInfo> cameras_;
  std::vector<media::AudioDeviceDescription> mics_;
  std::string selected_camera_id_;
  std::string selected_mic_id_;

  bool capture_stopped_ = false;
  float mic_level_ = 0.0f;
  PermissionMicLevelTracker mic_level_tracker_;
  PermissionMicStateTracker mic_state_tracker_;
  std::unique_ptr<capture_mode::AudioCapturer> audio_capturer_;

  base::ScopedObservation<media_effects::MediaDeviceInfo,
                          media_effects::MediaDeviceInfo::Observer>
      devices_observer_{this};
  base::WeakPtrFactory<ZanPromptMedia> capture_weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PROMPT_MEDIA_H_
