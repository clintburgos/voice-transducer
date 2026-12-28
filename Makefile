# Compiles the pure C++20 DSP static library, portable vt-offline CLI, VoiceTransducer.vst3, OS live host, and verification tests.

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  CXX ?= clang++
  C_STDLIB := -lc++ -lm
  DL_LIB :=
  FRAMEWORKS := -framework CoreAudio -framework AudioUnit -framework AudioToolbox -framework CoreFoundation -framework CoreMIDI
  VST3_BUNDLE_BIN := VoiceTransducer.vst3/Contents/MacOS/VoiceTransducer
  VST3_LDFLAGS := -bundle
else
  CXX ?= c++
  C_STDLIB := -lstdc++ -lm
  DL_LIB := -ldl
  FRAMEWORKS :=
  VST3_BUNDLE_BIN := VoiceTransducer.vst3/Contents/x86_64-linux/VoiceTransducer.so
  VST3_LDFLAGS := -shared
  HAVE_ALSA := $(shell pkg-config --exists alsa 2>/dev/null && echo 1 || (test -f /usr/include/alsa/asoundlib.h && echo 1 || echo 0))
  ALSA_CFLAGS := $(shell pkg-config --cflags alsa 2>/dev/null)
  ALSA_LIBS := $(shell pkg-config --libs alsa 2>/dev/null || echo -lasound)
endif
CC ?= cc
PREFIX ?= /usr/local
VT_VERSION := $(shell awk '/VT_VERSION_STRING/{gsub(/"/,"",$$3); print $$3}' src/dsp/vt_c_api.h)
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Werror -MMD -MP -Isrc
DSP_CXXFLAGS := $(CXXFLAGS) -fPIC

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
LIBDSP_CANON := $(BUILD_DIR)/libvoice_transducer_dsp.a
LIBDSP := $(BUILD_DIR)/libdsp.a
VST3_OBJ := $(BUILD_DIR)/vst3/vt_vst3_plugin.o
VST3_TARGET := $(BUILD_DIR)/$(VST3_BUNDLE_BIN)

AUDIO_SRCS := \
	src/audio/device_registry.cpp \
	src/audio/midi_io.cpp \
	src/audio/auhal_engine.cpp

AUDIO_OBJS := $(patsubst src/audio/%.cpp,$(AUDIO_BUILD)/%.o,$(AUDIO_SRCS))
MAIN_OBJ := $(BUILD_DIR)/main.o
OFFLINE_OBJ := $(BUILD_DIR)/offline_main.o
ALSA_OBJ := $(BUILD_DIR)/linux_alsa_main.o

PURE_DSP_TESTS := \
	$(TEST_BUILD)/test_causality_and_latency \
	$(TEST_BUILD)/test_percussion_path \
	$(TEST_BUILD)/test_tonal_path \
	$(TEST_BUILD)/test_safety_and_bounds \
	$(TEST_BUILD)/test_challenger_regressions \
	$(TEST_BUILD)/test_features_and_c_api

VST3_TEST := $(TEST_BUILD)/test_vst3_host
AUDIO_TESTS := $(TEST_BUILD)/test_streaming_and_cli

ifeq ($(UNAME_S),Darwin)
  ALL_TESTS := $(PURE_DSP_TESTS) $(VST3_TEST) $(AUDIO_TESTS)
  DEFAULT_TARGETS := voice-transducer vt-offline vst3 c-example
  INSTALL_LIVE := voice-transducer
else ifeq ($(HAVE_ALSA),1)
  ALL_TESTS := $(PURE_DSP_TESTS) $(VST3_TEST)
  DEFAULT_TARGETS := voice-transducer vt-offline vst3 c-example
  INSTALL_LIVE := voice-transducer
else
  ALL_TESTS := $(PURE_DSP_TESTS) $(VST3_TEST)
  DEFAULT_TARGETS := vt-offline vst3 c-example
  INSTALL_LIVE :=
endif

DEPS := $(DSP_OBJS:.o=.d) $(OFFLINE_OBJ:.o=.d) $(VST3_OBJ:.o=.d) $(addsuffix .d,$(PURE_DSP_TESTS)) $(VST3_TEST).d
ifeq ($(UNAME_S),Darwin)
  DEPS += $(AUDIO_OBJS:.o=.d) $(MAIN_OBJ:.o=.d) $(AUDIO_TESTS:=.d)
else ifeq ($(HAVE_ALSA),1)
  DEPS += $(ALSA_OBJ:.o=.d)
endif

.PHONY: all libdsp.a vt-offline vst3 c-example jack-host bundles test test-dsp asan install install-dsp uninstall clean

all: $(DEFAULT_TARGETS)

libdsp.a: $(LIBDSP_CANON) $(LIBDSP)

$(LIBDSP_CANON): $(DSP_OBJS)
	@mkdir -p $(dir $@)
	ar rcs $@ $^

$(LIBDSP): $(LIBDSP_CANON)
	cp -f $< $@

$(DSP_BUILD)/%.o: src/dsp/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(DSP_CXXFLAGS) -c $< -o $@

$(AUDIO_BUILD)/%.o: src/audio/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(MAIN_OBJ): src/main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(ALSA_OBJ): src/platform/linux_alsa_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $(ALSA_CFLAGS) -c $< -o $@

$(OFFLINE_OBJ): src/offline_main.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

vt-offline: $(OFFLINE_OBJ) $(LIBDSP_CANON)
	$(CXX) $(CXXFLAGS) $^ -o $@

ifeq ($(UNAME_S),Darwin)
voice-transducer: $(MAIN_OBJ) $(AUDIO_OBJS) $(LIBDSP_CANON)
	$(CXX) $(CXXFLAGS) $^ $(FRAMEWORKS) -o $@
else ifeq ($(HAVE_ALSA),1)
voice-transducer: $(ALSA_OBJ) $(LIBDSP_CANON)
	$(CXX) $(CXXFLAGS) $^ $(ALSA_LIBS) -lpthread -lm -o $@
endif

vst3: $(VST3_TARGET)

$(VST3_OBJ): src/vst3/vt_vst3_plugin.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(DSP_CXXFLAGS) -c $< -o $@

$(VST3_TARGET): $(VST3_OBJ) $(LIBDSP_CANON)
	@mkdir -p $(dir $@)
	$(CXX) $(DSP_CXXFLAGS) $(VST3_LDFLAGS) $(VST3_OBJ) $(LIBDSP_CANON) -o $@

c-example: $(BUILD_DIR)/c_api_embed

$(BUILD_DIR)/c_api_embed: examples/c_api_embed.c $(LIBDSP_CANON)
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra -Werror -Isrc $< $(LIBDSP_CANON) $(C_STDLIB) -o $@

jack-host: $(BUILD_DIR)/jack_host

$(BUILD_DIR)/jack_host: examples/jack_host.c $(LIBDSP_CANON)
	@mkdir -p $(dir $@)
	$(CC) -O2 -Wall -Wextra -Werror -Isrc $< $(LIBDSP_CANON) -ljack $(C_STDLIB) -o $@

$(PURE_DSP_TESTS): $(TEST_BUILD)/%: tests/%.cpp $(LIBDSP_CANON)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< $(LIBDSP_CANON) -o $@

$(VST3_TEST): tests/test_vst3_host.cpp $(VST3_TARGET)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) tests/test_vst3_host.cpp $(DL_LIB) -o $@

$(TEST_BUILD)/test_streaming_and_cli: tests/test_streaming_and_cli.cpp $(AUDIO_BUILD)/device_registry.o $(LIBDSP_CANON)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) $< $(AUDIO_BUILD)/device_registry.o $(LIBDSP_CANON) $(FRAMEWORKS) -o $@

bundles:
ifeq ($(UNAME_S),Darwin)
	chmod +x packaging/macos/*.sh
	./packaging/macos/build_app.sh dist/VoiceTransducer.app
	./packaging/macos/build_au.sh dist/VoiceTransducer.component
	./packaging/macos/build_vst3.sh dist/VoiceTransducer.vst3
	./packaging/macos/build_pkg.sh dist
else
	$(MAKE) vst3 vt-offline
endif

test-dsp: $(PURE_DSP_TESTS) $(VST3_TEST) vt-offline $(BUILD_DIR)/c_api_embed
	@set -e; \
	for t in $(PURE_DSP_TESTS); do \
		echo "=== $$t ==="; \
		$$t; \
	done; \
	echo "=== $(VST3_TEST) ==="; \
	$(VST3_TEST) $(VST3_TARGET); \
	echo "=== $(BUILD_DIR)/c_api_embed ==="; \
	$(BUILD_DIR)/c_api_embed

test: $(DEFAULT_TARGETS) $(ALL_TESTS)
	@set -e; \
	for t in $(PURE_DSP_TESTS); do \
		echo "=== $$t ==="; \
		$$t; \
	done; \
	echo "=== $(VST3_TEST) ==="; \
	$(VST3_TEST) $(VST3_TARGET); \
	if [ "$(UNAME_S)" = "Darwin" ]; then \
		echo "=== $(TEST_BUILD)/test_streaming_and_cli ==="; \
		$(TEST_BUILD)/test_streaming_and_cli; \
	fi; \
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

install-dsp: $(LIBDSP_CANON) $(LIBDSP) vt-offline
	install -d $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/lib/pkgconfig $(DESTDIR)$(PREFIX)/include/voice_transducer/dsp
	install -m 755 vt-offline $(DESTDIR)$(PREFIX)/bin/vt-offline
	install -m 644 $(LIBDSP_CANON) $(DESTDIR)$(PREFIX)/lib/libvoice_transducer_dsp.a
	install -m 644 $(LIBDSP) $(DESTDIR)$(PREFIX)/lib/libdsp.a
	install -m 644 src/dsp/*.h src/dsp/*.hpp $(DESTDIR)$(PREFIX)/include/voice_transducer/dsp/
	sed -e "s|@CMAKE_INSTALL_PREFIX@|$(PREFIX)|g" \
	    -e "s|@PROJECT_VERSION@|$(VT_VERSION)|g" \
	    -e "s|@VT_PC_STDLIB@|$(firstword $(C_STDLIB))|g" \
	    packaging/cmake/voice-transducer.pc.in > $(DESTDIR)$(PREFIX)/lib/pkgconfig/voice-transducer.pc

install: $(INSTALL_LIVE) install-dsp
	@if [ -n "$(INSTALL_LIVE)" ]; then \
		install -m 755 voice-transducer $(DESTDIR)$(PREFIX)/bin/voice-transducer; \
	fi

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/voice-transducer $(DESTDIR)$(PREFIX)/bin/vt-offline \
	      $(DESTDIR)$(PREFIX)/lib/libvoice_transducer_dsp.a $(DESTDIR)$(PREFIX)/lib/libdsp.a \
	      $(DESTDIR)$(PREFIX)/lib/pkgconfig/voice-transducer.pc
	rm -rf $(DESTDIR)$(PREFIX)/include/voice_transducer

clean:
	rm -rf $(BUILD_DIR) voice-transducer vt-offline

-include $(DEPS)
