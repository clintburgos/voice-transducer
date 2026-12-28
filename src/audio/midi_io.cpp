// Provides zero-dependency macOS CoreMIDI output (drum notes, tonal pitch/CC) and input CC callbacks off the audio thread.

#include "audio/midi_io.hpp"

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cctype>

namespace vt {
namespace {

std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

std::string get_endpoint_name(MIDIEndpointRef ep) {
    CFStringRef name = nullptr;
    if (MIDIObjectGetStringProperty(ep, kMIDIPropertyDisplayName, &name) != noErr || name == nullptr) {
        if (MIDIObjectGetStringProperty(ep, kMIDIPropertyName, &name) != noErr || name == nullptr) {
            return {};
        }
    }
    const CFIndex len = CFStringGetLength(name);
    const CFIndex max_utf8 = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<size_t>(max_utf8), '\0');
    if (CFStringGetCString(name, out.data(), max_utf8, kCFStringEncodingUTF8)) {
        out.resize(std::char_traits<char>::length(out.c_str()));
    } else {
        out.clear();
    }
    CFRelease(name);
    return out;
}

uint8_t encode_status(const MidiEvent& ev) {
    const uint8_t ch = ev.channel & 0x0Fu;
    switch (ev.type) {
        case MidiEventType::NoteOn:        return static_cast<uint8_t>(0x90u | ch);
        case MidiEventType::NoteOff:       return static_cast<uint8_t>(0x80u | ch);
        case MidiEventType::ControlChange: return static_cast<uint8_t>(0xB0u | ch);
        case MidiEventType::PitchBend:     return static_cast<uint8_t>(0xE0u | ch);
    }
    return static_cast<uint8_t>(0xB0u | ch);
}

}  // namespace

MidiIo::~MidiIo() {
    stop();
}

std::vector<std::string> MidiIo::list_destinations() {
    std::vector<std::string> out;
    const ItemCount n = MIDIGetNumberOfDestinations();
    out.reserve(n);
    for (ItemCount i = 0; i < n; ++i) {
        out.push_back(get_endpoint_name(MIDIGetDestination(i)));
    }
    return out;
}

std::vector<std::string> MidiIo::list_sources() {
    std::vector<std::string> out;
    const ItemCount n = MIDIGetNumberOfSources();
    out.reserve(n);
    for (ItemCount i = 0; i < n; ++i) {
        out.push_back(get_endpoint_name(MIDIGetSource(i)));
    }
    return out;
}

bool MidiIo::start_output(const std::string& target, std::string& err_msg) {
    if (client_ == 0) {
        if (MIDIClientCreate(CFSTR("voice-transducer"), nullptr, nullptr, &client_) != noErr) {
            err_msg = "Failed to create CoreMIDI client";
            return false;
        }
    }

    const std::string key = to_lower_ascii(target);
    if (key.empty() || key == "virtual") {
        if (MIDISourceCreate(client_, CFSTR("voice-transducer"), &virtual_src_) != noErr) {
            err_msg = "Failed to create CoreMIDI virtual source 'voice-transducer'";
            return false;
        }
        use_virtual_ = true;
        return true;
    }

    const ItemCount n = MIDIGetNumberOfDestinations();
    MIDIEndpointRef found = 0;
    for (ItemCount i = 0; i < n; ++i) {
        const MIDIEndpointRef ep = MIDIGetDestination(i);
        if (to_lower_ascii(get_endpoint_name(ep)).find(key) != std::string::npos) {
            found = ep;
            break;
        }
    }
    if (found == 0) {
        err_msg = "No CoreMIDI destination matching '" + target + "'";
        return false;
    }
    if (MIDIOutputPortCreate(client_, CFSTR("vt-out"), &out_port_) != noErr) {
        err_msg = "Failed to create CoreMIDI output port";
        return false;
    }
    dest_ = found;
    use_virtual_ = false;
    return true;
}

bool MidiIo::start_input(const std::string& source_query, CcCallback on_cc, std::string& err_msg,
                         ProgramCallback on_program,
                         NoteCallback on_note_on) {
    if (client_ == 0) {
        if (MIDIClientCreate(CFSTR("voice-transducer"), nullptr, nullptr, &client_) != noErr) {
            err_msg = "Failed to create CoreMIDI client";
            return false;
        }
    }
    on_cc_ = std::move(on_cc);
    on_program_ = std::move(on_program);
    on_note_on_ = std::move(on_note_on);
    if (MIDIInputPortCreate(client_, CFSTR("vt-in"), &MidiIo::read_proc, this, &in_port_) != noErr) {
        err_msg = "Failed to create CoreMIDI input port";
        return false;
    }

    const std::string key = to_lower_ascii(source_query);
    const ItemCount n = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < n; ++i) {
        const MIDIEndpointRef ep = MIDIGetSource(i);
        const std::string name = get_endpoint_name(ep);
        if (key.empty() || key == "all" || to_lower_ascii(name).find(key) != std::string::npos) {
            if (MIDIPortConnectSource(in_port_, ep, nullptr) == noErr) {
                connected_sources_.push_back(ep);
            }
        }
    }
    if (!key.empty() && key != "all" && connected_sources_.empty()) {
        err_msg = "No CoreMIDI input source matching '" + source_query + "'";
        return false;
    }
    return true;
}

void MidiIo::stop() {
    if (in_port_ != 0) {
        for (MIDIEndpointRef ep : connected_sources_) {
            MIDIPortDisconnectSource(in_port_, ep);
        }
        connected_sources_.clear();
        MIDIPortDispose(in_port_);
        in_port_ = 0;
    }
    if (out_port_ != 0) {
        MIDIPortDispose(out_port_);
        out_port_ = 0;
    }
    if (virtual_src_ != 0) {
        MIDIEndpointDispose(virtual_src_);
        virtual_src_ = 0;
    }
    if (client_ != 0) {
        MIDIClientDispose(client_);
        client_ = 0;
    }
    dest_ = 0;
    use_virtual_ = false;
    on_cc_ = nullptr;
    on_program_ = nullptr;
    on_note_on_ = nullptr;
}

void MidiIo::send(const MidiEvent& ev) {
    send_batch(&ev, 1);
}

void MidiIo::send_batch(const MidiEvent* events, size_t count) {
    if (events == nullptr || count == 0 || (virtual_src_ == 0 && (out_port_ == 0 || dest_ == 0))) {
        return;
    }
    alignas(4) uint8_t buf[1024];
    auto* pkt_list = reinterpret_cast<MIDIPacketList*>(buf);
    MIDIPacket* pkt = MIDIPacketListInit(pkt_list);
    for (size_t i = 0; i < count; ++i) {
        const Byte msg[3] = {
            encode_status(events[i]),
            static_cast<Byte>(events[i].data1 & 0x7Fu),
            static_cast<Byte>(events[i].data2 & 0x7Fu)};
        pkt = MIDIPacketListAdd(pkt_list, sizeof(buf), pkt, 0, 3, msg);
        if (pkt == nullptr) {
            if (use_virtual_) {
                MIDIReceived(virtual_src_, pkt_list);
            } else {
                MIDISend(out_port_, dest_, pkt_list);
            }
            pkt = MIDIPacketListInit(pkt_list);
            pkt = MIDIPacketListAdd(pkt_list, sizeof(buf), pkt, 0, 3, msg);
        }
    }
    if (pkt != nullptr && pkt_list->numPackets > 0) {
        if (use_virtual_) {
            MIDIReceived(virtual_src_, pkt_list);
        } else {
            MIDISend(out_port_, dest_, pkt_list);
        }
    }
}

void MidiIo::read_proc(const MIDIPacketList* pktlist, void* read_proc_ref_con, void* /*src_conn_ref_con*/) {
    auto* self = static_cast<MidiIo*>(read_proc_ref_con);
    if (self == nullptr || pktlist == nullptr) {
        return;
    }
    const MIDIPacket* pkt = &pktlist->packet[0];
    for (UInt32 i = 0; i < pktlist->numPackets; ++i) {
        if (pkt->length >= 3 && (pkt->data[0] & 0xF0u) == 0xB0u && self->on_cc_) {
            const uint8_t ch = static_cast<uint8_t>(pkt->data[0] & 0x0Fu);
            const uint8_t cc = static_cast<uint8_t>(pkt->data[1] & 0x7Fu);
            const uint8_t val = static_cast<uint8_t>(pkt->data[2] & 0x7Fu);
            self->on_cc_(ch, cc, val);
        } else if (pkt->length >= 2 && (pkt->data[0] & 0xF0u) == 0xC0u && self->on_program_) {
            const uint8_t ch = static_cast<uint8_t>(pkt->data[0] & 0x0Fu);
            const uint8_t prog = static_cast<uint8_t>(pkt->data[1] & 0x7Fu);
            self->on_program_(ch, prog);
        } else if (pkt->length >= 3 && (pkt->data[0] & 0xF0u) == 0x90u && pkt->data[2] > 0 && self->on_note_on_) {
            const uint8_t ch = static_cast<uint8_t>(pkt->data[0] & 0x0Fu);
            const uint8_t note = static_cast<uint8_t>(pkt->data[1] & 0x7Fu);
            const uint8_t vel = static_cast<uint8_t>(pkt->data[2] & 0x7Fu);
            self->on_note_on_(ch, note, vel);
        }
        pkt = MIDIPacketNext(pkt);
    }
}

}  // namespace vt
