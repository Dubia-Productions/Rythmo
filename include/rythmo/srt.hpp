#pragma once

#include "rythmo/detx.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace rythmo {

struct SrtCue {
    std::int64_t start_ms{};
    std::int64_t end_ms{};
    std::string text;
};

std::string decode_subtitle_bytes(std::string_view raw_bytes);
std::vector<SrtCue> parse_srt(std::string_view raw_or_utf8_bytes);
std::vector<SrtCue> load_srt_file(const std::filesystem::path& path);

// Returns true when `video_start` uses a broadcast hour offset (e.g. 01:00:00:00)
// and the SRT timestamps already include that same offset.
bool srt_uses_embedded_video_start(const std::vector<SrtCue>& cues, const Timecode& video_start, int fps);

std::vector<SyncLineSpec> srt_cues_to_sync_lines(const std::vector<SrtCue>& cues,
                                                 const std::string& role_id,
                                                 int track,
                                                 int fps,
                                                 const Timecode& base_offset);

} // namespace rythmo
