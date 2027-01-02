#include "commands.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <filesystem>
#include <iostream>
#include <unordered_map>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;
bool type_ok(unsigned t) { return t == 1 || t == 2 || t == 3 || t == 0xfe || t == 0xff; }
unsigned be16(const std::uint8_t* p) { return (unsigned(p[0]) << 8) | p[1]; }
void le32(std::ostream& out, std::uint32_t n) {
    for (int i = 0; i < 4; ++i) out.put(static_cast<char>(n >> (8 * i)));
}
void packet(std::ostream& out, const Bytes& p) {
    le32(out, 0); le32(out, 0); le32(out, p.size()); le32(out, p.size());
    out.write(reinterpret_cast<const char*>(p.data()), p.size());
}
struct Context { std::array<std::uint8_t, 42> header; };
void udp_checksum(Bytes& ip) {
    std::uint32_t sum = 0;
    auto add = [&sum](unsigned n) { sum += n; };
    for (std::size_t i = 8; i < 40; i += 2) add(be16(&ip[i]));
    const auto length = ip.size() - 40;
    add(static_cast<unsigned>(length >> 16)); add(static_cast<unsigned>(length & 0xffff)); add(17);
    for (std::size_t i = 40; i < ip.size(); i += 2)
        add((unsigned(ip[i]) << 8) | (i + 1 < ip.size() ? ip[i + 1] : 0));
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    auto checksum = static_cast<std::uint16_t>(~sum);
    if (checksum == 0) checksum = 0xffff;
    ip[46] = checksum >> 8; ip[47] = checksum & 0xff;
}
}

int tlvdemux_cli::run_pcap(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "usage: tlvdemux pcap INPUT.mmts OUTPUT.pcap\n";
        return 0;
    }
    if (argc != 3) { std::cerr << "usage: tlvdemux pcap INPUT.mmts OUTPUT.pcap\n"; return 2; }
    std::ifstream input(argv[1], std::ios::binary);
    if (!input) { std::cerr << "pcap: cannot open input\n"; return 1; }
    if (std::filesystem::exists(argv[2]) && std::filesystem::equivalent(argv[1], argv[2])) {
        std::cerr << "pcap: input and output are the same file\n"; return 1;
    }
    std::ofstream output(argv[2], std::ios::binary);
    if (!output) { std::cerr << "pcap: cannot open output\n"; return 1; }
    le32(output, 0xa1b2c3d4); output.put(2); output.put(0); output.put(4); output.put(0);
    le32(output, 0); le32(output, 0); le32(output, 65575); le32(output, 101);
    std::unordered_map<unsigned, Context> contexts;
    std::uint64_t emitted = 0, skipped = 0;
    Bytes buffer; std::array<char, 65536> chunk{}; bool sync = false;
    while (input) {
        input.read(chunk.data(), chunk.size());
        buffer.insert(buffer.end(), chunk.data(), chunk.data() + input.gcount());
        const bool eof = input.eof(); std::size_t pos = 0;
        while (buffer.size() - pos >= 4) {
            if (buffer[pos] != 0x7f || !type_ok(buffer[pos + 1])) { sync = false; ++pos; continue; }
            const auto size = be16(&buffer[pos + 2]); const auto end = pos + 4 + size;
            if (end > buffer.size()) { if (sync || !eof) break; ++pos; continue; }
            if (!sync && !(end == buffer.size() && eof)) {
                if (end + 4 > buffer.size()) break;
                if (buffer[end] != 0x7f || !type_ok(buffer[end + 1])) { ++pos; continue; }
            }
            sync = true; const auto type = buffer[pos + 1]; const auto* p = &buffer[pos + 4];
            if (type == 1 || type == 2) {
                packet(output, Bytes(p, p + size)); ++emitted;
            } else if (type == 3 && size >= 3) {
                const auto cid = be16(p) >> 4; const auto mode = p[2]; std::size_t start = 3;
                if (mode == 0x60 && size >= 45 && (p[3] >> 4) == 6 && p[7] == 17) {
                    Context c; std::copy_n(p + 3, 42, c.header.begin()); contexts[cid] = c; start = 45;
                } else if (mode != 0x61) {
                    if (mode == 0x60) contexts.erase(cid);
                    ++skipped; pos = end; continue;
                }
                const auto it = contexts.find(cid);
                if (it == contexts.end() || size - start > 65527) { ++skipped; pos = end; continue; }
                const auto& h = it->second.header; Bytes ip(48, 0);
                std::copy_n(h.begin(), 4, ip.begin()); ip[6] = h[4]; ip[7] = h[5];
                std::copy_n(h.begin() + 6, 32, ip.begin() + 8);
                std::copy_n(h.begin() + 38, 4, ip.begin() + 40);
                ip.insert(ip.end(), p + start, p + size);
                const auto len = ip.size() - 40; ip[4] = len >> 8; ip[5] = len & 255;
                ip[44] = len >> 8; ip[45] = len & 255; udp_checksum(ip);
                packet(output, ip); ++emitted;
            }
            pos = end;
        }
        buffer.erase(buffer.begin(), buffer.begin() + pos);
    }
    output.close();
    if (!input.eof() || !output) { std::cerr << "pcap: I/O error\n"; return 1; }
    std::cerr << "pcap: wrote " << emitted << " packets; skipped " << skipped << " compressed packets\n";
    return 0;
}
