#pragma once
// Enumerates macOS CoreAudio devices by ID or unique name/substring along with transport safety flags and sample rates.

#include <CoreAudio/CoreAudio.h>

#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace vt {

struct AudioDeviceInfo {
    AudioDeviceID id = 0;
    std::string name;
    uint32_t input_channels = 0;
    uint32_t output_channels = 0;
    double nominal_sample_rate = 0.0;
    std::vector<double> available_sample_rates;
    bool is_default_input = false;
    bool is_default_output = false;
    uint32_t transport_type = 0;
    bool is_bluetooth = false;
    bool is_built_in_speakers = false;
    bool is_built_in_mic = false;
};

struct DeviceResolveResult {
    std::optional<AudioDeviceInfo> device;
    bool ambiguous = false;
    std::vector<AudioDeviceInfo> matches;
};

std::vector<AudioDeviceInfo> enumerate_devices();

DeviceResolveResult resolve_device_checked(const std::vector<AudioDeviceInfo>& devices,
                                           const std::string& query,
                                           bool require_input,
                                           bool require_output,
                                           bool exact_only = false);

std::optional<AudioDeviceInfo> resolve_device(const std::vector<AudioDeviceInfo>& devices,
                                              const std::string& query,
                                              bool require_input,
                                              bool require_output);

void print_device_list(const std::vector<AudioDeviceInfo>& devices, std::ostream& os);
void print_device_list_json(const std::vector<AudioDeviceInfo>& devices, std::ostream& os);

}  // namespace vt
