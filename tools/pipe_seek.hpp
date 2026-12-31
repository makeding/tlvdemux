#pragma once

#include <aribtlv/asset_layers.hpp>
#include <aribtlv/demuxer.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <optional>
#include <stdexcept>

namespace tlvdemux::tools {

struct PipeLanding {
    double seconds;
    std::uint64_t restart;
    std::uint64_t offset;
};

// Keep the timeline from the head across sparse reads. Interpolate between
// observed RAPs, then scan the last short interval in decode order.
class PipeSeek final : public aribtlv::Sink {
    std::ifstream& file_;
    aribtlv::Demuxer demuxer_{*this};
    std::optional<std::uint16_t> video_packet_;
    bool primary_layer_only_;
    std::optional<std::uint64_t> track_;
    std::optional<double> origin_;
    std::optional<PipeLanding> point_;
    double target_ = 0;
    bool crossed_ = false;

    void onService(const aribtlv::ServiceInfo&) override {}
    void onTrack(const aribtlv::TrackInfo& track) override {
        if (!track_ && track.kind == aribtlv::TrackKind::Video &&
            (!primary_layer_only_ || aribtlv::assetSelectionLevel(track).value_or(0) == 0) &&
            (!video_packet_ || track.packet_id == *video_packet_)) track_ = track.track_id;
    }
    void onError(const aribtlv::Error& error) override {
        if (!error.recoverable) throw std::runtime_error(error.message);
    }
    void onAccessUnit(aribtlv::AccessUnit&& unit) override {
        if (unit.track_id != track_ || crossed_) return;
        const double pts = static_cast<double>(unit.pts.value) / unit.pts.timescale;
        if (!origin_) origin_ = pts;
        if (!unit.random_access) return;
        const PipeLanding rap{pts - *origin_, unit.restart_offset, unit.input_offset};
        if (rap.seconds > target_) crossed_ = true;
        if (!point_ || !crossed_) point_ = rap;
    }

    std::optional<PipeLanding> probe(std::uint64_t offset, double target) {
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(offset));
        demuxer_.reposition({offset, true});
        point_.reset();
        crossed_ = false;
        target_ = target;
        std::array<std::uint8_t, 256 * 1024> buffer{};
        constexpr std::size_t window = 64 * 1024 * 1024;
        for (std::size_t read = 0; file_ && !crossed_ && read < window; read += buffer.size()) {
            file_.read(reinterpret_cast<char*>(buffer.data()), buffer.size());
            if (file_.gcount()) demuxer_.push(buffer.data(), file_.gcount());
        }
        if (file_.eof()) demuxer_.flush();
        return point_;
    }

public:
    PipeSeek(std::ifstream& file, std::optional<std::uint32_t> service,
             std::optional<std::uint16_t> video_packet, bool primary_layer_only)
        : file_(file), video_packet_(video_packet), primary_layer_only_(primary_layer_only) {
        demuxer_.selectService(service);
    }

    PipeLanding locate(double target) {
        file_.seekg(0, std::ios::end);
        const auto end = file_.tellg();
        if (end <= 0) throw std::runtime_error("empty or unseekable recording");
        auto first = probe(0, -1);
        if (!first) throw std::runtime_error("no video random access point at recording head");
        auto low = *first;
        const auto size = static_cast<std::uint64_t>(end);
        constexpr std::uint64_t tail = 16 * 1024 * 1024;
        if (target > 3 && size > tail) {
            auto high = probe(size - tail, target);
            if (high && high->seconds <= target) low = *high;
            std::uint64_t upper = high ? high->offset : size;
            while (target - low.seconds > 3 && upper > low.offset + 1024 * 1024) {
                const auto span = upper - low.offset;
                const double ratio = high && high->seconds > target
                    ? (target - 1.5 - low.seconds) / (high->seconds - low.seconds) : 0.5;
                const auto offset = low.offset + static_cast<std::uint64_t>(span * std::clamp(ratio, 0.05, 0.95));
                const auto sample = probe(offset, -1);
                if (!sample || sample->seconds > target) {
                    upper = offset;
                    high = sample;
                } else {
                    low = *sample;
                }
            }
        }
        const auto landing = probe(low.restart, target);
        if (!landing || landing->seconds > target || (target - landing->seconds > 3 && !crossed_))
            throw std::runtime_error("requested position is outside the available video");
        return *landing;
    }
};

} // namespace tlvdemux::tools
