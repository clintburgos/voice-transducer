// Native macOS SwiftUI interface for voice-transducer owning microphone permissions directly with zero Terminal popups.

import AppKit
import AVFoundation
import SwiftUI

struct AudioDeviceItem: Identifiable, Hashable {
    let id: UInt32
    let name: String
    let inputChannels: UInt32
    let outputChannels: UInt32
    let nominalSR: Double
    let isDefaultInput: Bool
    let isDefaultOutput: Bool
    let isBluetooth: Bool
    let isBuiltInSpeakers: Bool
    let isBuiltInMic: Bool
}

struct PresetItem: Identifiable, Hashable {
    let id: Int
    let name: String
    let desc: String
}

final class EngineController: ObservableObject {
    private var host: OpaquePointer?
    private var timer: Timer?
    private var prevKick: UInt64 = 0
    private var prevSnare: UInt64 = 0
    private var prevHat: UInt64 = 0

    @Published var devices: [AudioDeviceItem] = []
    @Published var presets: [PresetItem] = []
    @Published var selectedInId: UInt32 = 0
    @Published var selectedOutId: UInt32 = 0
    @Published var selectedAuxId: UInt32 = 0
    @Published var selectedInCh: UInt32 = 0
    @Published var bufferFrames: UInt32 = 64
    @Published var sampleRateChoice: Double = 0  // 0 = Auto/Follow
    @Published var stemsMode: Bool = false
    @Published var requireHeadphones: Bool = true
    @Published var noPrimaryOut: Bool = false

    @Published var selectedPreset: String = "default"
    @Published var voiceId: Int = 0
    @Published var bypass: Bool = false
    @Published var muteWetBypass: Bool = false
    @Published var percMute: Bool = false
    @Published var tonalMute: Bool = false
    @Published var breathBypass: Bool = false
    @Published var allowOverlap: Bool = false

    @Published var inputGainDb: Float = 0.0
    @Published var dryMix: Float = 0.0
    @Published var subLevel: Float = 0.25
    @Published var percLevel: Float = 1.0
    @Published var tonalLevel: Float = 1.0
    @Published var percThresh: Float = 1.0
    @Published var tonalThreshDb: Float = -50.0
    @Published var formantShiftSt: Float = 0.0
    @Published var resonatorQ: Float = 1.0
    @Published var droneHz: Float = 130.81
    @Published var droneLevel: Float = 0.0

    @Published var running: Bool = false
    @Published var recording: Bool = false
    @Published var clockMismatch: Bool = false
    @Published var engineSr: Double = 48000
    @Published var statusText: String = "Ready"
    @Published var errorBanner: String = ""
    @Published var inDb: Float = -96
    @Published var outDb: Float = -96
    @Published var grDb: Float = 0
    @Published var f0Hz: Float = 0
    @Published var f1Hz: Float = 500
    @Published var f2Hz: Float = 1500
    @Published var voiced: Bool = false
    @Published var kickFlash: Bool = false
    @Published var snareFlash: Bool = false
    @Published var hatFlash: Bool = false
    @Published var recordedSec: Double = 0

    var inputDevices: [AudioDeviceItem] { devices.filter { $0.inputChannels > 0 } }
    var outputDevices: [AudioDeviceItem] { devices.filter { $0.outputChannels > 0 } }
    var currentIn: AudioDeviceItem? { devices.first { $0.id == selectedInId } }
    var currentOut: AudioDeviceItem? { devices.first { $0.id == selectedOutId } }
    var builtInMic: AudioDeviceItem? { devices.first { $0.isBuiltInMic } }

    var hasBluetoothWarning: Bool {
        (currentIn?.isBluetooth ?? false) || (!noPrimaryOut && (currentOut?.isBluetooth ?? false))
    }

    init() {
        host = vt_host_create()
        loadPresets()
        refreshDevices()
        timer = Timer.scheduledTimer(withTimeInterval: 0.05, repeats: true) { [weak self] _ in
            self?.tick()
        }
    }

    deinit {
        timer?.invalidate()
        if let h = host { vt_host_destroy(h) }
    }

    func loadPresets() {
        let count = Int(vt_host_preset_count())
        presets = (0..<count).map { i in
            let name = String(cString: vt_host_preset_name(i))
            let desc = String(cString: vt_host_preset_desc(i))
            return PresetItem(id: i, name: name, desc: desc)
        }
    }

    func refreshDevices() {
        var buf = [vt_device_info_t](repeating: vt_device_info_t(), count: 64)
        let n = Int(vt_host_list_devices(&buf, 64))
        devices = buf.prefix(n).map { d in
            var copy = d.name
            let nameStr = withUnsafeBytes(of: &copy) { raw -> String in
                let ptr = raw.baseAddress!.assumingMemoryBound(to: CChar.self)
                return String(cString: ptr)
            }
            return AudioDeviceItem(
                id: d.id, name: nameStr,
                inputChannels: d.input_channels, outputChannels: d.output_channels,
                nominalSR: d.nominal_sr,
                isDefaultInput: d.is_default_input != 0,
                isDefaultOutput: d.is_default_output != 0,
                isBluetooth: d.is_bluetooth != 0,
                isBuiltInSpeakers: d.is_built_in_speakers != 0,
                isBuiltInMic: d.is_built_in_mic != 0
            )
        }
        if !inputDevices.contains(where: { $0.id == selectedInId }) {
            selectedInId = inputDevices.first(where: { $0.isDefaultInput })?.id ?? inputDevices.first?.id ?? 0
        }
        if !outputDevices.contains(where: { $0.id == selectedOutId }) {
            selectedOutId = outputDevices.first(where: { $0.isDefaultOutput })?.id ?? outputDevices.first?.id ?? 0
        }
    }

    func switchToBuiltInMic() {
        if let mic = builtInMic {
            selectedInId = mic.id
            statusText = "Switched input to \(mic.name)"
        }
    }

    private var syncingFromHost = false

    func applyPreset(_ name: String) {
        selectedPreset = name
        if let h = host {
            vt_host_apply_preset(h, name)
            syncKnobsFromHost()
        }
    }

    private func syncKnobsFromHost() {
        guard let h = host else { return }
        var cfg = vt_host_config_t()
        vt_host_get_active_config(h, &cfg)
        syncingFromHost = true
        voiceId = Int(cfg.voice_id)
        bypass = (cfg.bypass != 0)
        muteWetBypass = (cfg.bypass_mode == 1)
        percMute = (cfg.perc_mute != 0)
        tonalMute = (cfg.tonal_mute != 0)
        breathBypass = (cfg.breath_bypass != 0)
        allowOverlap = (cfg.allow_overlap != 0)
        inputGainDb = cfg.input_gain_db
        dryMix = cfg.dry_mix
        subLevel = cfg.sub_level
        percLevel = cfg.perc_level
        tonalLevel = cfg.tonal_level
        percThresh = cfg.perc_thresh
        tonalThreshDb = cfg.tonal_thresh_db
        formantShiftSt = cfg.formant_shift_st
        resonatorQ = cfg.resonator_q
        droneHz = cfg.drone_hz > 0 ? cfg.drone_hz : 130.81
        droneLevel = cfg.drone_level
        syncingFromHost = false
    }

    func toggleStartStop() {
        if running {
            stop()
        } else {
            AVCaptureDevice.requestAccess(for: .audio) { [weak self] granted in
                DispatchQueue.main.async {
                    guard let self = self else { return }
                    if !granted {
                        self.errorBanner = "Microphone permission denied. Enable VoiceTransducer in System Settings -> Privacy & Security -> Microphone."
                        return
                    }
                    self.start()
                }
            }
        }
    }

    func start() {
        guard let h = host else { return }
        errorBanner = ""
        refreshDevices()
        var opts = vt_host_start_opts_t()
        opts.in_device_id = selectedInId
        opts.out_device_id = selectedOutId
        opts.aux_device_id = selectedAuxId
        opts.no_primary_out = noPrimaryOut ? 1 : 0
        opts.in_channel_1based = selectedInCh
        opts.buffer_frames = bufferFrames
        opts.sample_rate = sampleRateChoice
        opts.stems_mode = stemsMode ? 1 : 0
        opts.require_headphones = requireHeadphones ? 1 : 0

        var errBuf = [CChar](repeating: 0, count: 512)
        let ok = selectedPreset.withCString { pStr -> Int32 in
            opts.preset_name = pStr
            return vt_host_start(h, &opts, &errBuf, errBuf.count)
        }
        if ok != 0 {
            running = true
            pushLiveParams()
            statusText = "Live"
        } else {
            errorBanner = String(cString: errBuf)
            statusText = "Stopped"
        }
    }

    func stop() {
        guard let h = host else { return }
        vt_host_stop(h)
        running = false
        recording = false
        statusText = "Stopped"
    }

    func pushLiveParams() {
        guard !syncingFromHost, let h = host else { return }
        vt_host_set_voice(h, Int32(voiceId))
        vt_host_set_bypass(h, bypass ? 1 : 0)
        vt_host_set_bypass_mode(h, muteWetBypass ? 1 : 0)
        vt_host_set_perc_mute(h, percMute ? 1 : 0)
        vt_host_set_tonal_mute(h, tonalMute ? 1 : 0)
        vt_host_set_breath_bypass(h, breathBypass ? 1 : 0)
        vt_host_set_allow_overlap(h, allowOverlap ? 1 : 0)
        vt_host_set_input_gain_db(h, inputGainDb)
        vt_host_set_dry_mix(h, dryMix)
        vt_host_set_sub_level(h, subLevel)
        vt_host_set_perc_level(h, percLevel)
        vt_host_set_tonal_level(h, tonalLevel)
        vt_host_set_perc_thresh(h, percThresh)
        vt_host_set_tonal_thresh_db(h, tonalThreshDb)
        vt_host_set_formant_shift_st(h, formantShiftSt)
        vt_host_set_resonator_q(h, resonatorQ)
        vt_host_set_drone(h, droneHz, droneLevel)
    }

    func toggleRecording() {
        guard let h = host else { return }
        if recording {
            vt_host_stop_recording(h)
            recording = false
            statusText = "Saved recording"
            return
        }
        let panel = NSSavePanel()
        let formatter = DateFormatter()
        formatter.dateFormat = "yyyyMMdd_HHmmss"
        panel.nameFieldStringValue = "VoiceTransducer_\(formatter.string(from: Date())).wav"
        panel.directoryURL = FileManager.default.urls(for: .musicDirectory, in: .userDomainMask).first
        if panel.runModal() == .OK, let url = panel.url {
            var errBuf = [CChar](repeating: 0, count: 512)
            if vt_host_start_recording(h, url.path, &errBuf, errBuf.count) != 0 {
                recording = true
                statusText = "Recording to \(url.lastPathComponent)"
            } else {
                errorBanner = String(cString: errBuf)
            }
        }
    }

    private func tick() {
        guard let h = host else { return }
        vt_host_poll(h)
        var st = vt_host_stats_t()
        vt_host_get_stats(h, &st)
        let wasRunning = running
        running = (st.running != 0)
        clockMismatch = (st.clock_mismatch != 0)
        if st.engine_sr > 0 { engineSr = st.engine_sr }
        inDb = max(-96, st.in_db)
        outDb = max(-96, st.out_db)
        grDb = st.gr_db
        f0Hz = st.f0_hz
        f1Hz = st.f1_hz
        f2Hz = st.f2_hz
        voiced = (st.voiced != 0)
        kickFlash = st.kick_count > prevKick
        snareFlash = st.snare_count > prevSnare
        hatFlash = st.hat_count > prevHat
        prevKick = st.kick_count
        prevSnare = st.snare_count
        prevHat = st.hat_count
        if st.engine_sr > 0 {
            recordedSec = Double(st.recorded_frames) / st.engine_sr
        }
        if st.device_lost != 0 && (wasRunning || running) {
            errorBanner = "Audio device disconnected. Reconnect and click Start."
            stop()
        }
    }

    var pitchNoteAndCents: (note: String, cents: Int) {
        guard voiced && f0Hz >= 20 else { return ("--", 0) }
        let names = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"]
        let midi = 69.0 + 12.0 * log2(Double(f0Hz) / 440.0)
        let nearest = Int(round(midi))
        let cents = Int(round((midi - Double(nearest)) * 100.0))
        let pc = ((nearest % 12) + 12) % 12
        let oct = (nearest / 12) - 1
        return ("\(names[pc])\(oct)", cents)
    }
}

struct VowelMapView: View {
    let f1: Float
    let f2: Float
    let voiced: Bool

    var body: some View {
        Canvas { ctx, size in
            // Background grid
            ctx.fill(Path(CGRect(origin: .zero, size: size)), with: .color(Color(white: 0.12)))
            let targets: [(String, Float, Float)] = [
                ("oo", 300, 820), ("oh", 460, 920), ("ah", 730, 1180),
                ("eh", 530, 1840), ("ee", 270, 2290)
            ]
            func mapPoint(_ f1v: Float, _ f2v: Float) -> CGPoint {
                let x = CGFloat(1.0 - max(0, min(1, (f2v - 650) / 2350))) * (size.width - 28) + 14
                let y = CGFloat(max(0, min(1, (f1v - 250) / 600))) * (size.height - 28) + 14
                return CGPoint(x: x, y: y)
            }
            for (label, tf1, tf2) in targets {
                let pt = mapPoint(tf1, tf2)
                ctx.fill(Path(ellipseIn: CGRect(x: pt.x - 10, y: pt.y - 10, width: 20, height: 20)),
                         with: .color(Color.white.opacity(0.14)))
                ctx.draw(Text(label).font(.caption2).foregroundColor(.white.opacity(0.7)), at: pt)
            }
            if voiced {
                let cur = mapPoint(f1, f2)
                ctx.fill(Path(ellipseIn: CGRect(x: cur.x - 6, y: cur.y - 6, width: 12, height: 12)),
                         with: .color(.mint))
            }
        }
        .frame(height: 110)
        .cornerRadius(8)
        .accessibilityLabel("Vowel target map showing F1 \(Int(f1)) hertz and F2 \(Int(f2)) hertz")
    }
}

struct ContentView: View {
    @StateObject private var ctl = EngineController()

    private let voiceOptions = ["Saw Formant", "Sub Bass", "Warm Keys", "Harmonic", "Drone Only"]

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            // Header bar
            HStack {
                VStack(alignment: .leading, spacing: 2) {
                    Text("Voice Transducer")
                        .font(.title2.bold())
                    Text(ctl.running ? "Live • \(Int(ctl.engineSr)) Hz" : ctl.statusText)
                        .font(.caption)
                        .foregroundColor(ctl.running ? .green : .secondary)
                }
                Spacer()
                Button(action: { ctl.toggleRecording() }) {
                    Label(ctl.recording ? String(format: "Stop Rec (%.1fs)", ctl.recordedSec) : "Record WAV",
                          systemImage: ctl.recording ? "stop.circle.fill" : "record.circle")
                }
                .tint(ctl.recording ? .red : .secondary)
                .disabled(!ctl.running && !ctl.recording)
                .accessibilityLabel(ctl.recording ? "Stop recording WAV" : "Record output to WAV file")

                Button(action: { ctl.toggleStartStop() }) {
                    Label(ctl.running ? "Stop" : "Start Live", systemImage: ctl.running ? "stop.fill" : "play.fill")
                        .frame(minWidth: 110)
                }
                .buttonStyle(.borderedProminent)
                .tint(ctl.running ? .red : .accentColor)
                .accessibilityLabel(ctl.running ? "Stop live audio engine" : "Start live audio engine")
            }

            if !ctl.errorBanner.isEmpty {
                Text(ctl.errorBanner)
                    .font(.callout)
                    .padding(8)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .background(Color.red.opacity(0.15))
                    .cornerRadius(6)
            }

            if ctl.hasBluetoothWarning {
                HStack {
                    Image(systemName: "exclamationmark.triangle.fill").foregroundColor(.orange)
                    Text("Bluetooth audio detected (high latency & HFP mic quality).")
                        .font(.caption)
                    Spacer()
                    if let mic = ctl.builtInMic, ctl.currentIn?.isBluetooth == true {
                        Button("Use \(mic.name)") { ctl.switchToBuiltInMic() }
                            .font(.caption)
                    }
                }
                .padding(6)
                .background(Color.orange.opacity(0.15))
                .cornerRadius(6)
            }

            if ctl.clockMismatch {
                HStack {
                    Image(systemName: "clock.badge.exclamationmark").foregroundColor(.yellow)
                    Text("Clock mismatch between input/output sample rates (resampling active). Align rates in Audio MIDI Setup.")
                        .font(.caption)
                }
                .padding(6)
                .frame(maxWidth: .infinity, alignment: .leading)
                .background(Color.yellow.opacity(0.15))
                .cornerRadius(6)
            }

            // Live Meters + Pitch/Vowel Map
            HStack(spacing: 12) {
                VStack(alignment: .leading, spacing: 6) {
                    meterRow("IN", ctl.inDb)
                    meterRow("OUT", ctl.outDb)
                    HStack(spacing: 8) {
                        badge("K", ctl.kickFlash, .orange)
                        badge("S", ctl.snareFlash, .yellow)
                        badge("H", ctl.hatFlash, .cyan)
                        Text(String(format: "GR %.1fdB", ctl.grDb))
                            .font(.caption2.monospaced())
                            .foregroundColor(ctl.grDb < -0.5 ? .orange : .secondary)
                        Spacer()
                        let pc = ctl.pitchNoteAndCents
                        Text(ctl.voiced ? "\(pc.note) \(pc.cents >= 0 ? "+" : "")\(pc.cents)c" : "--")
                            .font(.system(.headline, design: .monospaced))
                            .foregroundColor(abs(pc.cents) < 15 && ctl.voiced ? .green : .primary)
                    }
                }
                .frame(maxWidth: .infinity)
                VowelMapView(f1: ctl.f1Hz, f2: ctl.f2Hz, voiced: ctl.voiced)
                    .frame(width: 190)
            }

            Divider()

            // Routing
            GroupBox("Audio Routing") {
                Grid(alignment: .leading, horizontalSpacing: 10, verticalSpacing: 6) {
                    GridRow {
                        Text("Input").frame(width: 55, alignment: .trailing)
                        Picker("", selection: $ctl.selectedInId) {
                            ForEach(ctl.inputDevices) { d in
                                Text("\(d.name) (\(d.inputChannels)ch)").tag(d.id)
                            }
                        }.labelsHidden()
                        Picker("Ch", selection: $ctl.selectedInCh) {
                            Text("All Ch").tag(UInt32(0))
                            ForEach(1...max(1, Int(ctl.currentIn?.inputChannels ?? 1)), id: \.self) { c in
                                Text("Ch \(c)").tag(UInt32(c))
                            }
                        }.frame(width: 85)
                    }
                    GridRow {
                        Text("Output").frame(width: 55, alignment: .trailing)
                        Picker("", selection: $ctl.selectedOutId) {
                            ForEach(ctl.outputDevices) { d in
                                Text("\(d.name) (\(d.outputChannels)ch)").tag(d.id)
                            }
                        }.labelsHidden().disabled(ctl.noPrimaryOut)
                        Toggle("Safe HP", isOn: $ctl.requireHeadphones)
                            .help("Refuse built-in speakers to prevent acoustic feedback")
                    }
                    GridRow {
                        Text("Aux").frame(width: 55, alignment: .trailing)
                        Picker("", selection: $ctl.selectedAuxId) {
                            Text("None").tag(UInt32(0))
                            ForEach(ctl.outputDevices) { d in
                                Text("\(d.name) (\(d.outputChannels)ch)").tag(d.id)
                            }
                        }.labelsHidden()
                        Toggle("Stems 1-12", isOn: $ctl.stemsMode)
                    }
                }
                HStack {
                    Picker("Rate", selection: $ctl.sampleRateChoice) {
                        Text("Auto").tag(0.0)
                        Text("44.1 kHz").tag(44100.0)
                        Text("48 kHz").tag(48000.0)
                        Text("96 kHz").tag(96000.0)
                    }.frame(width: 150)
                    Picker("Buffer", selection: $ctl.bufferFrames) {
                        Text("32").tag(UInt32(32))
                        Text("64").tag(UInt32(64))
                        Text("128").tag(UInt32(128))
                    }.frame(width: 120)
                    Spacer()
                    Toggle("Aux Only", isOn: $ctl.noPrimaryOut)
                    Button("Refresh") { ctl.refreshDevices() }
                }
            }

            // Presets & Controls
            GroupBox("Preset & Synthesis") {
                VStack(alignment: .leading, spacing: 8) {
                    ScrollView(.horizontal, showsIndicators: false) {
                        HStack(spacing: 6) {
                            ForEach(ctl.presets) { p in
                                Button(p.name) { ctl.applyPreset(p.name) }
                                    .buttonStyle(.bordered)
                                    .tint(ctl.selectedPreset == p.name ? .accentColor : .gray)
                                    .help(p.desc)
                            }
                        }
                    }
                    HStack {
                        Picker("Voice", selection: $ctl.voiceId) {
                            ForEach(0..<voiceOptions.count, id: \.self) { i in
                                Text(voiceOptions[i]).tag(i)
                            }
                        }
                        .onChange(of: ctl.voiceId) { ctl.pushLiveParams() }
                        .frame(width: 185)
                        Toggle("Bypass", isOn: $ctl.bypass).onChange(of: ctl.bypass) { ctl.pushLiveParams() }
                        Toggle("Mute Wet", isOn: $ctl.muteWetBypass).onChange(of: ctl.muteWetBypass) { ctl.pushLiveParams() }
                        Toggle("Mute P", isOn: $ctl.percMute).onChange(of: ctl.percMute) { ctl.pushLiveParams() }
                        Toggle("Mute T", isOn: $ctl.tonalMute).onChange(of: ctl.tonalMute) { ctl.pushLiveParams() }
                        Toggle("Breath", isOn: $ctl.breathBypass).onChange(of: ctl.breathBypass) { ctl.pushLiveParams() }
                        Toggle("Overlap", isOn: $ctl.allowOverlap).onChange(of: ctl.allowOverlap) { ctl.pushLiveParams() }
                    }
                    HStack(spacing: 16) {
                        sliderCol("Gain dB", $ctl.inputGainDb, -12...24)
                        sliderCol("Dry Mix", $ctl.dryMix, 0...1)
                        sliderCol("Sub Level", $ctl.subLevel, 0...2)
                        sliderCol("Perc Level", $ctl.percLevel, 0...2)
                        sliderCol("Tonal Level", $ctl.tonalLevel, 0...2)
                    }
                    HStack(spacing: 16) {
                        sliderCol("Perc Sens", $ctl.percThresh, 0.25...2.5)
                        sliderCol("Tonal dB", $ctl.tonalThreshDb, -75 ... -20)
                        sliderCol("Formant st", $ctl.formantShiftSt, -12...12)
                        sliderCol("Reson Q", $ctl.resonatorQ, 0.25...4.0)
                        sliderCol("Drone Lvl", $ctl.droneLevel, 0...1)
                    }
                }
            }
        }
        .padding(16)
        .frame(minWidth: 720, minHeight: 520)
    }

    private func meterRow(_ label: String, _ db: Float) -> some View {
        HStack {
            Text(label).font(.caption.monospaced()).frame(width: 30, alignment: .trailing)
            ProgressView(value: max(0, min(1, (Double(db) + 60.0) / 60.0)))
                .tint(db > -3 ? .red : (db > -12 ? .yellow : .green))
            Text(String(format: "%5.1f dB", db)).font(.caption.monospaced()).frame(width: 65, alignment: .trailing)
        }
    }

    private func badge(_ text: String, _ active: Bool, _ color: Color) -> some View {
        Text(text)
            .font(.caption.bold())
            .frame(width: 24, height: 24)
            .background(active ? color : Color.gray.opacity(0.25))
            .foregroundColor(active ? .black : .secondary)
            .cornerRadius(5)
    }

    private func sliderCol(_ title: String, _ binding: Binding<Float>, _ range: ClosedRange<Float>) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text("\(title): \(String(format: "%.2f", binding.wrappedValue))")
                .font(.caption2.monospaced())
            Slider(value: binding, in: range)
                .onChange(of: binding.wrappedValue) { ctl.pushLiveParams() }
        }
    }
}

@main
struct VoiceTransducerApp: App {
    init() {
        NSApplication.shared.setActivationPolicy(.regular)
        NSApplication.shared.activate(ignoringOtherApps: true)
    }
    var body: some Scene {
        WindowGroup("Voice Transducer") {
            ContentView()
        }
    }
}
