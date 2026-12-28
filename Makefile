# Compiles the pure C++20 DSP static library, portable vt-offline CLI, macOS voice-transducer binary, and verification tests.

CXX ?= clang++
CC ?= cc
PREFIX ?= /usr/local
VT_VERSION := $(shell awk '/VT_VERSION_STRING/{gsub(/"/,"",$$3); print $$3}' src/dsp/vt_c_api.h)
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -MMD -MP -Isrc
DSP_CXXFLAGS := $(CXXFLAGS) -fPIC
FRAMEWORKS := -framework CoreAudio -framework AudioUnit -framework AudioToolbox -framework CoreFoundation -framework CoreMIDI

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  C_STDLIB := -lc++ -lm
else
  C_STDLIB := -lstdc++ -lm
endif

BUILD_DIR := build
DSP_BUILD := $(BUILD_DIR)/dsp
AUDIO_BUILD := $(BUILD_DIR)/audio
TEST_BUILD := $(BUILD_DIR)/tests
ASAN_BUILD := $(BUILD_DIR)/asan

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
OFFLINE_OBJ := $(BUILD_DIR)/offline_main.o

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

DEPS := $(DSP_OBJS:.o=.d) $(AUDIO_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) $(OFFLINE_OBJ:.o=.d) \
	$(addsuffix .d,$(ALL_TESTS))

.PHONY: all libdsp.a vt-offline c-example jack-host test test-dsp asan install install-dsp uninstall clean

all: voice-transducer vt-offline c-example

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

$(OFFLINE_OBJ): src/offline_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

vt-offline: $(OFFLINE_OBJ) $(LIBDSP)
	$(CXX) $(CXXFLAGS) $^ -o $@

voice-transducer: $(MAIN_OBJ) $(AUDIO_OBJS) $(LIBDSP)
	$(CXX) $(CXXFLAGS) $^ $(FRAMEWORKS) -o $@

c-example: $(BUILD_DIR)/c_api_embed

$(BUILD_DIR)/c_api_embed: examples/c_api_embed.c $(LIBDSP)
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra -Werror -Isrc $< $(LIBDSP) $(C_STDLIB) -o $@

jack-host: $(BUILD_DIR)/jack_host

$(BUILD_DIR)/jack_host: examples/jack_host.c $(LIBDSP)
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra -Werror -Isrc $< $(LIBDSP) -ljack $(C_STDLIB) -o $@

$(PURE_DSP_TESTS): $(TEST_BUILD)/%: tests/%.cpp $(LIBDSP)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< $(LIBDSP) -o $@

$(TEST_BUILD)/test_streaming_and_cli: tests/test_streaming_and_cli.cpp $(AUDIO_BUILD)/device_registry.o $(LIBDSP)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< $(AUDIO_BUILD)/device_registry.o $(LIBDSP) $(FRAMEWORKS) -o $@

test-dsp: $(PURE_DSP_TESTS) vt-offline $(BUILD_DIR)/c_api_embed
	@set -e; \
	for t in $(PURE_DSP_TESTS); do \
		echo "=== $$t ==="; \
		$$t; \
	done; \
	echo "=== $(BUILD_DIR)/c_api_embed ==="; \
	$(BUILD_DIR)/c_api_embed

test: voice-transducer vt-offline $(BUILD_DIR)/c_api_embed $(ALL_TESTS)
	@set -e; \
	for t in $(ALL_TESTS); do \
		echo "=== $$t ==="; \
		$$t; \
	done; \
	echo "=== $(BUILD_DIR)/c_api_embed ==="; \
	$(BUILD_DIR)/c_api_embed

asan:
	@mkdir -p $(ASAN_BUILD)
	$(CXX) -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -Isrc \
		$(DSP_SRCS) tests/test_features_and_c_api.cpp -o $(ASAN_BUILD)/test_features_asan
	$(ASAN_BUILD)/test_features_asan
	$(CXX) -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -Isrc \
		$(DSP_SRCS) tests/test_safety_and_bounds.cpp -o $(ASAN_BUILD)/test_safety_asan
	$(ASAN_BUILD)/test_safety_asan
	$(CXX) -std=c++20 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -Isrc \
		$(DSP_SRCS) tests/test_challenger_regressions.cpp -o $(ASAN_BUILD)/test_regressions_asan
	$(ASAN_BUILD)/test_regressions_asan

install-dsp: $(LIBDSP) vt-offline
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/lib/pkgconfig $(DESTDIR)$(PREFIX)/include/voice_transducer/dsp
	install -m 755 vt-offline $(DESTDIR)$(PREFIX)/bin/vt-offline
	install -m 644 $(LIBDSP) $(DESTDIR)$(PREFIX)/lib/libdsp.a
	install -m 644 src/dsp/*.h src/dsp/*.hpp $(DESTDIR)$(PREFIX)/include/voice_transducer/dsp/
	sed -e "s|@CMAKE_INSTALL_PREFIX@|$(PREFIX)|g" \
	    -e "s|@PROJECT_VERSION@|$(VT_VERSION)|g" \
	    -e "s|@VT_PC_STDLIB@|$(firstword $(C_STDLIB))|g" \
	    packaging/cmake/voice-transducer.pc.in > $(DESTDIR)$(PREFIX)/lib/pkgconfig/voice-transducer.pc

install: voice-transducer install-dsp
	install -m 755 voice-transducer $(DESTDIR)$(PREFIX)/bin/voice-transducer

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/voice-transducer $(DESTDIR)$(PREFIX)/bin/vt-offline \
	      $(DESTDIR)$(PREFIX)/lib/libdsp.a $(DESTDIR)$(PREFIX)/lib/pkgconfig/voice-transducer.pc
	rm -rf $(DESTDIR)$(PREFIX)/include/voice_transducer

clean:
	rm -rf $(BUILD_DIR) voice-transducer vt-offline

-include $(DEPS)
