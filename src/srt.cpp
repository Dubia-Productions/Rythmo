#include "rythmo/srt.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace rythmo {
namespace {

void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

bool is_valid_utf8(std::string_view s) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(s.data());
    const std::size_t n = s.size();
    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = bytes[i];
        if (c < 0x80u) {
            ++i;
            continue;
        }
        std::size_t len = 0;
        std::uint32_t cp = 0;
        std::uint32_t min_cp = 0;
        if ((c & 0xE0u) == 0xC0u) {
            len = 2; cp = c & 0x1Fu; min_cp = 0x80u;
        } else if ((c & 0xF0u) == 0xE0u) {
            len = 3; cp = c & 0x0Fu; min_cp = 0x800u;
        } else if ((c & 0xF8u) == 0xF0u) {
            len = 4; cp = c & 0x07u; min_cp = 0x10000u;
        } else {
            return false;
        }
        if (i + len > n) return false;
        for (std::size_t j = 1; j < len; ++j) {
            if ((bytes[i + j] & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (bytes[i + j] & 0x3Fu);
        }
        if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
        i += len;
    }
    return true;
}

std::uint32_t cp1252_to_unicode(unsigned char b) {
    static constexpr std::uint16_t kTable[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
    };
    if (b >= 0x80u && b <= 0x9Fu) return kTable[b - 0x80u];
    return b;
}

std::string decode_utf16(std::string_view raw, bool big_endian) {
    std::string out;
    out.reserve(raw.size());
    const auto* p = reinterpret_cast<const unsigned char*>(raw.data());
    const std::size_t units = raw.size() / 2;
    for (std::size_t i = 0; i < units; ++i) {
        const std::uint16_t u = big_endian
            ? static_cast<std::uint16_t>((p[2 * i] << 8) | p[2 * i + 1])
            : static_cast<std::uint16_t>(p[2 * i] | (p[2 * i + 1] << 8));
        if (u >= 0xD800u && u <= 0xDBFFu && i + 1 < units) {
            const std::uint16_t u2 = big_endian
                ? static_cast<std::uint16_t>((p[2 * (i + 1)] << 8) | p[2 * (i + 1) + 1])
                : static_cast<std::uint16_t>(p[2 * (i + 1)] | (p[2 * (i + 1) + 1] << 8));
            if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                const std::uint32_t cp = 0x10000u + (((u - 0xD800u) << 10) | (u2 - 0xDC00u));
                append_utf8_codepoint(out, cp);
                ++i;
                continue;
            }
        }
        if (u != 0xFEFFu) append_utf8_codepoint(out, u);
    }
    return out;
}

std::string trim_spaces(std::string_view s) {
    std::size_t a = 0;
    while (a < s.size() && static_cast<unsigned char>(s[a]) <= 0x20u) ++a;
    std::size_t b = s.size();
    while (b > a && static_cast<unsigned char>(s[b - 1]) <= 0x20u) --b;
    return std::string(s.substr(a, b - a));
}

bool parse_srt_timestamp_ms(std::string_view token, std::int64_t& out_ms) {
    const std::string t = trim_spaces(token);
    if (t.empty()) return false;
    const char* p = t.data();
    const char* end = p + t.size();

    auto read_int = [&](int& val, int& digits) -> bool {
        digits = 0;
        val = 0;
        while (p < end && *p >= '0' && *p <= '9') {
            if (digits >= 4) return false;
            val = val * 10 + (*p - '0');
            ++p;
            ++digits;
        }
        return digits > 0;
    };

    int f1 = 0, d1 = 0, f2 = 0, d2 = 0, f3 = 0, d3 = 0;
    if (!read_int(f1, d1) || p >= end || *p != ':') return false;
    ++p;
    if (!read_int(f2, d2) || p >= end) return false;

    int hours = 0, minutes = 0, seconds = 0;
    if (*p == ':') {
        ++p;
        if (!read_int(f3, d3)) return false;
        hours = f1;
        minutes = f2;
        seconds = f3;
    } else {
        hours = 0;
        minutes = f1;
        seconds = f2;
    }

    int millis = 0;
    if (p < end && (*p == ',' || *p == '.')) {
        ++p;
        int frac = 0, fd = 0;
        if (!read_int(frac, fd)) return false;
        if (fd == 1) millis = frac * 100;
        else if (fd == 2) millis = frac * 10;
        else if (fd == 3) millis = frac;
        else millis = frac / 10;
    }
    // Ignore optional trailing WebVTT/SRT cue settings (e.g. "X1:100" or "align:center")
    while (p < end && !std::isspace(static_cast<unsigned char>(*p))) return false;

    if (minutes >= 60 || seconds >= 60) return false;
    out_ms = ((static_cast<std::int64_t>(hours) * 3600LL + minutes * 60LL + seconds) * 1000LL) + millis;
    return true;
}

bool parse_timing_line(std::string_view line, std::int64_t& start_ms, std::int64_t& end_ms) {
    const auto arrow = line.find("-->");
    if (arrow == std::string_view::npos) return false;
    const std::string_view left = line.substr(0, arrow);
    std::string_view right = line.substr(arrow + 3);
    // Strip trailing cue settings after the end timestamp
    std::size_t r_start = 0;
    while (r_start < right.size() && std::isspace(static_cast<unsigned char>(right[r_start]))) ++r_start;
    std::size_t r_end = r_start;
    while (r_end < right.size() && !std::isspace(static_cast<unsigned char>(right[r_end]))) ++r_end;
    right = right.substr(r_start, r_end - r_start);

    if (!parse_srt_timestamp_ms(left, start_ms)) return false;
    if (!parse_srt_timestamp_ms(right, end_ms)) return false;
    return end_ms >= start_ms;
}

std::string clean_subtitle_line(std::string_view raw) {
    std::string stripped;
    stripped.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size();) {
        // Strip ASS/SSA override blocks {\an8}, {\pos(...)}, etc.
        if (raw[i] == '{' && i + 1 < raw.size() && raw[i + 1] == '\\') {
            const auto close = raw.find('}', i + 2);
            if (close != std::string_view::npos) {
                i = close + 1;
                continue;
            }
        }
        // Strip HTML/SRT formatting tags <i>, </i>, <b>, <font ...>, <c.color>
        if (raw[i] == '<' && i + 1 < raw.size()) {
            const char next = raw[i + 1];
            if (std::isalpha(static_cast<unsigned char>(next)) || next == '/') {
                const auto close = raw.find('>', i + 2);
                if (close != std::string_view::npos && close - i <= 96) {
                    i = close + 1;
                    continue;
                }
            }
        }
        // Decode common HTML entities
        if (raw[i] == '&') {
            const auto semi = raw.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 10) {
                const std::string_view ent = raw.substr(i + 1, semi - i - 1);
                if (ent == "amp" || ent == "AMP") { stripped.push_back('&'); i = semi + 1; continue; }
                if (ent == "lt" || ent == "LT") { stripped.push_back('<'); i = semi + 1; continue; }
                if (ent == "gt" || ent == "GT") { stripped.push_back('>'); i = semi + 1; continue; }
                if (ent == "quot" || ent == "QUOT") { stripped.push_back('"'); i = semi + 1; continue; }
                if (ent == "apos" || ent == "#39" || ent == "#039") { stripped.push_back('\''); i = semi + 1; continue; }
                if (ent == "nbsp" || ent == "#160") { stripped.push_back(' '); i = semi + 1; continue; }
            }
        }
        stripped.push_back(raw[i]);
        ++i;
    }

    // Collapse consecutive spaces
    std::string out;
    out.reserve(stripped.size());
    bool prev_space = true;
    for (unsigned char c : stripped) {
        if (c <= 0x20u) {
            if (!prev_space) {
                out.push_back(' ');
                prev_space = true;
            }
        } else {
            out.push_back(static_cast<char>(c));
            prev_space = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

bool is_sequence_index_line(std::string_view s) {
    const std::string t = trim_spaces(s);
    if (t.empty()) return false;
    return std::all_of(t.begin(), t.end(), [](unsigned char c) { return c >= '0' && c <= '9'; });
}

} // namespace

std::string decode_subtitle_bytes(std::string_view raw_bytes) {
    if (raw_bytes.empty()) return {};
    const auto* b = reinterpret_cast<const unsigned char*>(raw_bytes.data());
    if (raw_bytes.size() >= 3 && b[0] == 0xEFu && b[1] == 0xBBu && b[2] == 0xBFu) {
        raw_bytes.remove_prefix(3);
        if (is_valid_utf8(raw_bytes)) return std::string(raw_bytes);
    }
    if (raw_bytes.size() >= 2 && b[0] == 0xFFu && b[1] == 0xFEu) {
        return decode_utf16(raw_bytes.substr(2), false);
    }
    if (raw_bytes.size() >= 2 && b[0] == 0xFEu && b[1] == 0xFFu) {
        return decode_utf16(raw_bytes.substr(2), true);
    }
    if (is_valid_utf8(raw_bytes)) {
        return std::string(raw_bytes);
    }
    // Windows-1252 / Latin-1 fallback for European SRT files
    std::string utf8;
    utf8.reserve(raw_bytes.size() + raw_bytes.size() / 4);
    for (unsigned char c : raw_bytes) {
        append_utf8_codepoint(utf8, cp1252_to_unicode(c));
    }
    return utf8;
}

std::vector<SrtCue> parse_srt(std::string_view raw_or_utf8_bytes) {
    const std::string decoded = decode_subtitle_bytes(raw_or_utf8_bytes);
    std::vector<std::string_view> lines;
    const std::string_view view(decoded);
    std::size_t pos = 0;
    while (pos <= view.size()) {
        const auto nl = view.find('\n', pos);
        std::string_view ln = (nl == std::string_view::npos) ? view.substr(pos) : view.substr(pos, nl - pos);
        if (!ln.empty() && ln.back() == '\r') ln.remove_suffix(1);
        lines.push_back(ln);
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }

    std::vector<SrtCue> cues;
    std::size_t i = 0;
    // Skip optional WEBVTT preamble
    if (i < lines.size() && trim_spaces(lines[i]).rfind("WEBVTT", 0) == 0) {
        ++i;
        while (i < lines.size() && !trim_spaces(lines[i]).empty()) ++i;
    }

    while (i < lines.size()) {
        while (i < lines.size() && trim_spaces(lines[i]).empty()) ++i;
        if (i >= lines.size()) break;

        std::int64_t start_ms = 0;
        std::int64_t end_ms = 0;
        if (!parse_timing_line(lines[i], start_ms, end_ms)) {
            if (is_sequence_index_line(lines[i]) && i + 1 < lines.size() &&
                parse_timing_line(lines[i + 1], start_ms, end_ms)) {
                i += 2;
            } else {
                ++i;
                continue;
            }
        } else {
            ++i;
        }

        std::vector<std::string> text_lines;
        while (i < lines.size()) {
            const std::string trimmed = trim_spaces(lines[i]);
            if (trimmed.empty()) {
                ++i;
                break;
            }
            // Guard against malformed SRTs missing a blank line before the next numbered cue
            std::int64_t peek_s = 0, peek_e = 0;
            if (is_sequence_index_line(lines[i]) && i + 1 < lines.size() &&
                parse_timing_line(lines[i + 1], peek_s, peek_e)) {
                break;
            }
            std::string cleaned = clean_subtitle_line(lines[i]);
            if (!cleaned.empty()) text_lines.push_back(std::move(cleaned));
            ++i;
        }

        if (text_lines.empty()) continue;

        // If a single line starts with "- " (not a dual-speaker turn), strip the lone leading dash
        if (text_lines.size() == 1 && text_lines[0].size() > 2 &&
            text_lines[0][0] == '-' && text_lines[0][1] == ' ') {
            text_lines[0].erase(0, 2);
        }

        std::string joined;
        for (std::size_t k = 0; k < text_lines.size(); ++k) {
            if (k > 0) joined.push_back(' ');
            joined += text_lines[k];
        }
        joined = trim_spaces(joined);
        if (joined.empty()) continue;

        if (end_ms <= start_ms) end_ms = start_ms + 500;
        cues.push_back({start_ms, end_ms, std::move(joined)});
    }

    std::stable_sort(cues.begin(), cues.end(), [](const SrtCue& a, const SrtCue& b) {
        return a.start_ms < b.start_ms;
    });
    return cues;
}

std::vector<SrtCue> load_srt_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Impossible d'ouvrir le fichier SRT : " + path.string());
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parse_srt(raw);
}

bool srt_uses_embedded_video_start(const std::vector<SrtCue>& cues, const Timecode& video_start, int fps) {
    if (cues.empty() || fps <= 0) return false;
    const std::int64_t start_frames = video_start.to_frames(fps);
    const std::int64_t start_ms = (start_frames * 1000LL) / fps;
    // Broadcast DetX projects commonly start at 01:00:00:00 (3,600,000 ms) or 10:00:00:00.
    if (start_ms < 55LL * 60LL * 1000LL) return false;
    return cues.front().start_ms >= (start_ms - 60000LL);
}

std::vector<SyncLineSpec> srt_cues_to_sync_lines(const std::vector<SrtCue>& cues,
                                                 const std::string& role_id,
                                                 int track,
                                                 int fps,
                                                 const Timecode& base_offset) {
    if (fps <= 0) throw std::invalid_argument("fps must be positive");
    if (cues.empty()) return {};

    const std::int64_t base_frames = base_offset.to_frames(fps);
    struct FrameCue {
        std::int64_t in_frame{};
        std::int64_t out_frame{};
        std::string text;
    };
    std::vector<FrameCue> converted;
    converted.reserve(cues.size());

    for (const auto& cue : cues) {
        if (cue.text.empty()) continue;
        const auto rel_in = static_cast<std::int64_t>(std::llround(static_cast<long double>(std::max<std::int64_t>(0, cue.start_ms)) * fps / 1000.0L));
        const auto rel_out = static_cast<std::int64_t>(std::llround(static_cast<long double>(std::max<std::int64_t>(cue.start_ms + 40, cue.end_ms)) * fps / 1000.0L));
        const std::int64_t in_f = std::max<std::int64_t>(0, base_frames + rel_in);
        const std::int64_t out_f = std::max<std::int64_t>(in_f + 2, base_frames + rel_out);
        converted.push_back({in_f, out_f, cue.text});
    }

    // Resolve overlaps between consecutive subtitles on the same track
    for (std::size_t i = 0; i + 1 < converted.size(); ++i) {
        auto& cur = converted[i];
        auto& nxt = converted[i + 1];
        if (cur.out_frame > nxt.in_frame) {
            if (nxt.in_frame >= cur.in_frame + 2) {
                cur.out_frame = nxt.in_frame;
            } else {
                nxt.in_frame = cur.in_frame + 2;
                if (nxt.out_frame < nxt.in_frame + 2) nxt.out_frame = nxt.in_frame + 2;
                cur.out_frame = nxt.in_frame;
            }
        }
    }

    std::vector<SyncLineSpec> out;
    out.reserve(converted.size());
    for (auto& item : converted) {
        if (item.out_frame <= item.in_frame) continue;
        SyncLineSpec spec;
        spec.role_id = role_id;
        spec.track = track;
        spec.segments.push_back({
            std::move(item.text),
            Timecode::from_frames(item.in_frame, fps),
            Timecode::from_frames(item.out_frame, fps)
        });
        out.push_back(std::move(spec));
    }
    return out;
}

} // namespace rythmo
