#include "chrome/browser/ui/zan/zan_prompt_media.h"

#include <algorithm>
#include <span>
#include <unordered_set>
#include <utility>

#include "base/functional/bind.h"
#include "base/task/bind_post_task.h"
#include "base/time/time.h"
#include "chrome/browser/media/prefs/capture_device_ranking.h"
#include "components/capture_mode/audio_capturer.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/audio_service.h"
#include "media/base/audio_bus.h"
#include "media/base/audio_parameters.h"
#include "media/mojo/mojom/audio_stream_factory.mojom.h"
#include "mojo/public/cpp/bindings/pending_remote.h"

namespace zan {
namespace {

int64_t NowUs() {
  return base::TimeTicks::Now().since_origin().InMicroseconds();
}

bool IsMicCaptureAuthorizedForPlatform() {
#if BUILDFLAG(IS_MAC)
  return IsMacMicrophoneCaptureAuthorized();
#else
  return true;
#endif
}

}  // namespace

ZanPromptMedia::ZanPromptMedia(PrefService* prefs,
                               bool need_camera,
                               bool need_mic,
                               std::vector<std::string> eligible_camera_ids,
                               std::vector<std::string> eligible_mic_ids)
    : prefs_(prefs),
      need_camera_(need_camera),
      need_mic_(need_mic),
      eligible_camera_ids_(std::move(eligible_camera_ids)),
      eligible_mic_ids_(std::move(eligible_mic_ids)) {}

ZanPromptMedia::~ZanPromptMedia() {
  StopCapture();
}

void ZanPromptMedia::Start(base::RepeatingClosure on_state_changed) {
  on_state_changed_ = std::move(on_state_changed);
  capture_stopped_ = false;
  if (!need_camera_ && !need_mic_) return;

  auto* info = media_effects::MediaDeviceInfo::GetInstance();
  if (!info) return;
  devices_observer_.Reset();
  devices_observer_.Observe(info);
  if (need_camera_) {
    RefreshVideoDevices(info->GetVideoDeviceInfos(), /*notify=*/false);
  }
  if (need_mic_) {
    RefreshAudioDevices(info->GetAudioDeviceInfos(), /*notify=*/false);
  }
  // Single final notification after both device lists and mic capture are
  // initialized; callback may synchronously destroy `this` via S10 fallback.
  NotifyStateChanged();
}

bool ZanPromptMedia::SelectDevice(bool is_camera, std::string_view device_id) {
  if (is_camera) {
    if (!need_camera_) return false;
    std::vector<std::string_view> allowed;
    allowed.reserve(cameras_.size());
    for (const auto& c : cameras_) allowed.push_back(c.descriptor.device_id);
    if (!IsDeviceIdAllowed(device_id, allowed)) return false;
    selected_camera_id_ = std::string(device_id);
    return true;
  }

  if (!need_mic_) return false;
  std::vector<std::string_view> allowed;
  allowed.reserve(mics_.size());
  for (const auto& m : mics_) allowed.push_back(m.unique_id);
  if (!IsDeviceIdAllowed(device_id, allowed)) return false;
  if (selected_mic_id_ != device_id) {
    selected_mic_id_ = std::string(device_id);
    StartMicCaptureIfAuthorized(selected_mic_id_);
  }
  return true;
}

void ZanPromptMedia::CommitSelectedDevices() {
  if (!prefs_) return;
  if (need_camera_ && !selected_camera_id_.empty()) {
    auto it = std::find_if(cameras_.begin(), cameras_.end(),
                           [&](const media::VideoCaptureDeviceInfo& d) {
                             return d.descriptor.device_id ==
                                    selected_camera_id_;
                           });
    if (it != cameras_.end()) {
      media_prefs::UpdateVideoDevicePreferenceRanking(*prefs_, it, cameras_);
    }
  }
  if (need_mic_ && !selected_mic_id_.empty()) {
    auto it = std::find_if(mics_.begin(), mics_.end(),
                           [&](const media::AudioDeviceDescription& d) {
                             return d.unique_id == selected_mic_id_;
                           });
    if (it != mics_.end()) {
      media_prefs::UpdateAudioDevicePreferenceRanking(*prefs_, it, mics_);
    }
  }
}

void ZanPromptMedia::StopCapture() {
  capture_stopped_ = true;
  devices_observer_.Reset();
  StopAudioStream();
}

std::vector<ZanPromptDeviceEntry> ZanPromptMedia::cameras() const {
  std::vector<ZanPromptDeviceEntry> out;
  out.reserve(cameras_.size());
  for (const auto& c : cameras_) {
    out.push_back({c.descriptor.device_id, c.descriptor.GetNameAndModel()});
  }
  return out;
}

std::vector<ZanPromptDeviceEntry> ZanPromptMedia::mics() const {
  std::vector<ZanPromptDeviceEntry> out;
  out.reserve(mics_.size());
  for (const auto& m : mics_) {
    out.push_back({m.unique_id, m.device_name});
  }
  return out;
}

void ZanPromptMedia::OnAudioDevicesChanged(
    const std::optional<std::vector<media::AudioDeviceDescription>>&
        device_infos) {
  RefreshAudioDevices(device_infos, /*notify=*/true);
}

void ZanPromptMedia::OnVideoDevicesChanged(
    const std::optional<std::vector<media::VideoCaptureDeviceInfo>>&
        device_infos) {
  RefreshVideoDevices(device_infos, /*notify=*/true);
}

void ZanPromptMedia::RefreshAudioDevices(
    const std::optional<std::vector<media::AudioDeviceDescription>>&
        device_infos,
    bool notify) {
  if (!need_mic_ || capture_stopped_) return;

  mics_.clear();
  if (device_infos.has_value()) {
    auto ranked = device_infos.value();
    media::AudioDeviceDescription::LocalizeDeviceDescriptions(&ranked);
    if (prefs_) media_prefs::PreferenceRankAudioDeviceInfos(*prefs_, ranked);

    const auto real_default = media_effects::GetRealDefaultDeviceId(ranked);
    const auto real_comm = media_effects::GetRealCommunicationsDeviceId(ranked);
    std::unordered_set<std::string> eligible(eligible_mic_ids_.begin(),
                                             eligible_mic_ids_.end());
    if (real_default &&
        eligible.contains(media::AudioDeviceDescription::kDefaultDeviceId)) {
      eligible.insert(*real_default);
    }
    if (real_comm &&
        eligible.contains(
            media::AudioDeviceDescription::kCommunicationsDeviceId)) {
      eligible.insert(*real_comm);
    }

    for (const auto& info : ranked) {
      if (real_default &&
          media::AudioDeviceDescription::IsDefaultDevice(info.unique_id)) {
        continue;
      }
      if (real_comm && media::AudioDeviceDescription::IsCommunicationsDevice(
                           info.unique_id)) {
        continue;
      }
      if (!eligible.empty() && !eligible.contains(info.unique_id)) continue;
      mics_.push_back(info);
    }
  }

  const std::string prev_id = selected_mic_id_;
  const bool still_present =
      !selected_mic_id_.empty() &&
      std::any_of(mics_.begin(), mics_.end(),
                  [&](const media::AudioDeviceDescription& d) {
                    return d.unique_id == selected_mic_id_;
                  });
  if (!still_present) {
    selected_mic_id_ = mics_.empty() ? "" : mics_.front().unique_id;
  }

  if (selected_mic_id_.empty()) {
    StopAudioStream();
  } else if (selected_mic_id_ != prev_id || !audio_capturer_) {
    StartMicCaptureIfAuthorized(selected_mic_id_);
  }

  if (notify) NotifyStateChanged();
}

void ZanPromptMedia::RefreshVideoDevices(
    const std::optional<std::vector<media::VideoCaptureDeviceInfo>>&
        device_infos,
    bool notify) {
  if (!need_camera_ || capture_stopped_) return;

  cameras_.clear();
  if (device_infos.has_value()) {
    auto ranked = device_infos.value();
    if (prefs_) media_prefs::PreferenceRankVideoDeviceInfos(*prefs_, ranked);
    std::unordered_set<std::string> eligible(eligible_camera_ids_.begin(),
                                             eligible_camera_ids_.end());
    for (const auto& info : ranked) {
      if (!eligible.empty() && !eligible.contains(info.descriptor.device_id)) {
        continue;
      }
      cameras_.push_back(info);
    }
  }

  const bool still_present =
      !selected_camera_id_.empty() &&
      std::any_of(cameras_.begin(), cameras_.end(),
                  [&](const media::VideoCaptureDeviceInfo& d) {
                    return d.descriptor.device_id == selected_camera_id_;
                  });
  if (!still_present) {
    selected_camera_id_ =
        cameras_.empty() ? "" : cameras_.front().descriptor.device_id;
  }

  if (notify) NotifyStateChanged();
}

void ZanPromptMedia::NotifyStateChanged() {
  if (!on_state_changed_) return;
  base::RepeatingClosure cb = on_state_changed_;
  cb.Run();
}

void ZanPromptMedia::StartMicCaptureIfAuthorized(const std::string& device_id) {
  StopAudioStream();
  if (capture_stopped_ || device_id.empty()) return;
  if (!IsMicCaptureAuthorizedForPlatform()) return;

  auto* info = media_effects::MediaDeviceInfo::GetInstance();
  if (!info) return;
  info->GetAudioInputStreamParameters(
      device_id, base::BindOnce(&ZanPromptMedia::OnAudioInputParams,
                                capture_weak_factory_.GetWeakPtr(), device_id));
}

void ZanPromptMedia::StopAudioStream() {
  capture_weak_factory_.InvalidateWeakPtrs();
  if (audio_capturer_) {
    audio_capturer_->Stop();
    audio_capturer_.reset();
  }
  mic_level_tracker_.Reset();
  mic_state_tracker_.Reset();
  mic_level_ = 0.0f;
}

void ZanPromptMedia::OnAudioInputParams(
    const std::string& device_id,
    const std::optional<media::AudioParameters>& params) {
  if (capture_stopped_ || device_id != selected_mic_id_ ||
      !params.has_value() || !IsMicCaptureAuthorizedForPlatform()) {
    return;
  }
  const int sample_rate = params->sample_rate();
  if (sample_rate <= 0) return;

  const int frames_per_buffer = (std::max)(1, sample_rate / 20);
  const media::AudioParameters capture_params(
      media::AudioParameters::AUDIO_PCM_LOW_LATENCY,
      media::ChannelLayoutConfig::Mono(), sample_rate, frames_per_buffer);

  mojo::PendingRemote<media::mojom::AudioStreamFactory> stream_factory;
  content::GetAudioService().BindStreamFactory(
      stream_factory.InitWithNewPipeAndPassReceiver());

  audio_capturer_ = std::make_unique<capture_mode::AudioCapturer>(
      device_id, std::move(stream_factory), capture_params,
      base::BindPostTaskToCurrentDefault(
          base::BindRepeating(&ZanPromptMedia::OnAudioCaptured,
                              capture_weak_factory_.GetWeakPtr())));
  audio_capturer_->Start();
}

void ZanPromptMedia::OnAudioCaptured(std::unique_ptr<media::AudioBus> audio_bus,
                                     base::TimeTicks /*capture_time*/) {
  if (capture_stopped_ || !audio_bus || audio_bus->channels() <= 0 ||
      audio_bus->frames() <= 0) {
    return;
  }
  float peak = 0.0f;
  for (int ch = 0; ch < audio_bus->channels(); ++ch) {
    const auto channel = audio_bus->channel(ch);
    const float ch_peak = ComputeAudioSamplesAbsPeak(
        std::span<const float>(channel.data(), channel.size()));
    if (ch_peak > peak) peak = ch_peak;
  }
  const int64_t now_us = NowUs();
  const bool state_changed = mic_state_tracker_.OnFrame(peak, now_us);
  mic_level_tracker_.SmoothAndClamp(peak);
  float next_level = mic_level_;
  const bool level_changed =
      mic_level_tracker_.ShouldEmit(now_us, &next_level);
  if (level_changed) {
    mic_level_ = next_level;
  }
  if (state_changed || level_changed) {
    NotifyStateChanged();
  }
}

}  // namespace zan
