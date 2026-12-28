# Compiles the pure C++20 DSP static library, standalone voice-transducer binary, and deterministic/CoreAudio test executables.

CXX ?= clang++
PREFIX ?= /usr/local
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -MMD -MP -Isrc
DSP_CXXFLAGS := $(CXXFLAGS) -fPIC
FRAMEWORKS := -framework CoreAudio -framework AudioUnit -framework AudioToolbox -framework CoreFoundation -framework CoreMIDI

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
	src/dsp/transducer_engine.cpp \
	src/dsp/wav_io.cpp \
	src/dsp/vt_c_api.cpp

DSP_OBJS := $(patsubst src/dsp/%.cpp,$(DSP_BUILD)/%.o,$(DSP_SRCS))
LIBDSP := $(BUILD_DIR)/libdsp.a

AUDIO_SRCS := \
	src/audio/device_registry.cpp \
	src/audio/midi_io.cpp \
	src/audio/auhal_engine.cpp

AUDIO_OBJS := $(patsubst src/audio/%.cpp,$(AUDIO_BUILD)/%.o,$(AUDIO_SRCS))
MAIN_OBJ := $(BUILD_DIR)/main.o

PURE_DSP_TESTS := \
	$(TEST_BUILD)/test_causality_and_latency \
	$(TEST_BUILD)/test_percussion_path \
	$(TEST_BUILD)/test_tonal_path \
	$(TEST_BUILD)/test_safety_and_bounds \
	$(TEST_BUILD)/test_challenger_regressions \
	$(TEST_BUILD)/test_features_and_c_api

AUDIO_TESTS := \
	$(TEST_BUILD)/test_streaming_and_cli

ALL_TESTS := $(PURE_DSP_TESTS) $(AUDIO_TESTS)

DEPS := $(DSP_OBJS:.o=.d) $(AUDIO_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) \
	$(addsuffix .d,$(ALL_TESTS))

.PHONY: all libdsp.a test test-dsp install uninstall clean

all: voice-transducer

libdsp.a: $(LIBDSP)

$(LIBDSP): $(DSP_OBJS)
	@mkdir -p $(dir $@)
	ar rcs $@ $^

$(DSP_BUILD)/%.o: src/dsp/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(DSP_CXXFLAGS) -c $< -o $@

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

test-dsp: $(PURE_DSP_TESTS)
	@set -e; \
	for t in $(PURE_DSP_TESTS); do \
		echo "=== $$t ==="; \
		$$t; \
	done

test: voice-transducer $(ALL_TESTS)
	@set -e; \
	for t in $(ALL_TESTS); do \
		echo "=== $$t ==="; \
		$$t; \
	done

install: voice-transducer $(LIBDSP)
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/include/voice_transducer/dsp
	install -m 755 voice-transducer $(DESTDIR)$(PREFIX)/bin/voice-transducer
	install -m 644 $(LIBDSP) $(DESTDIR)$(PREFIX)/lib/libdsp.a
	install -m 644 src/dsp/*.h src/dsp/*.hpp $(DESTDIR)$(PREFIX)/include/voice_transducer/dsp/

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/voice-transducer $(DESTDIR)$(PREFIX)/lib/libdsp.a
	rm -rf $(DESTDIR)$(PREFIX)/include/voice_transducer

clean:
	rm -rf $(BUILD_DIR) voice-transducer

-include $(DEPS)
