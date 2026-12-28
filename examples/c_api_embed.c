/* Minimal cross-platform C embedding example for libdsp.a (PipeWire/JACK, WASAPI, Rust FFI, or plugin hosts). */

#include "dsp/vt_c_api.h"

#include <stdio.h>

int main(void) {
    vt_config_t cfg;
    vt_default_config(&cfg);
    cfg.sample_rate = 48000.0f;
    vt_apply_preset("bass-sub", &cfg);

    vt_engine_t* engine = vt_create(&cfg);
    if (!engine) {
        return 1;
    }

    float mono_in[64] = {0};
    float stereo_out[128] = {0};
    vt_process_block(engine, mono_in, stereo_out, 64);

    vt_features_t feat;
    vt_safety_metrics_t safety;
    vt_get_last_features(engine, &feat);
    vt_get_safety_metrics(engine, &safety);
    printf("ok: peak=%.4f non_finite=%llu f0=%.1f\n",
           safety.peak_abs,
           (unsigned long long)safety.non_finite_count,
           feat.f0_hz);

    vt_destroy(engine);
    return 0;
}
