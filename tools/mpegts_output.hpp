#pragma once

#include <aribtlv/asset_layers.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace tlvdemux::tools {

class ConsumerClosed final : public std::exception {};

// Single-program TS for stock decoders. Access units already contain Annex B
// start codes and LOAS headers; no codec conversion or extradata is needed.
class MpegTsOutput {
    using Bytes = std::vector<std::uint8_t>;
    static constexpr unsigned video_pid = 0x100;
    static constexpr unsigned pmt_pid = 0x1000;
    std::map<unsigned, unsigned> counters_;
    struct Audio {
        unsigned pid;
        std::uint8_t level;
        bool secondary;
        std::uint16_t component;
        std::string language;
        bool operator==(const Audio&) const = default;
    };
    std::map<std::uint64_t, Audio> audio_;
    std::optional<std::int64_t> origin_;
    std::int64_t first_video_pts_ = 0;
    std::optional<std::int64_t> last_tables_;
    unsigned version_ = 0;

    static std::int64_t ticks(aribtlv::Timestamp ts) {
        return std::llround(static_cast<double>(ts.value) * 90000 / ts.timescale);
    }

    void packets(unsigned pid, std::span<const std::uint8_t> data,
                 std::optional<std::int64_t> pcr = {}, bool rap = false) {
        auto& counter = counters_[pid];
        bool first = true;
        while (!data.empty()) {
            std::array<std::uint8_t, 188> packet;
            packet.fill(0xff);
            packet[0] = 0x47;
            packet[1] = (first ? 0x40 : 0) | (pid >> 8);
            packet[2] = pid & 0xff;
            const bool clock = first && pcr.has_value();
            const auto size = std::min<std::size_t>(data.size(), clock ? 176 : 184);
            const auto adaptation = 184 - size;
            packet[3] = (adaptation ? 0x30 : 0x10) | (counter++ & 15);
            if (adaptation) packet[4] = adaptation - 1;
            if (adaptation > 1) packet[5] = clock ? (rap ? 0x50 : 0x10) : 0;
            if (clock) {
                const auto base = static_cast<std::uint64_t>(*pcr);
                for (int i = 0; i < 4; ++i) packet[6 + i] = base >> (25 - 8 * i);
                packet[10] = ((base & 1) << 7) | 0x7e;
                packet[11] = 0;
            }
            std::copy_n(data.data(), size, packet.data() + 4 + adaptation);
            std::cout.write(reinterpret_cast<const char*>(packet.data()), packet.size());
            if (!std::cout) {
                if (errno == EPIPE) throw ConsumerClosed{};
                throw std::runtime_error("cannot write MPEG-TS to stdout");
            }
            data = data.subspan(size);
            first = false;
        }
    }

    void section(unsigned pid, Bytes bytes) {
        const auto length = bytes.size(); // exclude pointer + 3-byte header, add CRC
        bytes[2] = 0xb0 | (length >> 8);
        bytes[3] = length & 0xff;
        std::uint32_t crc = 0xffffffff;
        for (std::size_t i = 1; i < bytes.size(); ++i) {
            crc ^= std::uint32_t(bytes[i]) << 24;
            for (int b = 0; b < 8; ++b)
                crc = (crc << 1) ^ ((crc & 0x80000000) ? 0x04c11db7U : 0);
        }
        for (int shift = 24; shift >= 0; shift -= 8) bytes.push_back(crc >> shift);
        packets(pid, bytes);
    }

    void tables() {
        section(0, {0, 0, 0, 0, 0, 1, 0xc1, 0, 0, 0, 1, 0xf0, 0});
        Bytes pmt{0, 2, 0, 0, 0, 1, static_cast<std::uint8_t>(0xc1 | ((version_ & 31) << 1)),
                  0, 0, 0xe1, 0, 0xf0, 0, 0x24, 0xe1, 0, 0xf0, 0};
        // FFmpeg maps 0:a:0 and 0:a:1 by PMT order. Keep rainfall duplicates
        // behind the primary layer, even when the MPT lists them first.
        std::vector<Audio> ordered;
        for (const auto& entry : audio_) ordered.push_back(entry.second);
        std::sort(ordered.begin(), ordered.end(), [](const Audio& a, const Audio& b) {
            return std::tie(a.level, a.secondary, a.component, a.pid) <
                   std::tie(b.level, b.secondary, b.component, b.pid);
        });
        for (const auto& audio : ordered) {
            pmt.insert(pmt.end(), {0x11, 0xe1, static_cast<std::uint8_t>(audio.pid), 0xf0, 0});
            const auto length = pmt.size() - 1;
            if (audio.language.size() == 3) {
                pmt.insert(pmt.end(), {0x0a, 4});
                pmt.insert(pmt.end(), audio.language.begin(), audio.language.end());
                pmt.push_back(0);
            }
            if (audio.component <= 0xff)
                pmt.insert(pmt.end(), {0x52, 1, static_cast<std::uint8_t>(audio.component)});
            pmt[length] = static_cast<std::uint8_t>(pmt.size() - length - 1);
        }
        section(pmt_pid, std::move(pmt));
    }

    static void timestamp(Bytes& out, unsigned prefix, std::uint64_t value) {
        out.push_back((prefix << 4) | ((value >> 29) & 14) | 1);
        out.push_back(value >> 22);
        out.push_back((value >> 14) | 1);
        out.push_back(value >> 7);
        out.push_back((value << 1) | 1);
    }

public:
    void track(const aribtlv::TrackInfo& info, bool removed) {
        if (info.codec != aribtlv::Codec::AacLatm) return;
        if (removed) {
            if (!audio_.erase(info.track_id)) return;
        } else {
            const auto current = audio_.find(info.track_id);
            unsigned pid = video_pid + 1;
            if (current != audio_.end()) pid = current->second.pid;
            else while (std::any_of(audio_.begin(), audio_.end(),
                                   [pid](const auto& entry) { return entry.second.pid == pid; })) ++pid;
            Audio audio{pid, aribtlv::assetSelectionLevel(info).value_or(0),
                        info.audio && !info.audio->main_component, info.component_tag, info.language};
            if (current != audio_.end() && current->second == audio) return;
            audio_.insert_or_assign(info.track_id, std::move(audio));
        }
        ++version_;
        last_tables_.reset();
    }

    bool started() const { return origin_.has_value(); }

    void push(const aribtlv::AccessUnit& unit) {
        const bool video = unit.codec == aribtlv::Codec::Hevc;
        if (!video && !audio_.contains(unit.track_id)) return;
        if (!origin_) {
            if (!video || !unit.random_access) return;
            origin_ = ticks(unit.dts);
            first_video_pts_ = ticks(unit.pts);
        }
        // Audio MPUs can arrive after the RAP while presenting before it.
        // Otherwise FFmpeg normalizes to that earlier audio, not our reported start.
        if (!video && ticks(unit.pts) < first_video_pts_) return;
        const auto pts = ticks(unit.pts) - *origin_ + 90000;
        const auto dts = ticks(unit.dts) - *origin_ + 90000;
        if (video && (!last_tables_ || unit.random_access || dts - *last_tables_ >= 9000)) {
            tables();
            last_tables_ = dts;
        }
        const auto pid = video ? video_pid : audio_.at(unit.track_id).pid;
        const bool both = pts != dts;
        Bytes pes{0, 0, 1, static_cast<std::uint8_t>(video ? 0xe0 : 0xc0), 0, 0, 0x80,
                  static_cast<std::uint8_t>(both ? 0xc0 : 0x80), static_cast<std::uint8_t>(both ? 10 : 5)};
        timestamp(pes, both ? 3 : 2, pts);
        if (both) timestamp(pes, 1, dts);
        pes.insert(pes.end(), unit.data.begin(), unit.data.end());
        if (!video) {
            pes[4] = (pes.size() - 6) >> 8;
            pes[5] = (pes.size() - 6) & 0xff;
        }
        packets(pid, pes, video ? std::optional(dts - 45000) : std::nullopt, unit.random_access);
    }
};

} // namespace tlvdemux::tools
