#pragma once
// Provides zero-dependency macOS CoreMIDI output (drum notes, tonal pitch/CC) and input CC callbacks off the audio thread.

#include <CoreMIDI/CoreMIDI.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace vt {

enum class MidiEventType : uint8_t {
    NoteOn = 0,
    NoteOff,
    ControlChange,
    PitchBend
};

struct MidiEvent {
    MidiEventType type = MidiEventType::NoteOn;
    uint8_t channel = 0;   // 0..15
    uint8_t data1 = 0;     // note/cc or bend LSB
    uint8_t data2 = 0;     // velocity/value or bend MSB
};

struct MidiOutConfig {
    std::string target;          // "virtual" or destination name substring
    uint8_t drum_channel = 0;    // 0..15 (CLI 1..16)
    uint8_t tonal_channel = 0;   // 0..15 (CLI 1..16)
    uint8_t kick_note = 36;
    uint8_t snare_note = 38;
    uint8_t hat_note = 42;
    float retrigger_semitones = 2.0f;  // 1.0 for chromatic retrigger, 2.0 default pitch-bend range
};

class MidiIo {
public:
    using CcCallback = std::function<void(uint8_t channel, uint8_t cc, uint8_t value)>;
    using ProgramCallback = std::function<void(uint8_t channel, uint8_t program)>;
    using NoteCallback = std::function<void(uint8_t channel, uint8_t note, uint8_t velocity)>;

    MidiIo() noexcept = default;
    ~MidiIo();

    MidiIo(const MidiIo&) = delete;
    MidiIo& operator=(const MidiIo&) = delete;

    bool start_output(const std::string& target, std::string& err_msg);
    bool start_input(const std::string& source_query, CcCallback on_cc, std::string& err_msg,
                     ProgramCallback on_program = nullptr,
                     NoteCallback on_note_on = nullptr);
    void stop();

    void send(const MidiEvent& ev);
    void send_batch(const MidiEvent* events, size_t count);

    static std::vector<std::string> list_destinations();
    static std::vector<std::string> list_sources();

private:
    static void read_proc(const MIDIPacketList* pktlist, void* read_proc_ref_con, void* src_conn_ref_con);

    MIDIClientRef client_ = 0;
    MIDIPortRef out_port_ = 0;
    MIDIEndpointRef virtual_src_ = 0;
    MIDIEndpointRef dest_ = 0;
    bool use_virtual_ = false;

    MIDIPortRef in_port_ = 0;
    std::vector<MIDIEndpointRef> connected_sources_;
    CcCallback on_cc_;
    ProgramCallback on_program_;
    NoteCallback on_note_on_;
};

}  // namespace vt
