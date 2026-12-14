#ifdef _WIN32
struct pollfd;
extern "C" int poll(struct pollfd *, unsigned, int);
#endif

#include <vlc_common.h>
#include <vlc_plugin.h>
#include <vlc_demux.h>
#include <vlc_input.h>

#include <aribtlv/demuxer.hpp>
#include <aribtlv/recording.hpp>
#include "mse/hevc_parser.hpp"
#include "mse/latm_parser.hpp"
#include "../recording_entry.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <optional>
#include <stdexcept>

namespace {

constexpr std::int64_t timestamp_origin = VLC_TICK_0 + 1000000;
int open_tlv(vlc_object_t *);
void close_tlv(vlc_object_t *);
int demux(demux_t *);
int control(demux_t *, int, va_list);

std::int64_t micros(const aribtlv::Timestamp &timestamp) {
    return static_cast<std::int64_t>(static_cast<long double>(timestamp.value) *
                                     1000000 / timestamp.timescale);
}

class Session final : public aribtlv::Sink {
public:
    explicit Session(demux_t *demux) : owner(demux), reader(*this) {}

    bool index() {
        std::array<std::uint8_t, 1024 * 1024> buffer{};
        tlvdemux::plugins::RecordingEntrySelector selector;
        ssize_t count;
        while (!selector.ready() &&
               (count = vlc_stream_Read(owner->s, buffer.data(), buffer.size())) > 0)
            selector.push(buffer.data(), static_cast<std::size_t>(count));
        if (!selector.ready()) {
            if (count < 0) return false;
            selector.finish();
        }
        if (!selector.ready()) return false;
        selected = selector.entry();
        reader.selectService(selected->context_id);
        scanner = aribtlv::RecordingScanner({selected->context_id, selected->video_packet_id});
        if (vlc_stream_Seek(owner->s, 0) != VLC_SUCCESS) return false;
        while ((count = vlc_stream_Read(owner->s, buffer.data(), buffer.size())) > 0) {
            if (!scanner.push(buffer.data(), static_cast<std::size_t>(count))) return false;
        }
        if (count < 0) return false;
        const auto &result = scanner.finish();
        if (!result.complete() || !result.first_presentation_time ||
            result.duration.status != aribtlv::DurationStatus::Complete) return false;
        start = micros(*result.first_presentation_time);
        duration = micros(result.duration.value);
        last = micros(*result.last_presentation_time) - start;
        return vlc_stream_Seek(owner->s, 0) == VLC_SUCCESS;
    }

    void onService(const aribtlv::ServiceInfo &) override {}
    void onError(const aribtlv::Error &error) override {
        if (!error.recoverable) throw std::runtime_error(error.message);
    }
    void onTrack(const aribtlv::TrackInfo &track) override {
        if (track.kind == aribtlv::TrackKind::Video && !video_track &&
            track.packet_id == selected->video_packet_id) {
            video_track = track.track_id;
        } else if (track.kind == aribtlv::TrackKind::Audio && !audio_track &&
                   track.packet_id == selected->audio_packet_id) {
            audio_track = track.track_id;
        }
    }
    void onAccessUnit(aribtlv::AccessUnit &&unit) override {
        es_out_id_t *output = nullptr;
        std::vector<std::uint8_t> data;
        if (video_track == unit.track_id && unit.codec == aribtlv::Codec::Hevc) {
            const auto nalus = tlvdemux::detail::mse::annex_b_views(unit.data);
            auto observed_sets = parameter_sets;
            for (const auto &nalu : nalus) {
                if (nalu.type >= 32 && nalu.type <= 34)
                    observed_sets[nalu.type - 32] = tlvdemux::detail::mse::copy_nalu(unit.data, nalu);
            }
            configuration_pending |= observed_sets != parameter_sets;
            parameter_sets = std::move(observed_sets);
            if (configuration_pending && (!video || unit.random_access) &&
                !parameter_sets[0].empty() && !parameter_sets[1].empty() &&
                !parameter_sets[2].empty()) {
                const auto config = tlvdemux::detail::mse::hevc_configuration(
                    parameter_sets[0], parameter_sets[1], parameter_sets[2]);
                if (!video || config.hvcc != video_config) {
                    es_format_t format;
                    es_format_Init(&format, VIDEO_ES, VLC_CODEC_HEVC);
                    format.video.i_width = format.video.i_visible_width = config.width;
                    format.video.i_height = format.video.i_visible_height = config.height;
                    format.i_extra = static_cast<int>(config.hvcc.size());
                    format.p_extra = std::malloc(config.hvcc.size());
                    std::memcpy(format.p_extra, config.hvcc.data(), config.hvcc.size());
                    if (video) es_out_Control(owner->out, ES_OUT_SET_ES_FMT, video, &format);
                    else video = es_out_Add(owner->out, &format);
                    es_format_Clean(&format);
                    video_config = config.hvcc;
                }
                configuration_pending = false;
            }
            if (!video) return;
            output = video;
            for (const auto &nalu : nalus) {
                if (nalu.type >= 32 && nalu.type <= 35) continue;
                const auto size = static_cast<std::uint32_t>(nalu.size);
                data.push_back(static_cast<std::uint8_t>(size >> 24));
                data.push_back(static_cast<std::uint8_t>(size >> 16));
                data.push_back(static_cast<std::uint8_t>(size >> 8));
                data.push_back(static_cast<std::uint8_t>(size));
                data.insert(data.end(), unit.data.begin() + nalu.offset,
                            unit.data.begin() + nalu.offset + nalu.size);
            }
            if (data.empty()) return;
        } else if (audio_track == unit.track_id && unit.codec == aribtlv::Codec::AacLatm) {
            auto frame = latm.parse(unit.data);
            if (!audio) {
                es_format_t format;
                es_format_Init(&format, AUDIO_ES, VLC_CODEC_MP4A);
                format.audio.i_rate = frame.sample_rate;
                format.audio.i_channels = frame.channels;
                format.i_extra = static_cast<int>(frame.asc.size());
                format.p_extra = std::malloc(frame.asc.size());
                std::memcpy(format.p_extra, frame.asc.data(), frame.asc.size());
                audio = es_out_Add(owner->out, &format);
                es_format_Clean(&format);
            }
            output = audio;
            data = std::move(frame.data);
        } else return;
        const auto pts = micros(unit.pts) - start + timestamp_origin;
        const auto dts = micros(unit.dts) - start + timestamp_origin;
        if (unit.codec == aribtlv::Codec::Hevc) {
            current = pts - timestamp_origin;
            es_out_SetPCR(owner->out, dts);
        }
        auto *block = block_Alloc(data.size());
        std::memcpy(block->p_buffer, data.data(), data.size());
        block->i_pts = pts;
        block->i_dts = dts;
        if (unit.discontinuity) block->i_flags |= BLOCK_FLAG_DISCONTINUITY;
        es_out_Send(owner->out, output, block);
    }

    bool seek(std::int64_t target) {
        const auto point = scanner.seekFromStart({std::min(target, last), 1000000});
        if (!point || vlc_stream_Seek(owner->s, point->point.signalling_offset) != VLC_SUCCESS)
            return false;
        reader.reposition({point->point.signalling_offset, true});
        es_out_SetPCR(owner->out, micros(point->point.presentation_time) - start + timestamp_origin);
        es_out_Control(owner->out, ES_OUT_SET_NEXT_DISPLAY_TIME, target + timestamp_origin);
        current = target;
        return true;
    }

    demux_t *owner;
    aribtlv::RecordingScanner scanner;
    aribtlv::Demuxer reader;
    tlvdemux::detail::mse::LatmParser latm;
    std::optional<tlvdemux::plugins::RecordingEntry> selected;
    std::array<std::vector<std::uint8_t>, 3> parameter_sets;
    std::vector<std::uint8_t> video_config;
    bool configuration_pending = false;
    std::optional<std::uint64_t> video_track, audio_track;
    es_out_id_t *video = nullptr, *audio = nullptr;
    std::int64_t start = 0, duration = 0, last = 0, current = 0;
};

int open_tlv(vlc_object_t *object) {
    auto *d = reinterpret_cast<demux_t *>(object);
    const char *ext = d->psz_file ? std::strrchr(d->psz_file, '.') : nullptr;
    if (!ext || (std::strcmp(ext, ".tlv") && std::strcmp(ext, ".mmts"))) return VLC_EGENERIC;
    try {
        auto *session = new Session(d);
        if (!session->index()) { delete session; return VLC_EGENERIC; }
        d->p_sys = reinterpret_cast<demux_sys_t *>(session);
        d->pf_demux = demux;
        d->pf_control = control;
        return VLC_SUCCESS;
    } catch (const std::exception &error) {
        msg_Err(d, "%s", error.what());
        return VLC_EGENERIC;
    }
}

void close_tlv(vlc_object_t *object) {
    auto *d = reinterpret_cast<demux_t *>(object);
    delete reinterpret_cast<Session *>(d->p_sys);
}

int demux(demux_t *d) {
    auto *session = reinterpret_cast<Session *>(d->p_sys);
    try {
        std::array<std::uint8_t, 64 * 1024> buffer{};
        const auto count = vlc_stream_Read(d->s, buffer.data(), buffer.size());
        if (count < 0) return VLC_DEMUXER_EGENERIC;
        if (!count) { session->reader.flush(); return VLC_DEMUXER_EOF; }
        session->reader.push(buffer.data(), static_cast<std::size_t>(count));
        return VLC_DEMUXER_SUCCESS;
    } catch (const std::exception &error) {
        msg_Err(d, "%s", error.what());
        return VLC_DEMUXER_EGENERIC;
    }
}

int control(demux_t *d, int query, va_list args) {
    auto *session = reinterpret_cast<Session *>(d->p_sys);
    switch (query) {
    case DEMUX_CAN_SEEK: *va_arg(args, bool *) = true; return VLC_SUCCESS;
    case DEMUX_GET_LENGTH: *va_arg(args, std::int64_t *) = session->duration; return VLC_SUCCESS;
    case DEMUX_GET_TIME: *va_arg(args, std::int64_t *) = session->current; return VLC_SUCCESS;
    case DEMUX_GET_POSITION: *va_arg(args, double *) = static_cast<double>(session->current) / session->duration; return VLC_SUCCESS;
    case DEMUX_SET_TIME: return session->seek(va_arg(args, std::int64_t)) ? VLC_SUCCESS : VLC_EGENERIC;
    case DEMUX_SET_POSITION: return session->seek(static_cast<std::int64_t>(va_arg(args, double) * session->duration)) ? VLC_SUCCESS : VLC_EGENERIC;
    default: return demux_vaControlHelper(d->s, 0, -1, 0, 1, query, args);
    }
}
} // namespace

vlc_module_begin()
    set_shortname("tlvdemux")
    set_description("ARIB MMT/TLV recording demuxer")
    set_capability("demux", 100)
    set_callbacks(open_tlv, close_tlv)
vlc_module_end()
