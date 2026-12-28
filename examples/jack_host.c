/* Minimal JACK / PipeWire (pw-jack) real-time host example wrapping libdsp via vt_c_api.h.
 *
 * Build on Linux (requires libjack-dev or pipewire-jack-audio-connection-kit-devel):
 *   make CXX=g++ libdsp.a
 *   cc -O2 -Isrc examples/jack_host.c build/libdsp.a -ljack -lstdc++ -lm -o jack_host
 *
 * Run under PipeWire:
 *   pw-jack ./jack_host bass-sub
 */

#include "dsp/vt_c_api.h"

#include <jack/jack.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit = 0;
static jack_port_t* g_in_port = NULL;
static jack_port_t* g_out_l = NULL;
static jack_port_t* g_out_r = NULL;
static vt_engine_t* g_engine = NULL;

static void on_sig(int sig) {
    (void)sig;
    g_quit = 1;
}

static int process_cb(jack_nframes_t nframes, void* arg) {
    (void)arg;
    const float* in = (const float*)jack_port_get_buffer(g_in_port, nframes);
    float* out_l = (float*)jack_port_get_buffer(g_out_l, nframes);
    float* out_r = (float*)jack_port_get_buffer(g_out_r, nframes);
    for (jack_nframes_t i = 0; i < nframes; ++i) {
        vt_process_sample(g_engine, in[i], &out_l[i], &out_r[i]);
    }
    return 0;
}

static void shutdown_cb(void* arg) {
    (void)arg;
    g_quit = 1;
}

int main(int argc, char* argv[]) {
    const char* preset = (argc > 1) ? argv[1] : "default";
    jack_status_t status = 0;
    jack_client_t* client = jack_client_open("voice-transducer", JackNullOption, &status);
    if (!client) {
        fprintf(stderr, "Failed to open JACK client (status=0x%x)\n", status);
        return 1;
    }

    vt_config_t cfg;
    vt_default_config(&cfg);
    cfg.sample_rate = (float)jack_get_sample_rate(client);
    if (!vt_apply_preset(preset, &cfg)) {
        fprintf(stderr, "Unknown preset '%s', using default.\n", preset);
    }
    g_engine = vt_create(&cfg);
    if (!g_engine) {
        jack_client_close(client);
        return 1;
    }

    g_in_port = jack_port_register(client, "in", JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
    g_out_l = jack_port_register(client, "out_L", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
    g_out_r = jack_port_register(client, "out_R", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
    if (!g_in_port || !g_out_l || !g_out_r) {
        fprintf(stderr, "Failed to register JACK ports\n");
        vt_destroy(g_engine);
        jack_client_close(client);
        return 1;
    }

    jack_set_process_callback(client, process_cb, NULL);
    jack_on_shutdown(client, shutdown_cb, NULL);

    if (jack_activate(client) != 0) {
        fprintf(stderr, "Failed to activate JACK client\n");
        vt_destroy(g_engine);
        jack_client_close(client);
        return 1;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    printf("JACK/PipeWire host running (preset='%s', sr=%.0f Hz). Ctrl+C to quit.\n",
           preset, cfg.sample_rate);
    while (!g_quit) {
        sleep(1);
    }

    jack_client_close(client);
    vt_destroy(g_engine);
    return 0;
}
