// Enumerates macOS CoreAudio devices by ID or substring name along with channel counts and supported sample rates.

#include "audio/device_registry.hpp"

#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <ostream>

namespace vt {
namespace {

AudioDeviceID get_default_device_id(AudioObjectPropertySelector selector) {
    AudioDeviceID device_id = kAudioObjectUnknown;
    UInt32 size = sizeof(device_id);
    AudioObjectPropertyAddress addr{
        selector,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, &device_id) != noErr) {
        return kAudioObjectUnknown;
    }
    return device_id;
}

std::string get_device_name(AudioDeviceID id) {
    CFStringRef cf_name = nullptr;
    UInt32 size = sizeof(cf_name);
    AudioObjectPropertyAddress addr{
        kAudioObjectPropertyName,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, &cf_name) != noErr || cf_name == nullptr) {
        return {};
    }

    const CFIndex len = CFStringGetLength(cf_name);
    const CFIndex max_utf8 = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
    std::string out(static_cast<size_t>(max_utf8), '\0');
    if (CFStringGetCString(cf_name, out.data(), max_utf8, kCFStringEncodingUTF8)) {
        out.resize(std::char_traits<char>::length(out.c_str()));
    } else {
        out.clear();
    }
    CFRelease(cf_name);
    return out;
}

uint32_t get_channel_count(AudioDeviceID id, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress addr{
        kAudioDevicePropertyStreamConfiguration,
        scope,
        kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(id, &addr, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList)) {
        return 0;
    }

    std::vector<uint8_t> storage(size, 0);
    auto* abl = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, abl) != noErr) {
        return 0;
    }

    uint32_t channels = 0;
    for (UInt32 i = 0; i < abl->mNumberBuffers; ++i) {
        channels += abl->mBuffers[i].mNumberChannels;
    }
    return channels;
}

double get_nominal_sample_rate(AudioDeviceID id) {
    Float64 sr = 0.0;
    UInt32 size = sizeof(sr);
    AudioObjectPropertyAddress addr{
        kAudioDevicePropertyNominalSampleRate,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, &sr) != noErr) {
        return 0.0;
    }
    return static_cast<double>(sr);
}

std::vector<double> get_available_sample_rates(AudioDeviceID id) {
    std::vector<double> rates;
    AudioObjectPropertyAddress addr{
        kAudioDevicePropertyAvailableNominalSampleRates,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(id, &addr, 0, nullptr, &size) != noErr || size == 0) {
        return rates;
    }

    const size_t count = size / sizeof(AudioValueRange);
    std::vector<AudioValueRange> ranges(count);
    if (AudioObjectGetPropertyData(id, &addr, 0, nullptr, &size, ranges.data()) != noErr) {
        return rates;
    }

    static constexpr double kStandardRates[] = {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};
    for (const auto& r : ranges) {
        if (r.mMinimum <= 0.0 || r.mMaximum < r.mMinimum) {
            continue;
        }
        if (std::abs(r.mMaximum - r.mMinimum) < 0.5) {
            rates.push_back(r.mMinimum);
        } else {
            rates.push_back(r.mMinimum);
            for (double std_sr : kStandardRates) {
                if (std_sr > r.mMinimum && std_sr < r.mMaximum) {
                    rates.push_back(std_sr);
                }
            }
            rates.push_back(r.mMaximum);
        }
    }

    std::sort(rates.begin(), rates.end());
    rates.erase(std::unique(rates.begin(), rates.end(), [](double a, double b) {
                    return std::abs(a - b) < 0.5;
                }),
                rates.end());
    return rates;
}

std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool is_all_digits(const std::string& s) {
    if (s.empty()) {
        return false;
    }
    return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

bool meets_requirements(const AudioDeviceInfo& d, bool require_input, bool require_output) {
    if (require_input && d.input_channels == 0) {
        return false;
    }
    if (require_output && d.output_channels == 0) {
        return false;
    }
    return true;
}

}  // namespace

std::vector<AudioDeviceInfo> enumerate_devices() {
    std::vector<AudioDeviceInfo> result;

    AudioObjectPropertyAddress addr{
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, nullptr, &size) != noErr || size == 0) {
        return result;
    }

    const size_t count = size / sizeof(AudioDeviceID);
    std::vector<AudioDeviceID> ids(count);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, nullptr, &size, ids.data()) != noErr) {
        return result;
    }

    const AudioDeviceID default_in = get_default_device_id(kAudioHardwarePropertyDefaultInputDevice);
    const AudioDeviceID default_out = get_default_device_id(kAudioHardwarePropertyDefaultOutputDevice);

    result.reserve(ids.size());
    for (AudioDeviceID id : ids) {
        if (id == kAudioObjectUnknown) {
            continue;
        }
        AudioDeviceInfo info;
        info.id = id;
        info.name = get_device_name(id);
        info.input_channels = get_channel_count(id, kAudioObjectPropertyScopeInput);
        info.output_channels = get_channel_count(id, kAudioObjectPropertyScopeOutput);
        info.nominal_sample_rate = get_nominal_sample_rate(id);
        info.available_sample_rates = get_available_sample_rates(id);
        info.is_default_input = (id == default_in);
        info.is_default_output = (id == default_out);
        result.push_back(std::move(info));
    }

    return result;
}

std::optional<AudioDeviceInfo> resolve_device(const std::vector<AudioDeviceInfo>& devices,
                                              const std::string& query,
                                              bool require_input,
                                              bool require_output) {
    std::vector<const AudioDeviceInfo*> candidates;
    candidates.reserve(devices.size());
    for (const auto& d : devices) {
        if (meets_requirements(d, require_input, require_output)) {
            candidates.push_back(&d);
        }
    }
    if (candidates.empty()) {
        return std::nullopt;
    }

    if (query.empty()) {
        if (require_input && !require_output) {
            for (const auto* c : candidates) {
                if (c->is_default_input) {
                    return *c;
                }
            }
        } else if (require_output && !require_input) {
            for (const auto* c : candidates) {
                if (c->is_default_output) {
                    return *c;
                }
            }
        } else if (require_input && require_output) {
            for (const auto* c : candidates) {
                if (c->is_default_input && c->is_default_output) {
                    return *c;
                }
            }
        } else {
            for (const auto* c : candidates) {
                if (c->is_default_input || c->is_default_output) {
                    return *c;
                }
            }
        }
        return *candidates.front();
    }

    if (is_all_digits(query)) {
        char* end = nullptr;
        const unsigned long parsed = std::strtoul(query.c_str(), &end, 10);
        if (end != nullptr && *end == '\0') {
            const AudioDeviceID target_id = static_cast<AudioDeviceID>(parsed);
            for (const auto* c : candidates) {
                if (c->id == target_id) {
                    return *c;
                }
            }
        }
    }

    for (const auto* c : candidates) {
        if (c->name == query) {
            return *c;
        }
    }

    const std::string query_lower = to_lower_ascii(query);
    for (const auto* c : candidates) {
        if (to_lower_ascii(c->name) == query_lower) {
            return *c;
        }
    }

    std::vector<const AudioDeviceInfo*> substr_matches;
    for (const auto* c : candidates) {
        if (to_lower_ascii(c->name).find(query_lower) != std::string::npos) {
            substr_matches.push_back(c);
        }
    }
    if (!substr_matches.empty()) {
        return *substr_matches.front();
    }

    return std::nullopt;
}

void print_device_list(const std::vector<AudioDeviceInfo>& devices, std::ostream& os) {
    for (const auto& d : devices) {
        os << '[' << d.id << "] " << d.name
           << " | in:" << d.input_channels
           << " out:" << d.output_channels
           << " | sr:";
        if (std::abs(d.nominal_sample_rate - std::round(d.nominal_sample_rate)) < 0.05) {
            os << static_cast<long long>(std::llround(d.nominal_sample_rate));
        } else {
            os << std::fixed << std::setprecision(1) << d.nominal_sample_rate;
        }
        os << "Hz";

        if (d.is_default_input && d.is_default_output) {
            os << " | default-in/out";
        } else if (d.is_default_input) {
            os << " | default-in";
        } else if (d.is_default_output) {
            os << " | default-out";
        }
        os << '\n';
    }
}

}  // namespace vt
