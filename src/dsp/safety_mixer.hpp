#pragma once
// Sanitizes non-finite inputs, removes DC offset, applies a C1-continuous soft limiter into [-1.0, 1.0], and tracks peak/NaN diagnostics.

#include "dsp/types.hpp"

namespace vt {

class SafetyMixer {
public:
    SafetyMixer() noexcept = default;

    void reset() noexcept;
    void reset_metrics() noexcept;
    void set_output_trim(float trim_lin) noexcept;

    StereoSample process_sample(StereoSample perc,
                                StereoSample tonal,
                                float dry = 0.0f,
                                float dry_mix = 0.0f) noexcept;

    const SafetyMetrics& metrics() const noexcept { return metrics_; }
    float last_gr_db() const noexcept { return last_gr_db_; }

private:
    struct ChannelDcState {
        float x_prev = 0.0f;
        float y_prev = 0.0f;
    };

    float process_channel(float x, ChannelDcState& state) noexcept;

    ChannelDcState dc_l_{};
    ChannelDcState dc_r_{};
    SafetyMetrics metrics_{};
    float output_trim_ = 1.0f;
    float last_gr_db_ = 0.0f;
};

}  // namespace vt
