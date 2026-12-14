#include "rythmo/shot_detector.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rythmo {

ShotCutAnalyzer::ShotCutAnalyzer(int fps, ShotSensitivity sensitivity, const Timecode& video_start)
    : fps_(std::max(1, fps)),
      sensitivity_(sensitivity),
      video_start_(video_start),
      min_gap_frames_(std::max(6, fps_ / 3)) {
    switch (sensitivity_) {
    case ShotSensitivity::Conservative:
        min_score_ = 0.235f;
        strong_score_ = 0.40f;
        prominence_ratio_ = 2.45f;
        break;
    case ShotSensitivity::Studio:
        min_score_ = 0.175f;
        strong_score_ = 0.33f;
        prominence_ratio_ = 2.10f;
        break;
    case ShotSensitivity::High:
        min_score_ = 0.130f;
        strong_score_ = 0.27f;
        prominence_ratio_ = 1.80f;
        break;
    }
    partial_frame_.reserve(kFrameBytes);
    prev_pixels_.resize(kFrameBytes, 0);
    history_.reserve(256);
}

float ShotCutAnalyzer::histogram_l1(const std::array<float, 32>& a, const std::array<float, 32>& b) noexcept {
    float sum = 0.0f;
    for (std::size_t i = 0; i < 32; ++i) {
        sum += std::fabs(a[i] - b[i]);
    }
    // L1 distance between two normalized histograms lies in [0, 2]; scale to [0, 1].
    return 0.5f * sum;
}

float ShotCutAnalyzer::trimmed_grid_sad(const std::uint8_t* prev, const std::uint8_t* cur) noexcept {
    // 8x8 spatial grid over 160x90 (each cell is 20x11 pixels; bottom 2 rows included in last row).
    std::array<float, 64> cells{};
    for (int gy = 0; gy < 8; ++gy) {
        const int y0 = (gy * kFrameHeight) / 8;
        const int y1 = ((gy + 1) * kFrameHeight) / 8;
        for (int gx = 0; gx < 8; ++gx) {
            const int x0 = (gx * kFrameWidth) / 8;
            const int x1 = ((gx + 1) * kFrameWidth) / 8;
            std::uint32_t sad = 0;
            std::uint32_t count = 0;
            for (int y = y0; y < y1; ++y) {
                const std::size_t row = static_cast<std::size_t>(y) * kFrameWidth;
                for (int x = x0; x < x1; ++x) {
                    const int d = static_cast<int>(cur[row + x]) - static_cast<int>(prev[row + x]);
                    sad += static_cast<std::uint32_t>(d < 0 ? -d : d);
                }
                count += static_cast<std::uint32_t>(x1 - x0);
            }
            cells[static_cast<std::size_t>(gy * 8 + gx)] =
                count > 0 ? static_cast<float>(sad) / (static_cast<float>(count) * 255.0f) : 0.0f;
        }
    }
    // Average the quietest 75% (48 of 64) spatial cells so localized foreground motion is ignored.
    std::nth_element(cells.begin(), cells.begin() + 48, cells.end());
    float acc = 0.0f;
    for (std::size_t i = 0; i < 48; ++i) acc += cells[i];
    return acc / 48.0f;
}

void ShotCutAnalyzer::feed_bytes(const std::uint8_t* data, std::size_t size) {
    if (!data || size == 0) return;
    std::size_t offset = 0;
    if (!partial_frame_.empty()) {
        const std::size_t needed = kFrameBytes - partial_frame_.size();
        const std::size_t take = std::min(needed, size);
        partial_frame_.insert(partial_frame_.end(), data, data + take);
        offset += take;
        if (partial_frame_.size() == kFrameBytes) {
            process_frame(partial_frame_.data());
            partial_frame_.clear();
        }
    }
    while (size - offset >= kFrameBytes) {
        process_frame(data + offset);
        offset += kFrameBytes;
    }
    if (offset < size) {
        partial_frame_.insert(partial_frame_.end(), data + offset, data + size);
    }
}

void ShotCutAnalyzer::process_frame(const std::uint8_t* pixels) {
    FrameFeatures feat;
    feat.index = frame_index_;

    std::array<std::uint32_t, 32> counts{};
    std::uint64_t luma_sum = 0;
    for (std::size_t i = 0; i < kFrameBytes; ++i) {
        const std::uint8_t v = pixels[i];
        counts[v >> 3] += 1;
        luma_sum += v;
    }
    constexpr float inv_pixels = 1.0f / static_cast<float>(kFrameBytes);
    for (std::size_t b = 0; b < 32; ++b) {
        feat.hist[b] = static_cast<float>(counts[b]) * inv_pixels;
    }
    feat.mean_luma = static_cast<float>(luma_sum) * (inv_pixels / 255.0f);

    if (frame_index_ > 0 && !history_.empty()) {
        const float hist_diff = histogram_l1(history_.back().hist, feat.hist);
        const float grid_diff = trimmed_grid_sad(prev_pixels_.data(), pixels);
        feat.score = 0.56f * hist_diff + 0.44f * grid_diff;
    } else {
        feat.score = 0.0f;
    }

    std::memcpy(prev_pixels_.data(), pixels, kFrameBytes);
    history_.push_back(feat);
    ++frame_index_;

    evaluate_pending(false);

    // Compact sliding buffer periodically to keep O(1) memory (~16 KB) even on 3-hour movies
    if (evaluated_cursor_ > 64 && history_.size() > 96) {
        const std::size_t drop = evaluated_cursor_ - 16;
        history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(drop));
        evaluated_cursor_ -= drop;
    }
}

void ShotCutAnalyzer::evaluate_pending(bool flush_all) {
    const std::size_t lookahead = flush_all ? 0 : 6;
    while (evaluated_cursor_ + lookahead < history_.size()) {
        const std::size_t i = evaluated_cursor_++;
        const auto& cur = history_[i];
        if (cur.index <= 1 || cur.score < min_score_) continue;

        // Must be a local peak vs immediate neighbors (avoids mid-dissolve / mid-pan triggers)
        if (i > 0 && cur.score < history_[i - 1].score) continue;
        if (i + 1 < history_.size() && cur.score < history_[i + 1].score) continue;

        // Compute local baseline median over [i - 6 .. i + 6] excluding [i - 1 .. i + 1]
        std::array<float, 12> neighbors{};
        std::size_t n_count = 0;
        const std::size_t w_start = (i > 6) ? (i - 6) : 1;
        const std::size_t w_end = std::min(history_.size() - 1, i + 6);
        for (std::size_t k = w_start; k <= w_end && n_count < neighbors.size(); ++k) {
            if (k + 1 >= i && k <= i + 1) continue;
            neighbors[n_count++] = history_[k].score;
        }
        float baseline = 0.02f;
        if (n_count > 0) {
            std::nth_element(neighbors.begin(), neighbors.begin() + static_cast<std::ptrdiff_t>(n_count / 2),
                             neighbors.begin() + static_cast<std::ptrdiff_t>(n_count));
            baseline = std::max(0.018f, neighbors[n_count / 2]);
        }

        const float luma_jump = (i > 0) ? std::fabs(cur.mean_luma - history_[i - 1].mean_luma) : 0.0f;
        const bool hard_black_or_flash_cut = (cur.score >= strong_score_ && luma_jump >= 0.16f);
        if (!hard_black_or_flash_cut && cur.score < strong_score_ && cur.score < prominence_ratio_ * baseline) {
            continue;
        }

        // Anti-flash / anti-strobe check:
        // 1) Forward check: 1..3 frames later the scene rebounds to the pre-cut histogram (flash onset).
        // 2) Backward check: current frame rebounds to the histogram from 2..4 frames ago after a spike (flash exit).
        if (i > 0) {
            const auto& before = history_[i - 1];
            const float cut_hist_diff = histogram_l1(before.hist, cur.hist);
            bool transient_flash = false;
            for (std::size_t step = 1; step <= 3 && (i + step) < history_.size(); ++step) {
                const float rebound_diff = histogram_l1(before.hist, history_[i + step].hist);
                if (rebound_diff < 0.36f * cut_hist_diff && rebound_diff < 0.13f) {
                    transient_flash = true;
                    break;
                }
            }
            if (!transient_flash) {
                for (std::size_t back = 2; back <= 4 && i >= back; ++back) {
                    const float pre_flash_to_cur = histogram_l1(history_[i - back].hist, cur.hist);
                    const float pre_flash_to_spike = histogram_l1(history_[i - back].hist, before.hist);
                    if (pre_flash_to_spike > 0.22f && pre_flash_to_cur < 0.36f * pre_flash_to_spike && pre_flash_to_cur < 0.13f) {
                        transient_flash = true;
                        break;
                    }
                }
            }
            if (transient_flash) continue;
        }

        // Refractory spacing: keep strongest cut within min_gap_frames_
        if (cur.index - last_emitted_cut_ < min_gap_frames_) {
            if (!cuts_.empty() && cur.score > last_emitted_score_) {
                cuts_.back() = cur.index;
                last_emitted_cut_ = cur.index;
                last_emitted_score_ = cur.score;
            }
            continue;
        }

        cuts_.push_back(cur.index);
        last_emitted_cut_ = cur.index;
        last_emitted_score_ = cur.score;
    }
}

void ShotCutAnalyzer::finish() {
    partial_frame_.clear();
    evaluate_pending(true);
}

std::vector<Timecode> ShotCutAnalyzer::cut_timecodes() const {
    const std::int64_t base = video_start_.to_frames(fps_);
    std::vector<Timecode> out;
    out.reserve(cuts_.size());
    for (const std::int64_t offset : cuts_) {
        if (offset > 0) {
            out.push_back(Timecode::from_frames(base + offset, fps_));
        }
    }
    return out;
}

} // namespace rythmo
