#ifndef VOICE_TRANSDUCER_C_API_H
#define VOICE_TRANSDUCER_C_API_H
/* Provides a stable extern "C" ABI over libdsp for embedding TransducerEngine in C, Rust, Python, JACK, or VST3 hosts. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vt_engine vt_engine_t;

typedef struct vt_config {
    float sample_rate;
    float dry_mix;
    float input_gain;
    float noise_gate_db;
    float wind_hpf_hz;
    float tonal_enter_db;
    float tonal_exit_db;
    float perc_thresh_scale;
    int tonal_only;
    int perc_only;
    int allow_overlap;
    int breath_bypass;
    float min_f0_hz;
    float max_f0_hz;
    int voice_id;          /* 0=SawFormant, 1=SubBass, 2=WarmKeys, 3=Harmonic, 4=DroneOnly */
    float formant_shift;
    float resonator_q_scale;
    float breath_gain;
    float sub_level;
    float drone_hz;
    float drone_level;
    float kick_freq_hz;
    float kick_decay_ms;
    float snare_freq_hz;
    float snare_decay_ms;
    float hat_decay_ms;
    float perc_level;
    float tonal_level;
    int bypass;
} vt_config_t;

typedef struct vt_features {
    int perc_triggered;
    int drum_class;        /* 0=None, 1=Kick, 2=Snare, 3=HiHat */
    float perc_velocity;
    int voiced;
    float f0_hz;
    float f1_hz;
    float f2_hz;
    float env;
    float noisiness;
} vt_features_t;

typedef struct vt_safety_metrics {
    float peak_abs;
    uint64_t non_finite_count;
    uint64_t clipped_count;
} vt_safety_metrics_t;

void vt_default_config(vt_config_t* cfg);
int vt_apply_preset(const char* name, vt_config_t* cfg);

vt_engine_t* vt_create(const vt_config_t* cfg);
void vt_destroy(vt_engine_t* engine);
void vt_configure(vt_engine_t* engine, const vt_config_t* cfg);
void vt_reset(vt_engine_t* engine);

void vt_process_sample(vt_engine_t* engine, float mono_in, float* out_l, float* out_r);
void vt_process_block(vt_engine_t* engine, const float* mono_in, float* stereo_interleaved_out, size_t frames);

void vt_get_last_features(const vt_engine_t* engine, vt_features_t* out);
void vt_get_safety_metrics(const vt_engine_t* engine, vt_safety_metrics_t* out);

#ifdef __cplusplus
}
#endif

#endif /* VOICE_TRANSDUCER_C_API_H */
