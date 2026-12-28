/* Minimal cross-platform C embedding example for libdsp.a (PipeWire/JACK, WASAPI, Rust FFI, or plugin hosts).
 *
 * Build on macOS: cc -O2 -Isrc examples/c_api_embed.c build/libdsp.a -lc++ -lm -o c_api_embed
 * Build on Linux: cc -O2 -Isrc examples/c_api_embed.c build/libdsp.a -lstdc++ -lm -o c_api_embed
 */

#include "dsp/vt_c_api.h"

#include <stdio.h>

int main(void) {
    printf("voice-transducer %s (C API v%d, %zu presets)\n",
           vt_version(), vt_api_version(), vt_preset_count());

    vt_config_t cfg;
    vt_default_config(&cfg);
    cfg.sample_rate = 48000.0f;
    if (!vt_apply_preset("bass-sub", &cfg)) {
        return 1;
    }

    vt_engine_t* engine = vt_create(&cfg);
    if (!engine) {
        return 1;
    }

    vt_set_perc_level(engine, 0.9f);
    vt_set_tonal_level(engine, 1.0f);

    float mono_in[64] = {0};
    float stereo_out[128] = {0};
    vt_process_block(engine, mono_in, stereo_out, 64);

    vt_stems_t stems;
    vt_process_sample_stems(engine, 0.0f, &stems);

    vt_features_t feat;
    vt_safety_metrics_t safety;
    vt_get_last_features(engine, &feat);
    vt_get_safety_metrics(engine, &safety);
    printf("ok: peak=%.4f gr=%.2fdB non_finite=%llu f0=%.1f\n",
           safety.peak_abs,
           safety.max_gr_db,
           (unsigned long long)safety.non_finite_count,
           feat.f0_hz);

    vt_destroy(engine);
    return 0;
}
