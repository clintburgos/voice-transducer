#ifndef VOICE_TRANSDUCER_C_API_H
#define VOICE_TRANSDUCER_C_API_H
/* Provides a stable versioned extern "C" ABI over libdsp for embedding TransducerEngine in C, Rust, Python, JACK, or VST3/AU hosts. */

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) || defined(__CYGWIN__)
  #if defined(VT_BUILDING_SHARED)
    #define VT_API __declspec(dllexport)
  #elif defined(VT_USING_SHARED)
    #define VT_API __declspec(dllimport)
  #else
    #define VT_API
  #endif
#elif defined(__GNUC__) || defined(__clang__)
  #define VT_API __attribute__((visibility("default")))
#else
  #define VT_API
#endif

#define VT_API_VERSION 2
#define VT_VERSION_STRING "1.1.0"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vt_engine vt_engine_t;

typedef struct vt_config {
    uint32_t struct_size;       /* Set to sizeof(vt_config_t) by vt_default_config */
    float sample_rate;
    float dry_mix;
    float input_gain;
    float output_trim;
    float noise_gate_db;
    float wind_hpf_hz;
    float tonal_enter_db;
    float tonal_exit_db;
    float perc_thresh_scale;
    float kick_thresh_scale;
    float snare_thresh_scale;
    float hat_thresh_scale;
    float perc_cooldown_ms;
    float voicing_d_prime_exit;
    int tonal_only;
    int perc_only;
    int allow_overlap;
    int breath_bypass;
    float min_f0_hz;
    float max_f0_hz;
    int voice_id;               /* 0=SawFormant, 1=SubBass, 2=WarmKeys, 3=Harmonic, 4=DroneOnly */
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
    int bypass_mode;            /* 0=Dry (post-gain/gate), 1=MuteWet */
    int perc_mute;
    int tonal_mute;
    float drone_ratio;          /* Companion drone interval ratio (1.5=Sa/Pa, 4/3=Sa/Ma); appended for ABI safety */
} vt_config_t;

typedef struct vt_features {
    int perc_triggered;
    int drum_class;             /* 0=None, 1=Kick, 2=Snare, 3=HiHat */
    float perc_velocity;
    int suppress_tonal;
    int voiced;
    int new_onset;
    float f0_hz;
    float f1_hz;
    float f2_hz;
    float env;
    float accent;
    float noisiness;
} vt_features_t;

typedef struct vt_stems {
    float kick_l, kick_r;
    float snare_l, snare_r;
    float hat_l, hat_r;
    float tonal_l, tonal_r;
    float dry_l, dry_r;
    float mix_l, mix_r;
} vt_stems_t;

typedef struct vt_safety_metrics {
    float peak_abs;
    float input_peak_abs;
    float max_gr_db;
    float gate_gain;
    uint64_t non_finite_count;
    uint64_t clipped_count;
} vt_safety_metrics_t;

VT_API const char* vt_version(void);
VT_API int vt_api_version(void);

VT_API size_t vt_preset_count(void);
VT_API const char* vt_preset_name(size_t index);
VT_API const char* vt_preset_description(size_t index);

VT_API void vt_default_config(vt_config_t* cfg);
VT_API int vt_apply_preset(const char* name, vt_config_t* cfg);

VT_API vt_engine_t* vt_create(const vt_config_t* cfg);
VT_API void vt_destroy(vt_engine_t* engine);
VT_API void vt_configure(vt_engine_t* engine, const vt_config_t* cfg);
VT_API void vt_reset(vt_engine_t* engine);

VT_API void vt_process_sample(vt_engine_t* engine, float mono_in, float* out_l, float* out_r);
VT_API void vt_process_sample_stems(vt_engine_t* engine, float mono_in, vt_stems_t* stems);
VT_API void vt_process_block_stems(vt_engine_t* engine, const float* mono_in, vt_stems_t* stems_out, size_t frames);
VT_API void vt_process_block(vt_engine_t* engine, const float* mono_in, float* stereo_interleaved_out, size_t frames);

/* Runtime setters (safe to call between blocks on the audio thread; no heap allocations). */
VT_API void vt_set_bypass(vt_engine_t* engine, int bypass);
VT_API void vt_set_bypass_mode(vt_engine_t* engine, int mode);
VT_API void vt_set_perc_mute(vt_engine_t* engine, int mute);
VT_API void vt_set_tonal_mute(vt_engine_t* engine, int mute);
VT_API void vt_set_dry_mix(vt_engine_t* engine, float dry_mix);
VT_API void vt_set_input_gain(vt_engine_t* engine, float gain_lin);
VT_API void vt_set_output_trim(vt_engine_t* engine, float trim_lin);
VT_API void vt_set_perc_level(vt_engine_t* engine, float level);
VT_API void vt_set_tonal_level(vt_engine_t* engine, float level);
VT_API void vt_set_sub_level(vt_engine_t* engine, float level);
VT_API void vt_set_voice(vt_engine_t* engine, int voice_id);
VT_API void vt_set_formant_shift(vt_engine_t* engine, float ratio);
VT_API void vt_set_resonator_q_scale(vt_engine_t* engine, float q_scale);
VT_API void vt_set_breath_bypass(vt_engine_t* engine, int enabled);
VT_API void vt_set_drone(vt_engine_t* engine, float drone_hz, float drone_level);
VT_API void vt_set_drone_ratio(vt_engine_t* engine, float drone_ratio);
VT_API void vt_set_perc_thresh(vt_engine_t* engine, float global_scale, float kick_scale, float snare_scale, float hat_scale);
VT_API void vt_set_drum_tuning(vt_engine_t* engine, float kick_hz, float kick_decay_ms, float snare_hz, float snare_decay_ms, float hat_decay_ms);

VT_API void vt_get_last_features(const vt_engine_t* engine, vt_features_t* out);
VT_API void vt_get_safety_metrics(const vt_engine_t* engine, vt_safety_metrics_t* out);

#ifdef __cplusplus
}
#endif

#endif /* VOICE_TRANSDUCER_C_API_H */
