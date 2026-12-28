#pragma once
// Enumerates macOS CoreAudio devices by ID or substring name along with channel counts and supported sample rates.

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
};

std::vector<AudioDeviceInfo> enumerate_devices();

std::optional<AudioDeviceInfo> resolve_device(const std::vector<AudioDeviceInfo>& devices,
                                              const std::string& query,
                                              bool require_input,
                                              bool require_output);

void print_device_list(const std::vector<AudioDeviceInfo>& devices, std::ostream& os);

}  // namespace vt
