#include <mpv/client.h>
#include <mpv/stream_cb.h>
#include <aribtlv/demuxer.hpp>
#include <tlvdemux/mse_remuxer.hpp>
#include "../recording_entry.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;

std::uint32_t get32(const Bytes &b, std::size_t at) {
    return (std::uint32_t(b.at(at)) << 24) | (std::uint32_t(b.at(at + 1)) << 16) |
           (std::uint32_t(b.at(at + 2)) << 8) | b.at(at + 3);
}
std::uint64_t get64(const Bytes &b, std::size_t at) {
    return (std::uint64_t(get32(b, at)) << 32) | get32(b, at + 4);
}
void put32(Bytes &b, std::uint64_t value) {
    for (int i = 3; i >= 0; --i) b.push_back(static_cast<std::uint8_t>(value >> (i * 8)));
}
void put64(Bytes &b, std::uint64_t value) { put32(b, value >> 32); put32(b, value); }
void set32(Bytes &b, std::size_t at, std::uint32_t value) {
    for (int i = 3; i >= 0; --i) b.at(at++) = static_cast<std::uint8_t>(value >> (i * 8));
}
bool type(const Bytes &b, std::size_t at, const char *name) {
    return at + 8 <= b.size() && std::memcmp(b.data() + at + 4, name, 4) == 0;
}
std::size_t child(const Bytes &b, std::size_t begin, std::size_t end, const char *name) {
    for (auto at = begin; at + 8 <= end;) {
        const auto size = get32(b, at);
        if (size < 8 || at + size > end) throw std::runtime_error("invalid MP4 box");
        if (type(b, at, name)) return at;
        at += size;
    }
    throw std::runtime_error("missing MP4 box");
}
Bytes box(const char *name, Bytes body) {
    Bytes result;
    put32(result, body.size() + 8);
    result.insert(result.end(), name, name + 4);
    result.insert(result.end(), body.begin(), body.end());
    return result;
}

class Producer final : public aribtlv::Sink, public tlvdemux::MseSink {
public:
    Producer(const std::filesystem::path &path, tlvdemux::plugins::RecordingEntry selected)
        : selected(selected), input(path, std::ios::binary), reader(*this),
          muxer(*this, {0, tlvdemux::MseOutputMode::Multiplexed}) {
        if (!input) throw std::runtime_error("cannot open recording");
        reader.selectService(selected.context_id);
    }
    void onService(const aribtlv::ServiceInfo &) override {}
    void onError(const aribtlv::Error &error) override {
        if (!error.recoverable) throw std::runtime_error(error.message);
    }
    void onTrack(const aribtlv::TrackInfo &track) override {
        if (track.kind == aribtlv::TrackKind::Video && !video &&
            track.packet_id == selected.video_packet_id) {
            video = track.track_id;
            muxer.selectTrack(track.kind, video);
        } else if (track.kind == aribtlv::TrackKind::Audio && !audio &&
                   track.packet_id == selected.audio_packet_id) {
            audio = track.track_id;
            muxer.selectTrack(track.kind, audio);
        }
    }
    void onAccessUnit(aribtlv::AccessUnit &&unit) override { muxer.push(unit); }
    void onMseInit(tlvdemux::MseTrackInit &&init) override {
        chunks.emplace_back(std::move(init.data), 0);
    }
    void onMseSegment(tlvdemux::MseMediaSegment &&segment) override {
        chunks.emplace_back(std::move(segment.data), segment.end_time_us);
    }
    std::optional<std::pair<Bytes, std::int64_t>> next() {
        while (chunks.empty() && !done) {
            std::array<std::uint8_t, 64 * 1024> buffer{};
            input.read(reinterpret_cast<char *>(buffer.data()), buffer.size());
            const auto count = input.gcount();
            if (count) reader.push(buffer.data(), static_cast<std::size_t>(count));
            if (input.eof()) { reader.flush(); muxer.flush(); done = true; }
            else if (!input) throw std::runtime_error("cannot read recording");
        }
        if (chunks.empty()) return {};
        auto chunk = std::move(chunks.front());
        chunks.pop_front();
        return chunk;
    }
private:
    tlvdemux::plugins::RecordingEntry selected;
    std::ifstream input;
    aribtlv::Demuxer reader;
    tlvdemux::MseRemuxer muxer;
    std::optional<std::uint64_t> video, audio;
    std::deque<std::pair<Bytes, std::int64_t>> chunks;
    bool done = false;
};

tlvdemux::plugins::RecordingEntry recording_entry(const std::filesystem::path &path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot open recording");
    tlvdemux::plugins::RecordingEntrySelector selector;
    std::array<std::uint8_t, 64 * 1024> buffer{};
    while (!selector.ready() && input) {
        input.read(reinterpret_cast<char *>(buffer.data()), buffer.size());
        if (const auto count = input.gcount())
            selector.push(buffer.data(), static_cast<std::size_t>(count));
    }
    if (!selector.ready()) {
        if (!input.eof()) throw std::runtime_error("cannot read recording");
        selector.finish();
    }
    if (!selector.ready()) throw std::runtime_error("recording has no playable A/V entry");
    return selector.entry();
}

struct RandomAccess {
    std::uint64_t time, offset;
    std::uint32_t sample;
};

class Recording final {
public:
    explicit Recording(std::filesystem::path source) : path(std::move(source)), selected(recording_entry(path)) {
        Producer scan(path, selected);
        std::uint64_t offset = 0;
        std::int64_t duration = 0;
        std::vector<RandomAccess> entries;
        while (auto chunk = scan.next()) {
            auto &data = chunk->first;
            duration = std::max(duration, chunk->second);
            if (init.empty()) {
                init = data;
            } else if (type(data, 0, "moof")) {
                const auto end = get32(data, 0);
                const auto traf = child(data, 8, end, "traf");
                const auto traf_end = traf + get32(data, traf);
                const auto tfhd = child(data, traf + 8, traf_end, "tfhd");
                if (get32(data, tfhd + 12) == 1) {
                    const auto tfdt = child(data, traf + 8, traf_end, "tfdt");
                    const auto trun = child(data, traf + 8, traf_end, "trun");
                    auto dts = get64(data, tfdt + 12);
                    const auto count = get32(data, trun + 12);
                    for (std::uint32_t i = 0; i < count; ++i) {
                        const auto sample = trun + 20 + std::size_t(i) * 16;
                        if ((get32(data, sample + 8) & 0x01010000U) == 0)
                            entries.push_back({dts, offset, i + 1});
                        dts += get32(data, sample);
                    }
                }
            }
            offset += data.size();
        }
        if (init.empty() || entries.empty() || duration <= 0)
            throw std::runtime_error("recording has no indexed audio/video");
        const auto moov = child(init, 0, init.size(), "moov");
        const auto mvhd = child(init, moov + 8, moov + get32(init, moov), "mvhd");
        set32(init, mvhd + 20, 1000);
        set32(init, mvhd + 24, static_cast<std::uint32_t>((duration + 999) / 1000));
        Bytes tfra;
        put32(tfra, 0x01000000);
        put32(tfra, 1);
        put32(tfra, 0x3f);
        put32(tfra, entries.size());
        for (const auto &entry : entries) {
            put64(tfra, entry.time); put64(tfra, entry.offset);
            put32(tfra, 1); put32(tfra, 1); put32(tfra, entry.sample);
        }
        auto table = box("tfra", std::move(tfra));
        Bytes mfro;
        put32(mfro, 0); put32(mfro, table.size() + 24);
        auto footer = box("mfro", std::move(mfro));
        table.insert(table.end(), footer.begin(), footer.end());
        index = box("mfra", std::move(table));
        media_end = offset;
        size = media_end + index.size();
    }

    std::int64_t read(char *buffer, std::uint64_t requested) {
        std::size_t written = 0;
        while (requested && position < size) {
            if (position < init.size()) {
                const auto count = std::min<std::uint64_t>(requested, init.size() - position);
                std::memcpy(buffer + written, init.data() + position, count);
                position += count; written += count; requested -= count;
            } else if (position >= media_end) {
                const auto at = position - media_end;
                const auto count = std::min<std::uint64_t>(requested, index.size() - at);
                std::memcpy(buffer + written, index.data() + at, count);
                position += count; written += count; requested -= count;
            } else {
                if (!producer || position < chunk_offset) {
                    producer = std::make_unique<Producer>(path, selected);
                    chunk_offset = 0;
                    chunk.clear();
                }
                while (position >= chunk_offset + chunk.size()) {
                    chunk_offset += chunk.size();
                    auto next = producer->next();
                    if (!next) throw std::runtime_error("indexed media changed");
                    chunk = std::move(next->first);
                }
                const auto at = position - chunk_offset;
                const auto count = std::min<std::uint64_t>(requested, chunk.size() - at);
                std::memcpy(buffer + written, chunk.data() + at, count);
                position += count; written += count; requested -= count;
            }
        }
        return static_cast<std::int64_t>(written);
    }
    std::int64_t seek(std::int64_t offset) {
        if (offset < 0 || static_cast<std::uint64_t>(offset) > size) return MPV_ERROR_GENERIC;
        position = static_cast<std::uint64_t>(offset);
        return offset;
    }
    std::int64_t length() const { return static_cast<std::int64_t>(size); }
private:
    std::filesystem::path path;
    tlvdemux::plugins::RecordingEntry selected;
    Bytes init, index, chunk;
    std::unique_ptr<Producer> producer;
    std::uint64_t position = 0, size = 0, media_end = 0, chunk_offset = 0;
};

std::int64_t read(void *cookie, char *buffer, std::uint64_t size) {
    try { return static_cast<Recording *>(cookie)->read(buffer, size); }
    catch (const std::exception &) { return MPV_ERROR_GENERIC; }
}
std::int64_t seek(void *cookie, std::int64_t offset) {
    return static_cast<Recording *>(cookie)->seek(offset);
}
std::int64_t length(void *cookie) { return static_cast<Recording *>(cookie)->length(); }
void close(void *cookie) { delete static_cast<Recording *>(cookie); }
int open(void *, char *uri, mpv_stream_cb_info *info) {
    try {
        auto path = std::string(uri).substr(sizeof("tlv://") - 1);
#ifdef _WIN32
        if (path.size() >= 3 && path[0] == '/' && path[2] == ':' &&
            ((path[1] >= 'A' && path[1] <= 'Z') || (path[1] >= 'a' && path[1] <= 'z')))
            path.erase(0, 1);
#endif
        info->cookie = new Recording(std::filesystem::path(std::u8string(path.begin(), path.end())));
        info->read_fn = read;
        info->seek_fn = seek;
        info->size_fn = length;
        info->close_fn = close;
        return 0;
    } catch (const std::exception &) { return MPV_ERROR_LOADING_FAILED; }
}
} // namespace

extern "C" MPV_EXPORT int mpv_open_cplugin(mpv_handle *handle) {
    if (mpv_stream_cb_add_ro(handle, "tlv", nullptr, open) < 0) return -1;
    while (mpv_wait_event(handle, -1)->event_id != MPV_EVENT_SHUTDOWN) {}
    return 0;
}
