#pragma once

#include <aribtlv/types.hpp>
#include <tlvdemux/playback_damage.hpp>

#include <cstdint>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace tlvdemux {

using aribtlv::AccessUnit;
using aribtlv::Codec;
using aribtlv::TrackKind;

struct MseTrackInit {
    std::string type;
    std::string mime;
    std::vector<std::uint8_t> data;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t sample_rate = 0;
    std::uint32_t channels = 0;
};

struct MseMediaSegment {
    std::string type;
    std::vector<std::uint8_t> data;
    std::int64_t start_time_us = 0;
    std::int64_t end_time_us = 0;
};

struct MseAudioSplice {
    std::int64_t presentation_time_us = 0;
    // Complete SourceBuffer.timestampOffset, never a relative adjustment.
    std::int64_t timestamp_offset_us = 0;
};

struct MseVideoSplice {
    std::int64_t presentation_time_us = 0;
    // Complete SourceBuffer.timestampOffset, never a relative adjustment.
    std::int64_t timestamp_offset_us = 0;
};

struct MseLayerSwitch {
    std::uint64_t video_track_id = 0;
    std::uint64_t audio_track_id = 0;
    std::int64_t video_presentation_time_us = 0;
    std::int64_t audio_presentation_time_us = 0;
};

enum class MseLayerSwitchReason {
    Manual,
    HealthDegradation,
    SourceDamage,
};

struct MseLayerSwitchStarted {
    std::uint64_t video_track_id = 0;
    std::uint64_t audio_track_id = 0;
    std::uint64_t previous_video_track_id = 0;
    std::uint64_t previous_audio_track_id = 0;
    std::int64_t earliest_presentation_time_us = 0;
    MseLayerSwitchReason reason = MseLayerSwitchReason::Manual;
};

struct MseAutomaticLayerPair {
    std::uint64_t preferred_video_track_id = 0;
    std::uint64_t preferred_audio_track_id = 0;
    std::uint64_t fallback_video_track_id = 0;
    std::uint64_t fallback_audio_track_id = 0;
};

struct MseAutomaticLayerSwitchAccepted {
    std::uint64_t video_track_id = 0;
    std::uint64_t audio_track_id = 0;
    std::int64_t earliest_presentation_time_us = 0;
};

enum class MseLayerSwitchCancelReason {
    EndOfInput,
    Reset,
    Reposition,
    SelectionChanged,
};

struct MseLayerSwitchCancelled {
    std::uint64_t video_track_id = 0;
    std::uint64_t audio_track_id = 0;
    std::uint64_t previous_video_track_id = 0;
    std::uint64_t previous_audio_track_id = 0;
    MseLayerSwitchCancelReason reason = MseLayerSwitchCancelReason::EndOfInput;
};

struct MseVideoStart {
    int nal_type = -1;
    bool signalled_random_access = false;
};

enum class MseVideoRecoveryPhase {
    ObservationStarted,
    CandidateRejected,
    StableRapCommitted,
};

struct MseVideoRecoveryEvent {
    std::uint64_t video_track_id = 0;
    std::int64_t presentation_time_us = 0;
    MseVideoRecoveryPhase phase = MseVideoRecoveryPhase::ObservationStarted;
};

enum class MseAvRecoveryState {
    Starting,
    Av,
    Switching,
    HeldAudio,
    Stalled,
    Restoring,
};

struct MseAvRecoveryEvidence {
    MseAvRecoveryState state = MseAvRecoveryState::Starting;
    MseAvRecoveryState from_state = MseAvRecoveryState::Starting;
    std::uint64_t episode_id = 0;
    std::uint64_t video_track_id = 0;
    std::uint64_t audio_track_id = 0;
    std::int64_t source_rap_time_us = 0;
    std::int64_t common_av_boundary_us = 0;
    std::uint64_t restart_offset = 0;
    std::int64_t timestamp_anchor_us = 0;
    std::uint64_t generation = 0;
};

enum class MseRecordedSeekLandingMode {
    Exact,
    HeldFrame,
};

struct MseRecordedSeekLandingEvidence {
    MseRecordedSeekLandingMode landing_mode = MseRecordedSeekLandingMode::Exact;
    std::optional<std::int64_t> held_frame_time_us;
    std::optional<std::int64_t> recovery_time_us;
};

struct MseVideoColor {
    std::uint16_t primaries = 0;
    std::uint16_t transfer = 0;
    std::uint16_t matrix = 0;
    bool full_range = false;
    bool operator==(const MseVideoColor&) const = default;
};

struct MseHdrStaticMetadata {
    std::array<std::uint16_t, 3> display_primaries_x{};
    std::array<std::uint16_t, 3> display_primaries_y{};
    std::uint16_t white_point_x = 0;
    std::uint16_t white_point_y = 0;
    std::uint32_t max_display_mastering_luminance = 0;
    std::uint32_t min_display_mastering_luminance = 0;
    std::uint16_t max_content_light_level = 0;
    std::uint16_t max_pic_average_light_level = 0;
    bool has_mastering_display = false;
    bool has_content_light = false;
    bool operator==(const MseHdrStaticMetadata&) const = default;
};

// Programme-level ARIB/B60 hints kept separate from the coded HEVC colour.
struct MseVideoSignalling {
    std::optional<std::uint8_t> hdr_wcg_idc;
    std::optional<std::uint8_t> video_transfer_characteristics;
    bool operator==(const MseVideoSignalling&) const = default;
};

// Current HEVC presentation state at a parameter-set/RAP boundary.
struct MseVideoProperties {
    std::uint64_t track_id = 0;
    std::int64_t presentation_time_us = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string codec;
    std::optional<MseVideoColor> source_color;
    std::optional<MseVideoColor> output_color;
    std::optional<MseHdrStaticMetadata> hdr_static_metadata;
    std::optional<MseVideoSignalling> source_signalling;
    bool source_signalling_mismatch = false;
    bool sdr_in_hlg = false;
    bool hlg_sdr_prototype = false;
};

enum class MseOutputMode {
    SeparateTracks,
    Multiplexed,
};

struct MseOptions {
    // Zero preserves all audio configurations. A non-zero value prevents the
    // remuxer from emitting an init segment for AAC layouts above this limit.
    std::uint32_t max_audio_channels = 0;
    // Multiplexed emits one fragmented MP4 stream containing one video and
    // one audio track. SeparateTracks preserves the browser/MSE callbacks.
    MseOutputMode output_mode = MseOutputMode::SeparateTracks;
};

class MseSink {
public:
    virtual ~MseSink() = default;
    virtual void onMseInit(MseTrackInit&&) = 0;
    virtual void onMseSegment(MseMediaSegment&&) = 0;
    virtual void onMseAudioSplice(const MseAudioSplice&) {}
    virtual void onMseVideoSplice(const MseVideoSplice&) {}
    virtual void onMseLayerSwitchStarted(const MseLayerSwitchStarted&) {}
    virtual void onMseLayerSwitch(const MseLayerSwitch&) {}
    virtual void onMseLayerSwitchCancelled(const MseLayerSwitchCancelled&) {}
    virtual void onMseVideoStart(const MseVideoStart&) {}
    virtual void onMseVideoRecovery(const MseVideoRecoveryEvent&) {}
    virtual void onMseAvRecovery(const MseAvRecoveryEvidence&) {}
    virtual void onMseVideoProperties(const MseVideoProperties&) {}
    virtual void onPlaybackDamage(const PlaybackDamage&) {}
};

class MseRemuxer {
public:
    explicit MseRemuxer(MseSink& sink, MseOptions options = {});
    ~MseRemuxer();
    MseRemuxer(const MseRemuxer&) = delete;
    MseRemuxer& operator=(const MseRemuxer&) = delete;

    std::optional<MseLayerSwitchCancelled> selectTrack(
        TrackKind kind, std::optional<std::uint64_t> track_id);
    std::optional<std::int64_t> switchAudioTrack(
        std::uint64_t track_id, std::int64_t earliest_presentation_time_us);
    bool switchLayer(std::uint64_t video_track_id, std::uint64_t audio_track_id,
                     std::int64_t earliest_presentation_time_us);
    bool switchLayerAtPlaybackEntry(std::uint64_t video_track_id,
                                    std::uint64_t audio_track_id,
                                    std::int64_t playback_entry_time_us);
    void configureAutomaticLayerSwitch(MseAutomaticLayerPair pair);
    void suspendAutomaticLayerSwitch(MseAutomaticLayerPair pair);
    void clearAutomaticLayerSwitch();
    /** Set the recording-to-MSE timeline offset shared by startup and seeks. */
    void setTimestampOffset(std::int64_t timestamp_offset_us);
    /** Arm or clear the one-shot source target for recorded-seek concealment. */
    void setRecordedPlayback(bool recorded);
    void setRecordedSeekConcealmentTarget(
        std::optional<std::int64_t> presentation_time_us);
    MseRecordedSeekLandingEvidence recordedSeekLandingEvidence() const;
    void beginMseRecordedSeek();
    /** Atomically replace both SourceBuffer timelines at the one formal landing. */
    void prepareMseRecordedSeekLanding(std::int64_t source_boundary_us);
    void finishMseRecordedSeek(std::int64_t playback_position_us);
    void cancelMseRecordedSeek();
    /** Report the real media playhead used to authorize rainfall recovery. */
    void setPlaybackPosition(std::int64_t presentation_time_us);
    /** Fence structured recovery evidence to the owning playback generation. */
    void setRecoveryGeneration(std::uint64_t generation);
    // Reinterpret an explicitly identified HLG video track as UHD SDR.
    void setSdrInHlg(std::uint64_t video_track_id, bool enabled);
    // Experimental 1/13/9 carrier for a controlled GPU HLG-to-SDR transform.
    void setHlgSdrPrototype(std::uint64_t video_track_id, bool enabled);
    void setVideoSignalling(std::uint64_t video_track_id,
                            MseVideoSignalling signalling);
    void setOutputEnabled(bool enabled);
    // Returns only switches already accepted and started by this remuxer.
    std::optional<MseAutomaticLayerSwitchAccepted> push(const AccessUnit& unit);
    std::optional<MseAutomaticLayerSwitchAccepted> observeDamage(
        const aribtlv::DamageSpan& damage);
    void flush();
    /** Seal the selected AAC prefix while completing a bounded Recorded seek. */
    void flushRecordedSeekAudio();
    std::optional<MseLayerSwitchCancelled> endOfStream();
    std::optional<MseLayerSwitchCancelled> reset();
    std::optional<MseLayerSwitchCancelled> reposition();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tlvdemux
