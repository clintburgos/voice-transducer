#ifndef VT_HOST_SHIM_H
#define VT_HOST_SHIM_H
/* Exposes a thin C bridge over AuhalEngine, device registry, presets, and WAV recording for the native SwiftUI app. */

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

typedef struct vt_host_start_opts {
    uint32_t in_device_id;
    uint32_t out_device_id;
    uint32_t aux_device_id;     /* 0 = none */
    int no_primary_out;
    uint32_t in_channel_1based; /* 0 = mono average */
    uint32_t buffer_frames;     /* 32..512 */
    double sample_rate;         /* 0 = follow clock */
    int stems_mode;
    int require_headphones;
    const char* preset_name;
    const char* record_wav_path; /* NULL/empty = no recording */
} vt_host_start_opts_t;

typedef struct vt_host_stats {
    int running;
    int device_lost;
    int clock_mismatch;
    float in_db;
    float in_peak_db;
    float out_db;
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
} vt_host_stats_t;

vt_host_t* vt_host_create(void);
void vt_host_destroy(vt_host_t* host);

size_t vt_host_list_devices(vt_device_info_t* out, size_t max_count);
size_t vt_host_preset_count(void);
const char* vt_host_preset_name(size_t index);
const char* vt_host_preset_desc(size_t index);

int vt_host_start(vt_host_t* host, const vt_host_start_opts_t* opts, char* err_buf, size_t err_cap);
void vt_host_stop(vt_host_t* host);
void vt_host_poll(vt_host_t* host); /* Drains recording ring off the audio thread */
void vt_host_get_stats(const vt_host_t* host, vt_host_stats_t* out);

int vt_host_start_recording(vt_host_t* host, const char* path, char* err_buf, size_t err_cap);
void vt_host_stop_recording(vt_host_t* host);
int vt_host_is_recording(const vt_host_t* host);

typedef struct vt_host_config {
    int voice_id;
    int bypass;
    int bypass_mode;
    int perc_mute;
    int tonal_mute;
    int breath_bypass;
    int allow_overlap;
    float input_gain_db;
    float dry_mix;
    float sub_level;
    float perc_level;
    float tonal_level;
    float perc_thresh;
    float tonal_thresh_db;
    float formant_shift_st;
    float resonator_q;
    float drone_hz;
    float drone_level;
} vt_host_config_t;

void vt_host_apply_preset(vt_host_t* host, const char* name);
void vt_host_get_active_config(const vt_host_t* host, vt_host_config_t* out);
void vt_host_set_voice(vt_host_t* host, int voice_id);
void vt_host_set_bypass(vt_host_t* host, int bypass);
void vt_host_set_bypass_mode(vt_host_t* host, int mode);
void vt_host_set_perc_mute(vt_host_t* host, int mute);
void vt_host_set_tonal_mute(vt_host_t* host, int mute);
void vt_host_set_breath_bypass(vt_host_t* host, int on);
void vt_host_set_allow_overlap(vt_host_t* host, int on);
void vt_host_set_input_gain_db(vt_host_t* host, float db);
void vt_host_set_dry_mix(vt_host_t* host, float mix);
void vt_host_set_sub_level(vt_host_t* host, float level);
void vt_host_set_perc_level(vt_host_t* host, float level);
void vt_host_set_tonal_level(vt_host_t* host, float level);
void vt_host_set_perc_thresh(vt_host_t* host, float scale);
void vt_host_set_tonal_thresh_db(vt_host_t* host, float enter_db);
void vt_host_set_formant_shift_st(vt_host_t* host, float semitones);
void vt_host_set_resonator_q(vt_host_t* host, float q_scale);
void vt_host_set_drone(vt_host_t* host, float hz, float level);

#ifdef __cplusplus
}
#endif

#endif /* VT_HOST_SHIM_H */
