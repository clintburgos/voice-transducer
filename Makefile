# Compiles the pure C++20 DSP static library, standalone voice-transducer binary, and deterministic/CoreAudio test executables.

CXX := clang++
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -MMD -MP -Isrc
FRAMEWORKS := -framework CoreAudio -framework AudioUnit -framework AudioToolbox -framework CoreFoundation

BUILD_DIR := build
DSP_BUILD := $(BUILD_DIR)/dsp
AUDIO_BUILD := $(BUILD_DIR)/audio
TEST_BUILD := $(BUILD_DIR)/tests

DSP_SRCS := \
	src/dsp/percussion_tracker.cpp \
	src/dsp/tonal_tracker.cpp \
	src/dsp/percussion_synth.cpp \
	src/dsp/tonal_synth.cpp \
	src/dsp/safety_mixer.cpp \
	src/dsp/transducer_engine.cpp

DSP_OBJS := $(patsubst src/dsp/%.cpp,$(DSP_BUILD)/%.o,$(DSP_SRCS))
LIBDSP := $(BUILD_DIR)/libdsp.a

AUDIO_SRCS := \
	src/audio/device_registry.cpp \
	src/audio/auhal_engine.cpp

AUDIO_OBJS := $(patsubst src/audio/%.cpp,$(AUDIO_BUILD)/%.o,$(AUDIO_SRCS))
MAIN_OBJ := $(BUILD_DIR)/main.o

PURE_DSP_TESTS := \
	$(TEST_BUILD)/test_causality_and_latency \
	$(TEST_BUILD)/test_percussion_path \
	$(TEST_BUILD)/test_tonal_path \
	$(TEST_BUILD)/test_safety_and_bounds \
	$(TEST_BUILD)/test_challenger_regressions

AUDIO_TESTS := \
	$(TEST_BUILD)/test_streaming_and_cli

ALL_TESTS := $(PURE_DSP_TESTS) $(AUDIO_TESTS)

DEPS := $(DSP_OBJS:.o=.d) $(AUDIO_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) \
	$(addsuffix .d,$(ALL_TESTS))

.PHONY: all libdsp.a test clean

all: voice-transducer

libdsp.a: $(LIBDSP)

$(LIBDSP): $(DSP_OBJS)
	@mkdir -p $(dir $@)
	ar rcs $@ $^

$(DSP_BUILD)/%.o: src/dsp/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(AUDIO_BUILD)/%.o: src/audio/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(MAIN_OBJ): src/main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

voice-transducer: $(MAIN_OBJ) $(AUDIO_OBJS) $(LIBDSP)
	$(CXX) $(CXXFLAGS) $^ $(FRAMEWORKS) -o $@

$(PURE_DSP_TESTS): $(TEST_BUILD)/%: tests/%.cpp $(LIBDSP)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< $(LIBDSP) -o $@

$(TEST_BUILD)/test_streaming_and_cli: tests/test_streaming_and_cli.cpp $(AUDIO_BUILD)/device_registry.o $(LIBDSP)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< $(AUDIO_BUILD)/device_registry.o $(LIBDSP) $(FRAMEWORKS) -o $@

test: voice-transducer $(ALL_TESTS)
	@set -e; \
	for t in $(ALL_TESTS); do \
		echo "=== $$t ==="; \
		$$t; \
	done

clean:
	rm -rf $(BUILD_DIR) voice-transducer

-include $(DEPS)
