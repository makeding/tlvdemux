#include <aribtlv/demuxer.hpp>
#include <tlvdemux/mse_remuxer.hpp>

#include "commands.hpp"
#include "calcseek_time.hpp"
#include "mpegts_output.hpp"
#include "pipe_seek.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <map>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace {

using tlvdemux::tools::ConsumerClosed;

class PipeSink final : public aribtlv::Sink, public tlvdemux::MseSink {
public:
    PipeSink(std::optional<std::uint16_t> video_packet_id,
             std::optional<std::uint16_t> audio_packet_id, const bool video_only,
             const bool sdr_in_hlg, const bool hlg_sdr_prototype, int audio_control_fd,
             const bool live, std::uintptr_t audio_control_handle, std::uintptr_t audio_status_handle)
        : video_packet_id_(video_packet_id), audio_packet_id_(audio_packet_id),
          video_only_(video_only), sdr_in_hlg_(sdr_in_hlg),
          hlg_sdr_prototype_(hlg_sdr_prototype), audio_control_fd_(audio_control_fd), live_(live), audio_control_handle_(audio_control_handle), audio_status_handle_(audio_status_handle),
          remuxer_(*this, {0, video_only ? tlvdemux::MseOutputMode::SeparateTracks
                                        : tlvdemux::MseOutputMode::Multiplexed}) {}

    void enableTransportStream(std::uint64_t first_offset, bool primary_layer_only) {
        ts_.emplace();
        first_offset_ = first_offset;
        primary_layer_only_ = primary_layer_only;
    }

    void onService(const aribtlv::ServiceInfo&) override {}

    void onTrack(const aribtlv::TrackInfo& track) override {
        if (ts_) {
            if (primary_layer_only_ && aribtlv::assetSelectionLevel(track).value_or(0) > 0) {
                onTrackRemoved(track);
                return;
            }
            if (track.kind == aribtlv::TrackKind::Video && !video_track_ &&
                (!video_packet_id_ || track.packet_id == *video_packet_id_)) video_track_ = track.track_id;
            if (!video_only_ && (!audio_packet_id_ || track.packet_id == *audio_packet_id_))
                ts_->track(track, false);
            return;
        }
        bool dual_changed = false, audio_added = false;
        if (track.kind == aribtlv::TrackKind::Audio) {
            audio_added = audio_tracks_.count(track.packet_id) == 0;
            audio_tracks_[track.packet_id] = track.track_id;
            const bool dual = track.audio && (track.audio->component_type & 0x1f) == 2;
            auto previous = audio_dual_.find(track.packet_id);
            dual_changed = previous == audio_dual_.end() || previous->second != dual;
            audio_dual_[track.packet_id] = dual;
        }
        if (track.kind == aribtlv::TrackKind::Video && !video_track_ &&
            (!video_packet_id_ || track.packet_id == *video_packet_id_)) {
            video_track_ = track.track_id;
            if (sdr_in_hlg_) remuxer_.setSdrInHlg(*video_track_, true);
            if (hlg_sdr_prototype_) {
                remuxer_.setHlgSdrPrototype(*video_track_, true);
            }
            remuxer_.selectTrack(aribtlv::TrackKind::Video, video_track_);
        } else if (!video_only_ && track.kind == aribtlv::TrackKind::Audio && !audio_track_ &&
                   (!audio_packet_id_ || track.packet_id == *audio_packet_id_)) {
            audio_track_ = track.track_id;
            remuxer_.selectTrack(aribtlv::TrackKind::Audio, audio_track_);
            sendAudioStatus(track.packet_id);
        } else if (track.kind == aribtlv::TrackKind::Audio && audio_track_ == track.track_id && dual_changed) {
            sendAudioStatus(track.packet_id);
        } else if (audio_added && audio_track_) {
            for (const auto& entry : audio_tracks_)
                if (entry.second == *audio_track_) { sendAudioStatus(entry.first); break; }
        }
    }

    void onTrackRemoved(const aribtlv::TrackInfo& track) override {
        if (ts_) {
            ts_->track(track, true);
            if (track.track_id == video_track_) video_track_.reset();
            return;
        }
        if (track.kind != aribtlv::TrackKind::Audio) return;
        auto entry = audio_tracks_.find(track.packet_id);
        if (entry == audio_tracks_.end() || entry->second != track.track_id) return;
        bool selected = audio_track_ == track.track_id;
        audio_tracks_.erase(entry);
        audio_dual_.erase(track.packet_id);
        if (pending_audio_ == track.packet_id) {
#ifndef _WIN32
            const std::uint16_t failure = 0xffff;
            if (::write(audio_control_fd_, &failure, sizeof(failure)) != sizeof(failure))
                throw std::runtime_error("cannot report audio removal");
#else
            if (audio_status_handle_) {
                const std::uint16_t status[4] = {0xffff, 16, 0, static_cast<std::uint16_t>(audio_tracks_.size())};
                DWORD written = 0;
                if (!WriteFile(reinterpret_cast<HANDLE>(audio_status_handle_), status, sizeof(status), &written, nullptr) || written != sizeof(status))
                    throw std::runtime_error("cannot report audio removal");
            }
#endif
            pending_audio_.reset();
        }
        if (selected) {
            audio_track_.reset();
            if (!audio_tracks_.empty()) {
                const auto next = audio_tracks_.begin();
                audio_track_ = next->second;
                remuxer_.selectTrack(aribtlv::TrackKind::Audio, audio_track_);
#ifndef _WIN32
                if (audio_control_fd_ >= 0 && ::write(audio_control_fd_, &next->first, sizeof(next->first)) != sizeof(next->first))
                    throw std::runtime_error("cannot report selected audio");
#endif
                sendAudioStatus(next->first, 8);
            } else {
                remuxer_.selectTrack(aribtlv::TrackKind::Audio, std::nullopt);
            }
        } else if (audio_track_) {
            for (const auto& remaining : audio_tracks_)
                if (remaining.second == *audio_track_) { sendAudioStatus(remaining.first); break; }
        }
    }

    void onAccessUnit(aribtlv::AccessUnit&& unit) override {
        if (live_ && !unit.data.empty() &&
            (unit.codec == aribtlv::Codec::Hevc || unit.codec == aribtlv::Codec::AacLatm)) {
            Identity id{};
            id.track = unit.track_id;
            id.codec = unit.codec;
            id.pts = unit.pts.value;
            id.timescale = unit.pts.timescale;
            id.size = unit.data.size();
            for (std::size_t i = 0; i < id.sample.size(); ++i)
                id.sample[i] = unit.data[(unit.data.size() - 1) * i / (id.sample.size() - 1)];
            for (const auto& prior : recent_)
                if (prior && prior->track == id.track && prior->pts == id.pts &&
                    prior->timescale == id.timescale && prior->size == id.size &&
                    prior->sample == id.sample) return;
            recent_[recent_next_++ % recent_.size()] = id;
        }
        if (ts_) {
            if (unit.input_offset >= first_offset_ &&
                (unit.track_id == video_track_ || unit.codec == aribtlv::Codec::AacLatm)) ts_->push(unit);
            return;
        }
        remuxer_.push(unit);
        if (unit.codec == aribtlv::Codec::AacLatm && unit.pts.timescale &&
            unit.track_id == audio_track_)
            last_audio_pts_ = unit.pts.value * 1000000 / unit.pts.timescale;
        if (pending_audio_ && last_audio_pts_) {
            const auto target = audio_tracks_.find(*pending_audio_);
            if (target != audio_tracks_.end() &&
                remuxer_.switchAudioTrack(target->second, *last_audio_pts_)) {
                audio_track_ = target->second;
                for (auto& prior : recent_)
                    if (prior && prior->codec == aribtlv::Codec::AacLatm) prior.reset();
#ifndef _WIN32
                const std::uint16_t ack = *pending_audio_;
                if (::write(audio_control_fd_, &ack, sizeof(ack)) != sizeof(ack))
                    throw std::runtime_error("cannot acknowledge audio switch");
#endif
                sendAudioStatus(*pending_audio_, 4);
                pending_audio_.reset();
            }
        }
    }

    void readAudioControl() {
#ifndef _WIN32
        if (audio_control_fd_ < 0) return;
        std::uint16_t packet;
        const auto n = ::read(audio_control_fd_, &packet, sizeof(packet));
        if (n == sizeof(packet)) pending_audio_ = packet;
        else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            throw std::runtime_error("cannot read audio control");
        else if (n > 0) throw std::runtime_error("incomplete audio control command");
#else
        if (!audio_control_handle_) return;
        DWORD available = 0, count = 0;
        auto handle = reinterpret_cast<HANDLE>(audio_control_handle_);
        if (!PeekNamedPipe(handle, nullptr, 0, nullptr, &available, nullptr))
            throw std::runtime_error("cannot inspect audio control pipe");
        if (available >= sizeof(std::uint16_t)) {
            std::uint16_t command;
            if (!ReadFile(handle, &command, sizeof(command), &count, nullptr) || count != sizeof(command))
                throw std::runtime_error("cannot read audio control pipe");
            if (command == 0xffff && audio_tracks_.size() > 1) {
                auto current = audio_tracks_.begin();
                for (; current != audio_tracks_.end(); ++current)
                    if (audio_track_ && current->second == *audio_track_) break;
                if (current == audio_tracks_.end() || ++current == audio_tracks_.end())
                    current = audio_tracks_.begin();
                pending_audio_ = current->first;
            } else if (command == 0xffff && audio_track_) {
                for (const auto& track : audio_tracks_)
                    if (track.second == *audio_track_) { sendAudioStatus(track.first, 6); break; }
            }
        }
#endif
    }

    void onError(const aribtlv::Error& error) override {
        if (!error.recoverable) throw std::runtime_error(error.message);
        if (ts_) return;
        std::cerr << "recoverable error at " << error.input_offset << ": "
                  << error.message << '\n';
    }

    void onMseInit(tlvdemux::MseTrackInit&& init) override {
        write(init.data);
        initialized_ = true;
    }

    void onMseSegment(tlvdemux::MseMediaSegment&& segment) override {
        write(segment.data);
    }

    void flush() {
        if (ts_) {
            if (!ts_->started()) throw std::runtime_error("no decodable HEVC random access point");
            std::cout.flush();
            return;
        }
        remuxer_.flush();
        if (!video_track_) throw std::runtime_error("no matching video track was discovered");
        if (!video_only_ && !audio_track_) {
            throw std::runtime_error("no matching audio track was discovered");
        }
        if (!initialized_) {
            throw std::runtime_error(video_only_ ? "video codec configuration was incomplete"
                                                 : "video/audio codec configuration was incomplete");
        }
    }

private:
    void sendAudioStatus(std::uint16_t packet, std::uint16_t flags = 0) {
#ifdef _WIN32
        if (audio_status_handle_) {
            std::uint16_t index = 0, count = static_cast<std::uint16_t>(audio_tracks_.size());
            for (const auto& entry : audio_tracks_) { ++index; if (entry.first == packet) break; }
            std::uint16_t status[4] = {packet, static_cast<std::uint16_t>((audio_dual_[packet] ? 1 : 0) | flags), index, count};
            DWORD written = 0;
            if (!WriteFile(reinterpret_cast<HANDLE>(audio_status_handle_), status, sizeof(status), &written, nullptr) || written != sizeof(status))
                throw std::runtime_error("cannot write audio status pipe");
        }
#else
        (void)packet;
        (void)flags;
#endif
    }
    struct Identity {
        std::uint64_t track;
        aribtlv::Codec codec;
        std::int64_t pts;
        std::uint32_t timescale;
        std::size_t size;
        std::array<std::uint8_t, 16> sample;
    };
    static void write(const std::vector<std::uint8_t>& data) {
        errno = 0;
        std::cout.write(reinterpret_cast<const char*>(data.data()),
                        static_cast<std::streamsize>(data.size()));
        std::cout.flush();
        if (!std::cout && errno == EPIPE) throw ConsumerClosed{};
        if (!std::cout) throw std::runtime_error("cannot write fragmented MP4 to stdout");
    }

    std::optional<std::uint16_t> video_packet_id_;
    std::optional<std::uint16_t> audio_packet_id_;
    bool video_only_ = false;
    bool sdr_in_hlg_ = false;
    bool hlg_sdr_prototype_ = false;
    std::optional<std::uint64_t> video_track_;
    std::optional<std::uint64_t> audio_track_;
    int audio_control_fd_;
    bool live_;
    std::uintptr_t audio_control_handle_;
    std::uintptr_t audio_status_handle_;
    std::array<std::optional<Identity>, 512> recent_{};
    std::size_t recent_next_ = 0;
    std::map<std::uint16_t, std::uint64_t> audio_tracks_;
    std::map<std::uint16_t, bool> audio_dual_;
    std::optional<std::uint16_t> pending_audio_;
    std::optional<std::int64_t> last_audio_pts_;
    bool initialized_ = false;
    std::optional<tlvdemux::tools::MpegTsOutput> ts_;
    bool primary_layer_only_ = false;
    std::uint64_t first_offset_ = 0;
    tlvdemux::MseRemuxer remuxer_;
};

std::uint16_t packet_id(const std::string& value) {
    const auto parsed = std::stoul(value, nullptr, 0);
    if (parsed > 0xffffU) throw std::runtime_error("packet ID is outside the 16-bit range");
    return static_cast<std::uint16_t>(parsed);
}

void usage() {
    std::cerr << "usage: tlvdemux pipe [--mpegts [--primary-layer-only] [--seek SECONDS]] [--video-only] [--sdr-in-hlg]"
                 " [--hlg-sdr-prototype] [--service ID]"
                 " [--video-packet-id ID] [--audio-packet-id ID] [--audio-control-fd FD] [--live] INPUT|-\n";
}

} // namespace

int tlvdemux_cli::run_pipe(int argc, char** argv) {
    try {
        std::optional<std::uint32_t> service;
        std::optional<std::uint16_t> video_packet_id;
        std::optional<std::uint16_t> audio_packet_id;
        bool video_only = false;
        bool sdr_in_hlg = false;
        bool hlg_sdr_prototype = false;
        int audio_control_fd = -1;
        std::uintptr_t audio_control_handle = 0;
        std::uintptr_t audio_status_handle = 0;
        bool live = false;
        bool mpegts = false;
        bool primary_layer_only = false;
        std::optional<double> seek;
        std::string input_path;
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            auto value = [&](const char* option) -> std::string {
                if (++index >= argc) {
                    throw std::runtime_error(std::string("missing value for ") + option);
                }
                return argv[index];
            };
            if (argument == "--mpegts") {
                mpegts = true;
            } else if (argument == "--primary-layer-only") {
                primary_layer_only = true;
            } else if (argument == "--seek") {
                seek = tlvdemux::tools::parse_calcseek_time(value("--seek"));
                if (!seek) throw std::runtime_error("invalid --seek time");
            } else if (argument == "--video-only") {
                video_only = true;
            } else if (argument == "--live") {
                live = true;
            } else if (argument == "--sdr-in-hlg") {
                sdr_in_hlg = true;
            } else if (argument == "--hlg-sdr-prototype") {
                hlg_sdr_prototype = true;
            } else if (argument == "--service") {
                service = static_cast<std::uint32_t>(std::stoul(value("--service"), nullptr, 0));
            } else if (argument == "--video-packet-id") {
                video_packet_id = packet_id(value("--video-packet-id"));
            } else if (argument == "--audio-packet-id") {
                audio_packet_id = packet_id(value("--audio-packet-id"));
            } else if (argument == "--audio-control-fd") {
                audio_control_fd = std::stoi(value("--audio-control-fd"));
            } else if (argument == "--audio-control-handle") {
                audio_control_handle = static_cast<std::uintptr_t>(std::stoull(value("--audio-control-handle")));
            } else if (argument == "--audio-status-handle") {
                audio_status_handle = static_cast<std::uintptr_t>(std::stoull(value("--audio-status-handle")));
            } else if (argument == "-h" || argument == "--help") {
                usage();
                return 0;
            } else if (!argument.empty() && argument[0] == '-' && argument != "-") {
                throw std::runtime_error("unknown option: " + argument);
            } else if (input_path.empty()) {
                input_path = argument;
            } else {
                throw std::runtime_error("more than one input path was provided");
            }
        }
        if (input_path.empty()) {
            usage();
            return 2;
        }
        if (primary_layer_only && !mpegts)
            throw std::runtime_error("--primary-layer-only requires --mpegts");
        if (seek && (!mpegts || live || input_path == "-"))
            throw std::runtime_error("--seek requires --mpegts and a recorded file");
        if (mpegts && (sdr_in_hlg || hlg_sdr_prototype || audio_control_fd >= 0 ||
                       audio_control_handle || audio_status_handle))
            throw std::runtime_error("MPEG-TS output does not support MP4 colour or audio controls");
        if (video_only && audio_packet_id) {
            throw std::runtime_error("--audio-packet-id cannot be used with --video-only");
        }
        if (video_only && (audio_control_fd >= 0 || audio_control_handle))
            throw std::runtime_error("--audio-control-fd cannot be used with --video-only");
#ifndef _WIN32
        if (audio_control_fd >= 0) {
            const int flags = fcntl(audio_control_fd, F_GETFL);
            if (flags < 0 || fcntl(audio_control_fd, F_SETFL, flags | O_NONBLOCK) < 0)
                throw std::runtime_error("cannot configure audio control fd");
        }
#else
        if (audio_control_fd >= 0) throw std::runtime_error("audio control fd requires Unix");
#endif
        if (sdr_in_hlg && hlg_sdr_prototype) {
            throw std::runtime_error(
                "--sdr-in-hlg and --hlg-sdr-prototype are mutually exclusive");
        }

#ifndef _WIN32
        // A finite FFmpeg consumer can intentionally close its stdin after it
        // has decoded the requested frames. Convert that normal pipe shutdown
        // into ConsumerClosed instead of letting SIGPIPE terminate this process.
        std::signal(SIGPIPE, SIG_IGN);
#endif

#ifdef _WIN32
        if (_setmode(_fileno(stdout), _O_BINARY) == -1) {
            throw std::runtime_error("cannot set stdout to binary mode");
        }
        if (input_path == "-" && _setmode(_fileno(stdin), _O_BINARY) == -1) {
            throw std::runtime_error("cannot set stdin to binary mode");
        }
#endif

        PipeSink sink(video_packet_id, audio_packet_id, video_only, sdr_in_hlg,
                      hlg_sdr_prototype, audio_control_fd, live, audio_control_handle, audio_status_handle);
        aribtlv::Demuxer demuxer(sink);
        demuxer.selectService(service);

        std::ifstream file;
        std::istream* input = &std::cin;
        if (input_path != "-") {
            file.open(input_path, std::ios::binary);
            if (!file) throw std::runtime_error("cannot open input: " + input_path);
            input = &file;
        }
        if (mpegts) {
            tlvdemux::tools::PipeLanding landing{};
            if (seek) {
                landing = tlvdemux::tools::PipeSeek(file, service, video_packet_id, primary_layer_only).locate(*seek);
                file.clear();
                file.seekg(static_cast<std::streamoff>(landing.restart));
                if (!file) throw std::runtime_error("cannot seek to signalling checkpoint");
                demuxer.reposition({landing.restart, false});
                std::cerr << "start=" << std::fixed << std::setprecision(6) << landing.seconds << std::endl;
            }
            sink.enableTransportStream(landing.offset, primary_layer_only);
        }

        std::array<std::uint8_t, 64 * 1024> buffer{};
        while (*input) {
            sink.readAudioControl();
            input->read(reinterpret_cast<char*>(buffer.data()),
                        static_cast<std::streamsize>(buffer.size()));
            const auto count = input->gcount();
            if (count > 0) demuxer.push(buffer.data(), static_cast<std::size_t>(count));
        }
        if (!input->eof()) throw std::runtime_error("cannot read input");
        demuxer.flush();
        sink.flush();
        return 0;
    } catch (const ConsumerClosed&) {
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "tlvdemux pipe: " << error.what() << '\n';
        return 2;
    }
}
