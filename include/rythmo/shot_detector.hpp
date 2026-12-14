#pragma once

#include "rythmo/detx.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rythmo {

enum class ShotSensitivity {
    Conservative,
    Studio,
    High
};

class ShotCutAnalyzer {
public:
    static constexpr int kFrameWidth = 160;
    static constexpr int kFrameHeight = 90;
    static constexpr std::size_t kFrameBytes = static_cast<std::size_t>(kFrameWidth * kFrameHeight);

    explicit ShotCutAnalyzer(int fps = 25,
                             ShotSensitivity sensitivity = ShotSensitivity::Studio,
                             const Timecode& video_start = {});

    void feed_bytes(const std::uint8_t* data, std::size_t size);
    void finish();

    std::int64_t processed_frames() const noexcept { return frame_index_; }
    const std::vector<std::int64_t>& cut_frame_offsets() const noexcept { return cuts_; }
    std::vector<Timecode> cut_timecodes() const;

private:
    struct FrameFeatures {
        std::int64_t index{};
        std::array<float, 32> hist{};
        float mean_luma{};
        float score{};
    };

    int fps_{25};
    ShotSensitivity sensitivity_{ShotSensitivity::Studio};
    Timecode video_start_{};
    int min_gap_frames_{8};
    float min_score_{0.18f};
    float strong_score_{0.34f};
    float prominence_ratio_{2.15f};

    std::vector<std::uint8_t> partial_frame_;
    std::vector<std::uint8_t> prev_pixels_;
    std::vector<FrameFeatures> history_;
    std::size_t evaluated_cursor_{};
    std::int64_t frame_index_{};
    std::int64_t last_emitted_cut_{-100000};
    float last_emitted_score_{};
    std::vector<std::int64_t> cuts_;

    void process_frame(const std::uint8_t* pixels);
    void evaluate_pending(bool flush_all);
    static float histogram_l1(const std::array<float, 32>& a, const std::array<float, 32>& b) noexcept;
    static float trimmed_grid_sad(const std::uint8_t* prev, const std::uint8_t* cur) noexcept;
};

} // namespace rythmo
