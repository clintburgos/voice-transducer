#ifndef VT_HOST_SHIM_H
#define VT_HOST_SHIM_H
/* Exposes a thin C bridge over AuhalEngine, CoreMIDI, device registry, calibration, profiles, and WAV recording for the native SwiftUI app. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vt_host vt_host_t;

typedef struct vt_device_info {
    uint32_t id;
    char name[128];
    uint32_t input_channels;
    uint32_t output_channels;
    double nominal_sr;
    int is_default_input;
    int is_default_output;
    int is_bluetooth;
    int is_built_in_speakers;
    int is_built_in_mic;
} vt_device_info_t;

typedef struct vt_name_entry {
    char name[128];
} vt_name_entry_t;

typedef struct vt_host_start_opts {
    uint32_t in_device_id;
    uint32_t out_device_id;
    uint32_t aux_device_id;        /* 0 = none */
    int no_primary_out;
    uint32_t in_channel_1based;    /* 0 = mono average */
    uint32_t out_channel_1based;   /* 1..N = starting stereo pair */
    uint32_t buffer_frames;        /* 32..512 */
    double sample_rate;            /* 0 = follow clock */
    int stems_mode;
    int stem_layout;               /* 0=stereo12, 1=mono6, 2=compact4, 3=stereo8, 4=stereo6_3to8 */
    uint32_t stem_start_ch_1based; /* 1..N */
    int require_headphones;
    int start_bypassed;
    const char* preset_name;
    const char* record_wav_path;   /* NULL/empty = no recording */
    const char* midi_out_target;   /* NULL/empty = off, "virtual" or substr */
    const char* midi_in_target;    /* NULL/empty = off, "all" or substr */
    uint32_t midi_in_ch;           /* 0=all, 1..16 */
    uint32_t midi_drum_ch;         /* 1..16 (0=default 1) */
    uint32_t midi_tonal_ch;        /* 1..16 (0=default 1) */
    uint32_t midi_kick_note;       /* 1..127 (0=default 36) */
    uint32_t midi_snare_note;      /* 1..127 (0=default 38) */
    uint32_t midi_hat_note;        /* 1..127 (0=default 42) */
    float midi_retrigger_st;       /* 0.5..12.0 (0=default 2.0) */
    uint32_t bypass_cc;            /* 0..127 (default 64) */
    int bypass_cc_toggle;          /* 1=toggle, 0=hold */
    uint32_t bypass_note;          /* >=128=off, 0..127=Note-On footswitch toggle */
    uint32_t dry_cc;               /* default 1 */
    uint32_t perc_mute_cc;         /* default 65 */
    uint32_t tonal_mute_cc;        /* default 66 */
    uint32_t sub_cc;               /* default 74 */
    uint32_t kick_hz_cc;           /* >=128=off */
    uint32_t kick_decay_cc;        /* >=128=off */
    uint32_t snare_hz_cc;          /* >=128=off */
    uint32_t snare_decay_cc;       /* >=128=off */
    uint32_t hat_decay_cc;         /* >=128=off */
} vt_host_start_opts_t;

typedef struct vt_host_stats {
    int running;
    int device_lost;
    int sr_changed;
    int clock_mismatch;
    int bypass;
    int active_preset_idx;
    float in_db;
    float in_raw_peak_db;
    float in_peak_db;
    float out_db;
    float out_peak_db;
    float gr_db;
    float gate_gain;
    float f0_hz;
    float f1_hz;
    float f2_hz;
    int voiced;
    uint64_t kick_count;
    uint64_t snare_count;
    uint64_t hat_count;
    uint64_t recorded_frames;
    double engine_sr;
    uint32_t actual_frames;
    char midi_status[64];
} vt_host_stats_t;

typedef struct vt_host_config {
    int voice_id;
    int bypass;
    int bypass_mode;
    int perc_mute;
    int tonal_mute;
    int tonal_only;
    int perc_only;
    int breath_bypass;
    int allow_overlap;
    float input_gain_db;
    float output_trim_db;
    float noise_gate_db;
    float wind_hpf_hz;
    float min_f0_hz;
    float max_f0_hz;
    float voicing_d_prime;
    float breath_gain;
    float dry_mix;
    float sub_level;
    float perc_level;
    float tonal_level;
    float perc_thresh;
    float kick_thresh;
    float snare_thresh;
    float hat_thresh;
    float perc_cooldown_ms;
    float tonal_thresh_db;
    float formant_shift_st;
    float resonator_q;
    float drone_hz;
    float drone_level;
    float drone_ratio;
    float kick_hz;
    float kick_decay_ms;
    float snare_hz;
    float snare_decay_ms;
    float hat_decay_ms;
} vt_host_config_t;

typedef struct vt_profile_state {
    char in_name[128];
    char out_name[128];
    char aux_name[128];
    char preset_name[64];
    char midi_out[128];
    char midi_in[128];
    uint32_t in_ch;
    uint32_t out_ch;
    uint32_t stem_start_ch;
    int stem_layout;
    int stems_mode;
    int no_primary_out;
    uint32_t buffer_frames;
    double sample_rate;
    int require_headphones;
    int start_bypassed;
    uint32_t midi_in_ch;
    uint32_t midi_drum_ch;
    uint32_t midi_tonal_ch;
    uint32_t midi_kick_note;
    uint32_t midi_snare_note;
    uint32_t midi_hat_note;
    float midi_retrigger_st;
    uint32_t bypass_cc;
    int bypass_cc_toggle;
    uint32_t bypass_note;
    uint32_t dry_cc;
    uint32_t perc_mute_cc;
    uint32_t tonal_mute_cc;
    uint32_t sub_cc;
    uint32_t kick_hz_cc;
    uint32_t kick_decay_cc;
    uint32_t snare_hz_cc;
    uint32_t snare_decay_cc;
    uint32_t hat_decay_cc;
    vt_host_config_t dsp;
} vt_profile_state_t;

const char* vt_host_version(void);

vt_host_t* vt_host_create(void);
void vt_host_destroy(vt_host_t* host);

size_t vt_host_list_devices(vt_device_info_t* out, size_t max_count);
size_t vt_host_list_midi_sources(vt_name_entry_t* out, size_t max_count);
size_t vt_host_list_midi_destinations(vt_name_entry_t* out, size_t max_count);
size_t vt_host_preset_count(void);
const char* vt_host_preset_name(size_t index);
const char* vt_host_preset_desc(size_t index);

int vt_host_start(vt_host_t* host, const vt_host_start_opts_t* opts, char* err_buf, size_t err_cap);
void vt_host_stop(vt_host_t* host);
void vt_host_poll(vt_host_t* host); /* Drains recording & MIDI rings off the audio thread */
void vt_host_get_stats(const vt_host_t* host, vt_host_stats_t* out);

int vt_host_start_recording(vt_host_t* host, const char* path, char* err_buf, size_t err_cap);
void vt_host_stop_recording(vt_host_t* host);
int vt_host_is_recording(const vt_host_t* host);

void vt_host_apply_preset(vt_host_t* host, const char* name);
void vt_host_get_active_config(const vt_host_t* host, vt_host_config_t* out);
void vt_host_set_voice(vt_host_t* host, int voice_id);
void vt_host_set_bypass(vt_host_t* host, int bypass);
void vt_host_set_bypass_mode(vt_host_t* host, int mode);
void vt_host_set_perc_mute(vt_host_t* host, int mute);
void vt_host_set_tonal_mute(vt_host_t* host, int mute);
void vt_host_set_tonal_only(vt_host_t* host, int on);
void vt_host_set_perc_only(vt_host_t* host, int on);
void vt_host_set_breath_bypass(vt_host_t* host, int on);
void vt_host_set_allow_overlap(vt_host_t* host, int on);
void vt_host_set_input_gain_db(vt_host_t* host, float db);
void vt_host_set_output_trim_db(vt_host_t* host, float db);
void vt_host_set_noise_gate_db(vt_host_t* host, float db);
void vt_host_set_wind_hpf_hz(vt_host_t* host, float hz);
void vt_host_set_f0_range(vt_host_t* host, float min_hz, float max_hz);
void vt_host_set_voicing_d_prime(vt_host_t* host, float d_prime_exit);
void vt_host_set_breath_gain(vt_host_t* host, float gain);
void vt_host_set_dry_mix(vt_host_t* host, float mix);
void vt_host_set_sub_level(vt_host_t* host, float level);
void vt_host_set_perc_level(vt_host_t* host, float level);
void vt_host_set_tonal_level(vt_host_t* host, float level);
void vt_host_set_perc_thresh(vt_host_t* host, float scale);
void vt_host_set_band_thresh(vt_host_t* host, float global_s, float kick_s, float snare_s, float hat_s, float cooldown_ms);
void vt_host_set_tonal_thresh_db(vt_host_t* host, float enter_db);
void vt_host_set_formant_shift_st(vt_host_t* host, float semitones);
void vt_host_set_resonator_q(vt_host_t* host, float q_scale);
void vt_host_set_drone(vt_host_t* host, float hz, float level);
void vt_host_set_drone_full(vt_host_t* host, float hz, float level, float ratio);
void vt_host_set_drum_tuning(vt_host_t* host, float kick_hz, float kick_decay_ms,
                             float snare_hz, float snare_decay_ms, float hat_decay_ms);

int vt_host_calibrate_room(uint32_t in_device_id,
                           uint32_t out_device_id,
                           uint32_t in_ch_1based,
                           float seconds,
                           float input_gain_db,
                           float* out_gate_db,
                           float* out_hpf_hz,
                           float* out_thresh_db,
                           float* out_perc_thresh,
                           char* err_buf,
                           size_t err_cap);

size_t vt_host_list_profiles(vt_name_entry_t* out, size_t max_count);
int vt_host_save_profile(const char* name, const vt_profile_state_t* state, char* err_buf, size_t err_cap);
int vt_host_load_profile(const char* name, vt_profile_state_t* state, char* err_buf, size_t err_cap);

#ifdef __cplusplus
}
#endif

#endif /* VT_HOST_SHIM_H */