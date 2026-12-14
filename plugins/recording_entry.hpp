#pragma once

#include <aribtlv/demuxer.hpp>
#include <tlvdemux/mse_remuxer.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <stdexcept>

namespace tlvdemux::plugins {

struct RecordingEntry {
    std::uint32_t context_id;
    std::uint16_t video_packet_id;
    std::uint16_t audio_packet_id;
};

// Resolve the initial A/V pair using the same evidence-driven startup policy
// as the recorded MSE player. The chosen pair is then fixed for this input.
class RecordingEntrySelector final : public aribtlv::Sink, public MseSink {
public:
    RecordingEntrySelector() : demuxer_(*this), remuxer_(*this) {}

    void push(const std::uint8_t *data, std::size_t size) { demuxer_.push(data, size); }
    void finish() { demuxer_.flush(); remuxer_.flush(); }
    bool ready() const { return ready_; }

    RecordingEntry entry() const {
        const auto &video = tracks_.at(*video_);
        const auto &audio = tracks_.at(*audio_);
        return {video.context_id, video.packet_id, audio.packet_id};
    }

    void onService(const aribtlv::ServiceInfo &) override {}
    void onError(const aribtlv::Error &error) override {
        if (!error.recoverable) throw std::runtime_error(error.message);
    }
    void onTrack(const aribtlv::TrackInfo &track) override {
        tracks_[track.track_id] = track;
        if (track.kind == aribtlv::TrackKind::Video && !video_) {
            video_ = track.track_id;
            remuxer_.selectTrack(track.kind, video_);
        }
        if (video_ && !audio_) {
            for (const auto &[id, candidate] : tracks_) {
                if (candidate.kind != aribtlv::TrackKind::Audio ||
                    candidate.context_id != tracks_.at(*video_).context_id) continue;
                audio_ = id;
                remuxer_.selectTrack(aribtlv::TrackKind::Audio, audio_);
                break;
            }
        }
        configure();
    }
    void onAccessUnit(aribtlv::AccessUnit &&unit) override { remuxer_.push(unit); }
    void onMseInit(MseTrackInit &&) override {}
    void onMseSegment(MseMediaSegment &&segment) override {
        if (segment.type == "video") video_ready_ = true;
        if (segment.type == "audio") audio_ready_ = true;
        ready_ = video_ready_ && audio_ready_;
    }
    void onMseLayerSwitchStarted(const MseLayerSwitchStarted &) override {
        video_ready_ = false;
        audio_ready_ = false;
        ready_ = false;
    }
    void onMseLayerSwitch(const MseLayerSwitch &event) override {
        video_ = event.video_track_id;
        audio_ = event.audio_track_id;
    }

private:
    static std::optional<unsigned> level(const aribtlv::TrackInfo &track) {
        if (!track.asset_groups.empty()) return track.asset_groups.front().selection_level;
        if (track.kind == aribtlv::TrackKind::Video) return 0;
        return {};
    }
    static bool same_video_group(const aribtlv::TrackInfo &left,
                                 const aribtlv::TrackInfo &right) {
        if (left.context_id != right.context_id) return false;
        if (left.asset_groups.empty() && right.asset_groups.empty()) return false;
        if (left.asset_groups.empty() || right.asset_groups.empty()) return true;
        for (const auto &a : left.asset_groups)
            for (const auto &b : right.asset_groups)
                if (a.group_identification == b.group_identification) return true;
        return false;
    }
    void configure() {
        if (!video_ || !audio_ || configured_) return;
        const auto &preferred_video = tracks_.at(*video_);
        const auto &preferred_audio = tracks_.at(*audio_);
        const auto preferred_level = level(preferred_video);
        if (!preferred_level) return;
        const aribtlv::TrackInfo *fallback_video = nullptr;
        for (const auto &[id, track] : tracks_) {
            const auto candidate_level = level(track);
            if (track.kind != aribtlv::TrackKind::Video || id == *video_ || !candidate_level ||
                *candidate_level <= *preferred_level || !same_video_group(preferred_video, track)) continue;
            if (!fallback_video || *candidate_level < *level(*fallback_video)) fallback_video = &track;
        }
        if (!fallback_video) return;
        const auto fallback_level = *level(*fallback_video);
        for (const auto &group : preferred_audio.asset_groups) {
            for (const auto &[id, track] : tracks_) {
                if (track.kind != aribtlv::TrackKind::Audio ||
                    track.context_id != preferred_audio.context_id) continue;
                const auto match = std::find_if(track.asset_groups.begin(), track.asset_groups.end(),
                    [&](const aribtlv::AssetGroupInfo &candidate) {
                        return candidate.group_identification == group.group_identification &&
                               candidate.selection_level == fallback_level;
                    });
                if (match == track.asset_groups.end()) continue;
                remuxer_.configureAutomaticLayerSwitch({*video_, *audio_, fallback_video->track_id, id});
                remuxer_.setPlaybackPosition(0);
                configured_ = true;
                return;
            }
        }
    }

    aribtlv::Demuxer demuxer_;
    MseRemuxer remuxer_;
    std::map<std::uint64_t, aribtlv::TrackInfo> tracks_;
    std::optional<std::uint64_t> video_, audio_;
    bool configured_ = false;
    bool ready_ = false;
    bool video_ready_ = false;
    bool audio_ready_ = false;
};

} // namespace tlvdemux::plugins
