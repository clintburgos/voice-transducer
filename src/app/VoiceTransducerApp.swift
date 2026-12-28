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

    var rateLabel: String {
        let khz = nominalSR / 1000.0
        return khz == floor(khz) ? String(format: "%.0fkHz", khz) : String(format: "%.1fkHz", khz)
    }
}

struct PresetItem: Identifiable, Hashable {
    let id: Int
    let name: String
    let desc: String
}

struct TrailPoint: Identifiable {
    let id = UUID()
    let f1: Float
    let f2: Float
    let whisper: Bool
}

private let kDroneNotes: [(label: String, hz: Float)] = [
    ("C2", 65.41), ("D2", 73.42), ("E2", 82.41), ("F2", 87.31), ("G2", 98.00),
    ("A2", 110.00), ("B2", 123.47), ("C3", 130.81), ("C#3", 138.59), ("D3", 146.83),
    ("Eb3", 155.56), ("E3", 164.81), ("F3", 174.61), ("G3", 196.00), ("A3", 220.00),
    ("B3", 246.94), ("C4", 261.63)
]

final class EngineController: ObservableObject {
    private var host: OpaquePointer?
    private var timer: Timer?
    private var keyMonitor: Any?
    private var audioPlayer: AVAudioPlayer?
    private var prevKick: UInt64 = 0
    private var prevSnare: UInt64 = 0
    private var prevHat: UInt64 = 0
    private var grHoldTicks: Int = 0
    private var reconnectWaiting: Bool = false
    private var lastReconnectAttempt: Date = .distantPast
    private var syncingFromHost: Bool = false

    private let defaults = UserDefaults.standard
    let classroomLocked: Bool

    @Published var devices: [AudioDeviceItem] = []
    @Published var presets: [PresetItem] = []
    @Published var profiles: [String] = []
    @Published var midiSources: [String] = []
    @Published var midiDestinations: [String] = []

    @Published var selectedInId: UInt32 = 0
    @Published var selectedOutId: UInt32 = 0
    @Published var selectedAuxId: UInt32 = 0
    @Published var selectedInCh: UInt32 = 0
    @Published var selectedOutCh: UInt32 = 1
    @Published var stemStartCh: UInt32 = 1
    @Published var stemLayout: Int = 0  // 0=stereo12, 1=mono6, 2=compact4
    @Published var bufferFrames: UInt32 = 64
    @Published var sampleRateChoice: Double = 0  // 0 = Auto/Follow
    @Published var stemsMode: Bool = false
    @Published var requireHeadphones: Bool = true
    @Published var noPrimaryOut: Bool = false
    @Published var startBypassed: Bool = false
    @Published var autoReconnect: Bool = true

    @Published var midiOutTarget: String = ""     // ""=Off, "virtual", or dest name
    @Published var midiInTarget: String = ""      // ""=Off, "all", or source name
    @Published var bypassCc: UInt32 = 64
    @Published var bypassCcToggle: Bool = true

    @Published var selectedPreset: String = "default"
    @Published var voiceId: Int = 0
    @Published var bypass: Bool = false
    @Published var muteWetBypass: Bool = false
    @Published var percMute: Bool = false
    @Published var tonalMute: Bool = false
    @Published var tonalOnly: Bool = false
    @Published var percOnly: Bool = false
    @Published var breathBypass: Bool = false
    @Published var allowOverlap: Bool = false

    @Published var inputGainDb: Float = 0.0
    @Published var outputTrimDb: Float = 0.0
    @Published var noiseGateDb: Float = -90.0
    @Published var windHpfHz: Float = 5.0
    @Published var minF0Hz: Float = 75.0
    @Published var maxF0Hz: Float = 800.0
    @Published var voicingDPrime: Float = 0.30
    @Published var breathGain: Float = 1.0
    @Published var dryMix: Float = 0.0
    @Published var subLevel: Float = 0.25
    @Published var percLevel: Float = 1.0
    @Published var tonalLevel: Float = 1.0
    @Published var percThresh: Float = 1.0
    @Published var kickThresh: Float = 1.0
    @Published var snareThresh: Float = 1.0
    @Published var hatThresh: Float = 1.0
    @Published var percCooldownMs: Float = 35.0
    @Published var tonalThreshDb: Float = -50.0
    @Published var formantShiftSt: Float = 0.0
    @Published var resonatorQ: Float = 1.0
    @Published var droneHz: Float = 130.81
    @Published var droneLevel: Float = 0.0
    @Published var droneIsMa: Bool = false  // false=Sa/Pa (1.5), true=Sa/Ma (4/3)

    @Published var running: Bool = false
    @Published var recording: Bool = false
    @Published var calibrating: Bool = false
    @Published var clockMismatch: Bool = false
    @Published var engineSr: Double = 48000
    @Published var statusText: String = "Ready"
    @Published var errorBanner: String = ""
    @Published var midiStatus: String = "Off"
    @Published var inDb: Float = -96
    @Published var inPeakDb: Float = -96
    @Published var outDb: Float = -96
    @Published var outPeakDb: Float = -96
    @Published var grDb: Float = 0
    @Published var grHeldDb: Float = 0
    @Published var f0Hz: Float = 0
    @Published var f1Hz: Float = 500
    @Published var f2Hz: Float = 1500
    @Published var voiced: Bool = false
    @Published var vowelTrail: [TrailPoint] = []
    @Published var kickFlash: Bool = false
    @Published var snareFlash: Bool = false
    @Published var hatFlash: Bool = false
    @Published var recordedSec: Double = 0
    @Published var lastRecordedPath: String = ""
    @Published var showExtended: Bool = false
    @Published var showSetupGuide: Bool = false
    @Published var profileNameInput: String = "default"
    @Published var selectedSavedProfile: String = ""

    var appVersion: String { String(cString: vt_host_version()) }
    var inputDevices: [AudioDeviceItem] { devices.filter { $0.inputChannels > 0 } }
    var outputDevices: [AudioDeviceItem] { devices.filter { $0.outputChannels > 0 } }
    var currentIn: AudioDeviceItem? { devices.first { $0.id == selectedInId } }
    var currentOut: AudioDeviceItem? { devices.first { $0.id == selectedOutId } }
    var builtInMic: AudioDeviceItem? { devices.first { $0.isBuiltInMic } }
    var selectedPresetDesc: String {
        presets.first(where: { $0.name == selectedPreset })?.desc ?? ""
    }
    var hasBluetoothWarning: Bool {
        (currentIn?.isBluetooth ?? false) || (!noPrimaryOut && (currentOut?.isBluetooth ?? false))
    }
    var showWhisperCursor: Bool {
        breathBypass && !voiced && inDb > -65.0
    }

    init() {
        let managed = UserDefaults(suiteName: "com.clintburgos.voice-transducer")
        classroomLocked = (managed?.bool(forKey: "ClassroomLock") ?? false) || defaults.bool(forKey: "ClassroomLock")
        host = vt_host_create()
        loadPresets()
        refreshDevices()
        refreshMidiPorts()
        refreshProfiles()
        restorePersistedSettings()

        if classroomLocked {
            requireHeadphones = true
            stemsMode = false
            noPrimaryOut = false
            selectedAuxId = 0
        }

        // Auto-engage safe built-in mic on startup when Bluetooth audio is detected.
        if (currentIn?.isBluetooth == true || currentOut?.isBluetooth == true), let mic = builtInMic {
            selectedInId = mic.id
            statusText = "Safe mic active: \(mic.name)"
        }

        timer = Timer.scheduledTimer(withTimeInterval: 0.05, repeats: true) { [weak self] _ in
            self?.tick()
        }
        keyMonitor = NSEvent.addLocalMonitorForEvents(matching: .keyDown) { [weak self] ev in
            guard let self = self else { return ev }
            if ev.keyCode == 49 && ev.modifierFlags.intersection([.command, .option, .control]).isEmpty {
                if let responder = NSApp.keyWindow?.firstResponder, responder is NSTextView {
                    return ev
                }
                self.toggleBypassShortcut()
                return nil
            }
            return ev
        }
    }

    deinit {
        timer?.invalidate()
        if let km = keyMonitor { NSEvent.removeMonitor(km) }
        if let h = host { vt_host_destroy(h) }
    }

    func toggleBypassShortcut() {
        bypass.toggle()
        pushLiveParams()
        statusText = bypass ? "Bypassed" : "Live"
    }

    func loadPresets() {
        let count = Int(vt_host_preset_count())
        presets = (0..<count).map { i in
            PresetItem(
                id: i,
                name: String(cString: vt_host_preset_name(i)),
                desc: String(cString: vt_host_preset_desc(i))
            )
        }
    }

    private func unpackName(_ raw: inout vt_name_entry_t) -> String {
        withUnsafeBytes(of: &raw.name) { buf -> String in
            String(cString: buf.baseAddress!.assumingMemoryBound(to: CChar.self))
        }
    }

    func refreshMidiPorts() {
        var srcs = [vt_name_entry_t](repeating: vt_name_entry_t(), count: 64)
        let ns = Int(vt_host_list_midi_sources(&srcs, 64))
        midiSources = (0..<ns).map { i in var e = srcs[i]; return unpackName(&e) }

        var dsts = [vt_name_entry_t](repeating: vt_name_entry_t(), count: 64)
        let nd = Int(vt_host_list_midi_destinations(&dsts, 64))
        midiDestinations = (0..<nd).map { i in var e = dsts[i]; return unpackName(&e) }
    }

    func refreshProfiles() {
        var buf = [vt_name_entry_t](repeating: vt_name_entry_t(), count: 64)
        let n = Int(vt_host_list_profiles(&buf, 64))
        profiles = (0..<n).map { i in var e = buf[i]; return unpackName(&e) }
        if selectedSavedProfile.isEmpty, let first = profiles.first {
            selectedSavedProfile = first
        }
    }

    func refreshDevices() {
        var buf = [vt_device_info_t](repeating: vt_device_info_t(), count: 64)
        let n = Int(vt_host_list_devices(&buf, 64))
        devices = buf.prefix(n).map { d in
            var copy = d.name
            let nameStr = withUnsafeBytes(of: &copy) { raw -> String in
                String(cString: raw.baseAddress!.assumingMemoryBound(to: CChar.self))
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
        if selectedAuxId != 0 && !outputDevices.contains(where: { $0.id == selectedAuxId }) {
            selectedAuxId = 0
        }
        clampChannelSelections()
    }

    func clampChannelSelections() {
        let maxIn = currentIn?.inputChannels ?? 1
        if selectedInCh > maxIn { selectedInCh = 0 }
        let maxOutStart = max(1, (currentOut?.outputChannels ?? 2) > 1 ? (currentOut!.outputChannels - 1) : 1)
        if selectedOutCh < 1 || selectedOutCh > maxOutStart { selectedOutCh = 1 }
    }

    func switchToBuiltInMic() {
        if let mic = builtInMic {
            let wasRunning = running
            selectedInId = mic.id
            selectedInCh = 0
            persistSettings()
            if wasRunning {
                stop()
                start()
                statusText = "Restarted with \(mic.name)"
            } else {
                statusText = "Switched input to \(mic.name)"
            }
        }
    }

    func persistSettings() {
        if let n = currentIn?.name { defaults.set(n, forKey: "vt.lastInName") }
        if let n = currentOut?.name { defaults.set(n, forKey: "vt.lastOutName") }
        if let aux = devices.first(where: { $0.id == selectedAuxId })?.name {
            defaults.set(aux, forKey: "vt.lastAuxName")
        } else {
            defaults.set("", forKey: "vt.lastAuxName")
        }
        defaults.set(Int(selectedInCh), forKey: "vt.inCh")
        defaults.set(Int(selectedOutCh), forKey: "vt.outCh")
        defaults.set(Int(stemStartCh), forKey: "vt.stemStartCh")
        defaults.set(stemLayout, forKey: "vt.stemLayout")
        defaults.set(selectedPreset, forKey: "vt.preset")
        defaults.set(Int(bufferFrames), forKey: "vt.buffer")
        defaults.set(sampleRateChoice, forKey: "vt.sr")
        defaults.set(autoReconnect, forKey: "vt.autoReconnect")
        defaults.set(midiOutTarget, forKey: "vt.midiOut")
        defaults.set(midiInTarget, forKey: "vt.midiIn")
        defaults.set(Int(bypassCc), forKey: "vt.bypassCc")
        defaults.set(bypassCcToggle, forKey: "vt.bypassCcToggle")
        defaults.set(requireHeadphones, forKey: "vt.requireHeadphones")
        defaults.set(stemsMode, forKey: "vt.stemsMode")
        defaults.set(noPrimaryOut, forKey: "vt.noPrimaryOut")
        defaults.set(inputGainDb, forKey: "vt.inputGainDb")
        defaults.set(outputTrimDb, forKey: "vt.outputTrimDb")
        defaults.set(noiseGateDb, forKey: "vt.noiseGateDb")
        defaults.set(windHpfHz, forKey: "vt.windHpfHz")
        defaults.set(droneHz, forKey: "vt.droneHz")
        defaults.set(droneLevel, forKey: "vt.droneLevel")
        defaults.set(droneIsMa, forKey: "vt.droneIsMa")
    }

    func restorePersistedSettings() {
        if let inName = defaults.string(forKey: "vt.lastInName"),
           let match = inputDevices.first(where: { $0.name == inName }) {
            selectedInId = match.id
        }
        if let outName = defaults.string(forKey: "vt.lastOutName"),
           let match = outputDevices.first(where: { $0.name == outName }) {
            selectedOutId = match.id
        }
        if let auxName = defaults.string(forKey: "vt.lastAuxName"), !auxName.isEmpty,
           let match = outputDevices.first(where: { $0.name == auxName }) {
            selectedAuxId = match.id
        }
        if defaults.object(forKey: "vt.inCh") != nil { selectedInCh = UInt32(max(0, defaults.integer(forKey: "vt.inCh"))) }
        if defaults.object(forKey: "vt.outCh") != nil { selectedOutCh = UInt32(max(1, defaults.integer(forKey: "vt.outCh"))) }
        if defaults.object(forKey: "vt.stemStartCh") != nil { stemStartCh = UInt32(max(1, defaults.integer(forKey: "vt.stemStartCh"))) }
        if defaults.object(forKey: "vt.stemLayout") != nil { stemLayout = defaults.integer(forKey: "vt.stemLayout") }
        if defaults.object(forKey: "vt.buffer") != nil {
            let b = UInt32(defaults.integer(forKey: "vt.buffer"))
            if b >= 32 && b <= 512 { bufferFrames = b }
        }
        if defaults.object(forKey: "vt.sr") != nil { sampleRateChoice = defaults.double(forKey: "vt.sr") }
        if defaults.object(forKey: "vt.autoReconnect") != nil { autoReconnect = defaults.bool(forKey: "vt.autoReconnect") }
        if let mo = defaults.string(forKey: "vt.midiOut") { midiOutTarget = mo }
        if let mi = defaults.string(forKey: "vt.midiIn") { midiInTarget = mi }
        if defaults.object(forKey: "vt.bypassCc") != nil { bypassCc = UInt32(max(0, min(127, defaults.integer(forKey: "vt.bypassCc")))) }
        if defaults.object(forKey: "vt.bypassCcToggle") != nil { bypassCcToggle = defaults.bool(forKey: "vt.bypassCcToggle") }
        if defaults.object(forKey: "vt.requireHeadphones") != nil { requireHeadphones = defaults.bool(forKey: "vt.requireHeadphones") }
        if defaults.object(forKey: "vt.stemsMode") != nil { stemsMode = defaults.bool(forKey: "vt.stemsMode") }
        if defaults.object(forKey: "vt.noPrimaryOut") != nil { noPrimaryOut = defaults.bool(forKey: "vt.noPrimaryOut") }
        if let p = defaults.string(forKey: "vt.preset"), presets.contains(where: { $0.name == p }) {
            applyPreset(p)
        }
        syncingFromHost = true
        if defaults.object(forKey: "vt.inputGainDb") != nil { inputGainDb = defaults.float(forKey: "vt.inputGainDb") }
        if defaults.object(forKey: "vt.outputTrimDb") != nil { outputTrimDb = defaults.float(forKey: "vt.outputTrimDb") }
        if defaults.object(forKey: "vt.noiseGateDb") != nil { noiseGateDb = defaults.float(forKey: "vt.noiseGateDb") }
        if defaults.object(forKey: "vt.windHpfHz") != nil { windHpfHz = defaults.float(forKey: "vt.windHpfHz") }
        if defaults.object(forKey: "vt.droneHz") != nil {
            let hz = defaults.float(forKey: "vt.droneHz")
            if hz >= 30 { droneHz = hz }
        }
        if defaults.object(forKey: "vt.droneLevel") != nil { droneLevel = defaults.float(forKey: "vt.droneLevel") }
        if defaults.object(forKey: "vt.droneIsMa") != nil { droneIsMa = defaults.bool(forKey: "vt.droneIsMa") }
        syncingFromHost = false
        clampChannelSelections()
        pushLiveParams()
    }

    private func writeCString(_ s: String, into dst: UnsafeMutablePointer<CChar>, cap: Int) {
        dst.initialize(repeating: 0, count: cap)
        _ = s.withCString { strncpy(dst, $0, cap - 1) }
    }

    func saveProfile() {
        let name = profileNameInput.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !name.isEmpty else { errorBanner = "Enter a profile name first."; return }
        var st = vt_profile_state_t()
        let inN = currentIn?.name ?? ""
        let outN = currentOut?.name ?? ""
        let auxN = devices.first(where: { $0.id == selectedAuxId })?.name ?? ""
        withUnsafeMutablePointer(to: &st.in_name) { p in p.withMemoryRebound(to: CChar.self, capacity: 128) { writeCString(inN, into: $0, cap: 128) } }
        withUnsafeMutablePointer(to: &st.out_name) { p in p.withMemoryRebound(to: CChar.self, capacity: 128) { writeCString(outN, into: $0, cap: 128) } }
        withUnsafeMutablePointer(to: &st.aux_name) { p in p.withMemoryRebound(to: CChar.self, capacity: 128) { writeCString(auxN, into: $0, cap: 128) } }
        withUnsafeMutablePointer(to: &st.preset_name) { p in p.withMemoryRebound(to: CChar.self, capacity: 64) { writeCString(selectedPreset, into: $0, cap: 64) } }
        withUnsafeMutablePointer(to: &st.midi_out) { p in p.withMemoryRebound(to: CChar.self, capacity: 128) { writeCString(midiOutTarget, into: $0, cap: 128) } }
        withUnsafeMutablePointer(to: &st.midi_in) { p in p.withMemoryRebound(to: CChar.self, capacity: 128) { writeCString(midiInTarget, into: $0, cap: 128) } }
        st.in_ch = selectedInCh
        st.out_ch = selectedOutCh
        st.stem_start_ch = stemStartCh
        st.stem_layout = Int32(stemLayout)
        st.stems_mode = stemsMode ? 1 : 0
        st.no_primary_out = noPrimaryOut ? 1 : 0
        st.buffer_frames = bufferFrames
        st.sample_rate = sampleRateChoice
        st.require_headphones = requireHeadphones ? 1 : 0
        st.bypass_cc = bypassCc
        st.bypass_cc_toggle = bypassCcToggle ? 1 : 0
        st.dsp.voice_id = Int32(voiceId)
        st.dsp.bypass_mode = muteWetBypass ? 1 : 0
        st.dsp.tonal_only = tonalOnly ? 1 : 0
        st.dsp.perc_only = percOnly ? 1 : 0
        st.dsp.breath_bypass = breathBypass ? 1 : 0
        st.dsp.allow_overlap = allowOverlap ? 1 : 0
        st.dsp.input_gain_db = inputGainDb
        st.dsp.output_trim_db = outputTrimDb
        st.dsp.noise_gate_db = noiseGateDb
        st.dsp.wind_hpf_hz = windHpfHz
        st.dsp.min_f0_hz = minF0Hz
        st.dsp.max_f0_hz = maxF0Hz
        st.dsp.voicing_d_prime = voicingDPrime
        st.dsp.breath_gain = breathGain
        st.dsp.dry_mix = dryMix
        st.dsp.sub_level = subLevel
        st.dsp.perc_level = percLevel
        st.dsp.tonal_level = tonalLevel
        st.dsp.perc_thresh = percThresh
        st.dsp.kick_thresh = kickThresh
        st.dsp.snare_thresh = snareThresh
        st.dsp.hat_thresh = hatThresh
        st.dsp.perc_cooldown_ms = percCooldownMs
        st.dsp.tonal_thresh_db = tonalThreshDb
        st.dsp.formant_shift_st = formantShiftSt
        st.dsp.resonator_q = resonatorQ
        st.dsp.drone_hz = droneHz
        st.dsp.drone_level = droneLevel
        st.dsp.drone_ratio = droneIsMa ? (4.0 / 3.0) : 1.5

        var errBuf = [CChar](repeating: 0, count: 256)
        if vt_host_save_profile(name, &st, &errBuf, errBuf.count) != 0 {
            refreshProfiles()
            selectedSavedProfile = name
            statusText = "Saved profile '\(name)'"
            errorBanner = ""
        } else {
            errorBanner = String(cString: errBuf)
        }
    }

    func loadProfile(_ name: String) {
        guard !name.isEmpty else { return }
        var st = vt_profile_state_t()
        var errBuf = [CChar](repeating: 0, count: 256)
        guard vt_host_load_profile(name, &st, &errBuf, errBuf.count) != 0 else {
            errorBanner = String(cString: errBuf)
            return
        }
        refreshDevices()
        let inName = withUnsafeBytes(of: &st.in_name) { String(cString: $0.baseAddress!.assumingMemoryBound(to: CChar.self)) }
        let outName = withUnsafeBytes(of: &st.out_name) { String(cString: $0.baseAddress!.assumingMemoryBound(to: CChar.self)) }
        let auxName = withUnsafeBytes(of: &st.aux_name) { String(cString: $0.baseAddress!.assumingMemoryBound(to: CChar.self)) }
        let pName = withUnsafeBytes(of: &st.preset_name) { String(cString: $0.baseAddress!.assumingMemoryBound(to: CChar.self)) }
        let mo = withUnsafeBytes(of: &st.midi_out) { String(cString: $0.baseAddress!.assumingMemoryBound(to: CChar.self)) }
        let mi = withUnsafeBytes(of: &st.midi_in) { String(cString: $0.baseAddress!.assumingMemoryBound(to: CChar.self)) }

        if let m = inputDevices.first(where: { $0.name == inName }) { selectedInId = m.id }
        if let m = outputDevices.first(where: { $0.name == outName }) { selectedOutId = m.id }
        if classroomLocked {
            selectedAuxId = 0
        } else if !auxName.isEmpty, let m = outputDevices.first(where: { $0.name == auxName }) {
            selectedAuxId = m.id
        }
        selectedInCh = st.in_ch
        selectedOutCh = max(1, st.out_ch)
        clampChannelSelections()
        stemStartCh = max(1, st.stem_start_ch)
        stemLayout = Int(st.stem_layout)
        stemsMode = classroomLocked ? false : (st.stems_mode != 0)
        noPrimaryOut = classroomLocked ? false : (st.no_primary_out != 0)
        bufferFrames = max(32, min(512, st.buffer_frames))
        sampleRateChoice = st.sample_rate
        requireHeadphones = classroomLocked ? true : (st.require_headphones != 0)
        midiOutTarget = mo
        midiInTarget = mi
        bypassCc = st.bypass_cc
        bypassCcToggle = (st.bypass_cc_toggle != 0)

        syncingFromHost = true
        selectedPreset = pName.isEmpty ? "default" : pName
        voiceId = Int(st.dsp.voice_id)
        muteWetBypass = (st.dsp.bypass_mode == 1)
        tonalOnly = (st.dsp.tonal_only != 0)
        percOnly = (st.dsp.perc_only != 0)
        breathBypass = (st.dsp.breath_bypass != 0)
        allowOverlap = (st.dsp.allow_overlap != 0)
        inputGainDb = st.dsp.input_gain_db
        outputTrimDb = st.dsp.output_trim_db
        noiseGateDb = st.dsp.noise_gate_db
        windHpfHz = st.dsp.wind_hpf_hz
        minF0Hz = st.dsp.min_f0_hz
        maxF0Hz = st.dsp.max_f0_hz
        voicingDPrime = st.dsp.voicing_d_prime
        breathGain = st.dsp.breath_gain
        dryMix = st.dsp.dry_mix
        subLevel = st.dsp.sub_level
        percLevel = st.dsp.perc_level
        tonalLevel = st.dsp.tonal_level
        percThresh = st.dsp.perc_thresh
        kickThresh = st.dsp.kick_thresh
        snareThresh = st.dsp.snare_thresh
        hatThresh = st.dsp.hat_thresh
        percCooldownMs = st.dsp.perc_cooldown_ms
        tonalThreshDb = st.dsp.tonal_thresh_db
        formantShiftSt = st.dsp.formant_shift_st
        resonatorQ = st.dsp.resonator_q
        droneHz = st.dsp.drone_hz > 0 ? st.dsp.drone_hz : 130.81
        droneLevel = st.dsp.drone_level
        droneIsMa = st.dsp.drone_ratio < 1.42
        syncingFromHost = false
        pushLiveParams()
        profileNameInput = name
        statusText = "Loaded profile '\(name)'"
        errorBanner = ""
    }

    func applyPreset(_ name: String) {
        selectedPreset = name
        if let h = host {
            vt_host_apply_preset(h, name)
            syncKnobsFromHost()
        }
        persistSettings()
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
        tonalOnly = (cfg.tonal_only != 0)
        percOnly = (cfg.perc_only != 0)
        breathBypass = (cfg.breath_bypass != 0)
        allowOverlap = (cfg.allow_overlap != 0)
        inputGainDb = cfg.input_gain_db
        outputTrimDb = cfg.output_trim_db
        noiseGateDb = cfg.noise_gate_db
        windHpfHz = cfg.wind_hpf_hz
        minF0Hz = cfg.min_f0_hz
        maxF0Hz = cfg.max_f0_hz
        voicingDPrime = cfg.voicing_d_prime
        breathGain = cfg.breath_gain
        dryMix = cfg.dry_mix
        subLevel = cfg.sub_level
        percLevel = cfg.perc_level
        tonalLevel = cfg.tonal_level
        percThresh = cfg.perc_thresh
        kickThresh = cfg.kick_thresh
        snareThresh = cfg.snare_thresh
        hatThresh = cfg.hat_thresh
        percCooldownMs = cfg.perc_cooldown_ms
        tonalThreshDb = cfg.tonal_thresh_db
        formantShiftSt = cfg.formant_shift_st
        resonatorQ = cfg.resonator_q
        droneHz = cfg.drone_hz > 0 ? cfg.drone_hz : 130.81
        droneLevel = cfg.drone_level
        droneIsMa = cfg.drone_ratio < 1.42
        syncingFromHost = false
    }

    func calibrateRoom() {
        guard !calibrating else { return }
        let wasRunning = running
        if wasRunning { stop() }
        calibrating = true
        errorBanner = ""
        statusText = "Calibrating room noise (stay silent for 2s)..."
        let inId = selectedInId
        let outId = selectedOutId
        let inCh = selectedInCh
        let gainDb = inputGainDb
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            var gate: Float = -60
            var hpf: Float = 40
            var thresh: Float = -50
            var errBuf = [CChar](repeating: 0, count: 256)
            let ok = vt_host_calibrate_room(inId, outId, inCh, 2.0, gainDb, &gate, &hpf, &thresh, &errBuf, errBuf.count)
            DispatchQueue.main.async {
                guard let self = self else { return }
                self.calibrating = false
                if ok != 0 {
                    self.noiseGateDb = gate
                    self.windHpfHz = hpf
                    self.tonalThreshDb = thresh
                    self.pushLiveParams()
                    self.statusText = String(format: "Calibrated: Gate %.0f dB, HPF %.0f Hz, Thresh %.0f dB", gate, hpf, thresh)
                    if wasRunning { self.start() }
                } else {
                    self.errorBanner = String(cString: errBuf)
                    self.statusText = "Calibration failed"
                }
            }
        }
    }

    func toggleStartStop() {
        if running {
            reconnectWaiting = false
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
        if classroomLocked {
            requireHeadphones = true
            stemsMode = false
            noPrimaryOut = false
            selectedAuxId = 0
        }
        // Push all current live knob values BEFORE vt_host_start so sample 0 starts cleanly without a preset-default burst.
        pushLiveParams()
        var opts = vt_host_start_opts_t()
        opts.in_device_id = selectedInId
        opts.out_device_id = selectedOutId
        opts.aux_device_id = selectedAuxId
        opts.no_primary_out = noPrimaryOut ? 1 : 0
        opts.in_channel_1based = selectedInCh
        opts.out_channel_1based = selectedOutCh
        opts.buffer_frames = bufferFrames
        opts.sample_rate = sampleRateChoice
        opts.stems_mode = stemsMode ? 1 : 0
        opts.stem_layout = Int32(stemLayout)
        opts.stem_start_ch_1based = stemStartCh
        opts.require_headphones = requireHeadphones ? 1 : 0
        opts.start_bypassed = startBypassed ? 1 : 0
        opts.bypass_cc = bypassCc
        opts.bypass_cc_toggle = bypassCcToggle ? 1 : 0

        var errBuf = [CChar](repeating: 0, count: 512)
        let ok = midiOutTarget.withCString { moStr in
            midiInTarget.withCString { miStr in
                opts.preset_name = nil
                opts.midi_out_target = midiOutTarget.isEmpty ? nil : moStr
                opts.midi_in_target = midiInTarget.isEmpty ? nil : miStr
                return vt_host_start(h, &opts, &errBuf, errBuf.count)
            }
        }
        if ok != 0 {
            running = true
            reconnectWaiting = false
            syncingFromHost = true
            bypass = startBypassed
            syncingFromHost = false
            persistSettings()
            statusText = bypass ? "Live (Bypassed)" : "Live"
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
        vt_host_set_tonal_only(h, tonalOnly ? 1 : 0)
        vt_host_set_perc_only(h, percOnly ? 1 : 0)
        vt_host_set_breath_bypass(h, breathBypass ? 1 : 0)
        vt_host_set_allow_overlap(h, allowOverlap ? 1 : 0)
        vt_host_set_input_gain_db(h, inputGainDb)
        vt_host_set_output_trim_db(h, outputTrimDb)
        vt_host_set_noise_gate_db(h, noiseGateDb)
        vt_host_set_wind_hpf_hz(h, windHpfHz)
        vt_host_set_f0_range(h, minF0Hz, maxF0Hz)
        vt_host_set_voicing_d_prime(h, voicingDPrime)
        vt_host_set_breath_gain(h, breathGain)
        vt_host_set_dry_mix(h, dryMix)
        vt_host_set_sub_level(h, subLevel)
        vt_host_set_perc_level(h, percLevel)
        vt_host_set_tonal_level(h, tonalLevel)
        vt_host_set_band_thresh(h, percThresh, kickThresh, snareThresh, hatThresh, percCooldownMs)
        vt_host_set_tonal_thresh_db(h, tonalThreshDb)
        vt_host_set_formant_shift_st(h, formantShiftSt)
        vt_host_set_resonator_q(h, resonatorQ)
        vt_host_set_drone_full(h, droneHz, droneLevel, droneIsMa ? (4.0 / 3.0) : 1.5)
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
                lastRecordedPath = url.path
                statusText = "Recording to \(url.lastPathComponent)"
            } else {
                errorBanner = String(cString: errBuf)
            }
        }
    }

    func playLastRecording() {
        guard !lastRecordedPath.isEmpty else { return }
        let url = URL(fileURLWithPath: lastRecordedPath)
        do {
            audioPlayer = try AVAudioPlayer(contentsOf: url)
            audioPlayer?.play()
            statusText = "Playing \(url.lastPathComponent)"
        } catch {
            errorBanner = "Playback failed: \(error.localizedDescription)"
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
        if running && !syncingFromHost {
            let newBypass = (st.bypass != 0)
            if newBypass != bypass {
                syncingFromHost = true
                bypass = newBypass
                syncingFromHost = false
            }
            if st.active_preset_idx >= 0 && Int(st.active_preset_idx) < presets.count {
                let p = presets[Int(st.active_preset_idx)].name
                if p != selectedPreset {
                    selectedPreset = p
                    syncKnobsFromHost()
                }
            }
        }
        inDb = max(-96, st.in_db)
        inPeakDb = max(-96, st.in_peak_db)
        outDb = max(-96, st.out_db)
        outPeakDb = max(-96, st.out_peak_db)
        grDb = st.gr_db
        if grDb < grHeldDb {
            grHeldDb = grDb
            grHoldTicks = 40  // hold ~2s
        } else if grHoldTicks > 0 {
            grHoldTicks -= 1
        } else {
            grHeldDb = min(0, grHeldDb + 0.3)
        }
        midiStatus = withUnsafeBytes(of: &st.midi_status) { String(cString: $0.baseAddress!.assumingMemoryBound(to: CChar.self)) }
        f0Hz = st.f0_hz
        f1Hz = st.f1_hz
        f2Hz = st.f2_hz
        voiced = (st.voiced != 0)
        if voiced || showWhisperCursor {
            vowelTrail.append(TrailPoint(f1: f1Hz, f2: f2Hz, whisper: !voiced))
            if vowelTrail.count > 24 { vowelTrail.removeFirst(vowelTrail.count - 24) }
        } else if !vowelTrail.isEmpty {
            vowelTrail.removeFirst()
        }
        kickFlash = st.kick_count > prevKick
        snareFlash = st.snare_count > prevSnare
        hatFlash = st.hat_count > prevHat
        prevKick = st.kick_count
        prevSnare = st.snare_count
        prevHat = st.hat_count
        if st.engine_sr > 0 {
            recordedSec = Double(st.recorded_frames) / st.engine_sr
        }

        if (st.device_lost != 0 || st.sr_changed != 0) && (wasRunning || running) {
            let reason = st.device_lost != 0 ? "Audio device disconnected." : "Sample rate changed."
            stop()
            if autoReconnect {
                reconnectWaiting = true
                errorBanner = "\(reason) Waiting to reconnect..."
                statusText = "Reconnecting..."
            } else {
                errorBanner = "\(reason) Reconnect and click Start."
            }
        }
        if reconnectWaiting && autoReconnect && Date().timeIntervalSince(lastReconnectAttempt) >= 1.0 {
            lastReconnectAttempt = Date()
            let savedIn = defaults.string(forKey: "vt.lastInName") ?? ""
            let savedOut = defaults.string(forKey: "vt.lastOutName") ?? ""
            refreshDevices()
            let hasIn = savedIn.isEmpty || inputDevices.contains(where: { $0.name == savedIn })
            let hasOut = noPrimaryOut || savedOut.isEmpty || outputDevices.contains(where: { $0.name == savedOut })
            if hasIn && hasOut {
                if let m = inputDevices.first(where: { $0.name == savedIn }) { selectedInId = m.id }
                if let m = outputDevices.first(where: { $0.name == savedOut }) { selectedOutId = m.id }
                start()
            }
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
    let showWhisper: Bool
    let trail: [TrailPoint]

    var body: some View {
        Canvas { ctx, size in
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
            // Fading oo->ah->ee trajectory trail.
            for (idx, p) in trail.enumerated() {
                let alpha = Double(idx + 1) / Double(max(1, trail.count)) * 0.55
                let pt = mapPoint(p.f1, p.f2)
                let col: Color = p.whisper ? .cyan : .mint
                ctx.fill(Path(ellipseIn: CGRect(x: pt.x - 2.5, y: pt.y - 2.5, width: 5, height: 5)),
                         with: .color(col.opacity(alpha)))
            }
            if voiced {
                let cur = mapPoint(f1, f2)
                ctx.fill(Path(ellipseIn: CGRect(x: cur.x - 6, y: cur.y - 6, width: 12, height: 12)),
                         with: .color(.mint))
            } else if showWhisper {
                let cur = mapPoint(f1, f2)
                ctx.stroke(Path(ellipseIn: CGRect(x: cur.x - 6, y: cur.y - 6, width: 12, height: 12)),
                           with: .color(.cyan), lineWidth: 2)
            }
        }
        .frame(height: 118)
        .cornerRadius(8)
        .accessibilityLabel("Vowel target map showing F1 \(Int(f1)) hertz and F2 \(Int(f2)) hertz")
    }
}

struct CentsTunerBar: View {
    let cents: Int
    let active: Bool

    var body: some View {
        GeometryReader { geo in
            let mid = geo.size.width * 0.5
            let offset = CGFloat(max(-50, min(50, cents))) / 50.0 * (mid - 6)
            ZStack(alignment: .leading) {
                RoundedRectangle(cornerRadius: 4).fill(Color(white: 0.16))
                Rectangle().fill(Color.white.opacity(0.4)).frame(width: 2).position(x: mid, y: geo.size.height / 2)
                if active {
                    Circle()
                        .fill(abs(cents) < 15 ? Color.green : Color.orange)
                        .frame(width: 10, height: 10)
                        .position(x: mid + offset, y: geo.size.height / 2)
                }
            }
        }
        .frame(height: 14)
        .accessibilityLabel(active ? "Pitch tuner \(cents) cents" : "Pitch tuner idle")
    }
}

struct SetupGuideSheet: View {
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            HStack {
                Text("Setup & Ableton Guide").font(.title2.bold())
                Spacer()
                Button("Close") { dismiss() }
            }
            ScrollView {
                VStack(alignment: .leading, spacing: 10) {
                    Text("1. First Launch (Gatekeeper & Mic)").font(.headline)
                    Text("VoiceTransducer is ad-hoc signed. If macOS blocks it, right-click -> Open, or run:\n  xattr -dr com.apple.quarantine VoiceTransducer.app")
                        .font(.caption.monospaced())
                    Divider()
                    Text("2. AudioUnit v2 Plugin (Logic / MainStage / Ableton)").font(.headline)
                    Text("Copy VoiceTransducer.component into:\n  ~/Library/Audio/Plug-Ins/Components/\nThen clear quarantine:\n  xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/VoiceTransducer.component")
                        .font(.caption.monospaced())
                    Divider()
                    Text("3. BlackHole 16ch Virtual Routing (Optional for Stems)").font(.headline)
                    Text("Install via Existential Audio GUI .pkg installer (https://existential.audio/blackhole/) or Homebrew:\n  brew install blackhole-16ch\nSet both your interface and BlackHole to 48 kHz in Audio MIDI Setup to avoid resampling.")
                        .font(.caption)
                    Divider()
                    Text("4. Ableton Live Stem Channels").font(.headline)
                    Text("• stereo12 (12 ch): 1-2 Mix, 3-4 Kick, 5-6 Snare, 7-8 Hat, 9-10 Tonal, 11-12 Dry\n• mono6 (6 ch): 1 Mix, 2 Kick, 3 Snare, 4 Hat, 5 Tonal, 6 Dry\n• compact4 (4 ch): Kick, Snare, Hat, Tonal (e.g. BlackHole 3-6 with Stem Start Ch = 3)")
                        .font(.caption.monospaced())
                    Divider()
                    Text("5. Shortcuts & Safety").font(.headline)
                    Text("• Press Spacebar anytime to toggle Bypass (LIVE / BYPASSED).\n• Keep 'Require Headphones' ON to prevent built-in speaker feedback.\n• Avoid AirPods / Bluetooth headsets for live vocal monitoring (100-250 ms lag).")
                        .font(.caption)
                }
            }
        }
        .padding(20)
        .frame(width: 540, height: 420)
    }
}

struct ContentView: View {
    @StateObject private var ctl = EngineController()

    private let voiceOptions = ["Saw Formant", "Sub Bass", "Warm Keys", "Harmonic", "Drone Only"]

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                // Header bar
                HStack(spacing: 10) {
                    VStack(alignment: .leading, spacing: 2) {
                        HStack(spacing: 8) {
                            Text("Voice Transducer")
                                .font(.title2.bold())
                            Text("v\(ctl.appVersion)")
                                .font(.caption2.monospaced())
                                .foregroundColor(.secondary)
                            if ctl.classroomLocked {
                                Text("CLASSROOM LOCK")
                                    .font(.caption2.bold())
                                    .padding(.horizontal, 6).padding(.vertical, 2)
                                    .background(Color.blue.opacity(0.2))
                                    .cornerRadius(4)
                            }
                        }
                        Text(ctl.running ? "Live • \(Int(ctl.engineSr)) Hz • MIDI: \(ctl.midiStatus)" : ctl.statusText)
                            .font(.caption)
                            .foregroundColor(ctl.running ? .green : .secondary)
                    }
                    Spacer()

                    // Stage-readable LIVE / BYPASSED badge
                    Button(action: { ctl.toggleBypassShortcut() }) {
                        Text(ctl.bypass ? "BYPASSED" : (ctl.running ? "LIVE" : "STANDBY"))
                            .font(.system(.caption, design: .rounded).bold())
                            .frame(minWidth: 88)
                            .padding(.vertical, 6)
                            .background(ctl.bypass ? Color.orange : (ctl.running ? Color.green : Color.gray.opacity(0.3)))
                            .foregroundColor(ctl.bypass || ctl.running ? .black : .primary)
                            .cornerRadius(6)
                    }
                    .buttonStyle(.plain)
                    .help("Click or press Spacebar to toggle bypass")
                    .accessibilityLabel("Bypass status \(ctl.bypass ? "bypassed" : "live"). Press Spacebar to toggle.")

                    if !ctl.classroomLocked {
                        Button("Guide") { ctl.showSetupGuide = true }
                            .help("Open Setup & Ableton Guide")
                    }

                    if !ctl.lastRecordedPath.isEmpty && !ctl.recording {
                        Button(action: { ctl.playLastRecording() }) {
                            Label("Play Take", systemImage: "play.circle")
                        }
                        .accessibilityLabel("Play last recorded WAV take")
                    }

                    Button(action: { ctl.toggleRecording() }) {
                        Label(ctl.recording ? String(format: "Stop (%.1fs)", ctl.recordedSec) : "Record WAV",
                              systemImage: ctl.recording ? "stop.circle.fill" : "record.circle")
                    }
                    .tint(ctl.recording ? .red : .secondary)
                    .disabled(!ctl.running && !ctl.recording)

                    Button(action: { ctl.toggleStartStop() }) {
                        Label(ctl.running ? "Stop" : "Start Live", systemImage: ctl.running ? "stop.fill" : "play.fill")
                            .frame(minWidth: 105)
                    }
                    .buttonStyle(.borderedProminent)
                    .tint(ctl.running ? .red : .accentColor)
                    .disabled(ctl.calibrating)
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
                        Text(ctl.currentIn?.isBluetooth == true
                             ? "Bluetooth mic detected (HFP degrades quality & adds 100-250 ms latency)."
                             : "Bluetooth output detected (100-250 ms wireless lag; use wired headphones for <15 ms).")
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

                // Live Meters + Pitch/Cents Tuner + Vowel Map
                HStack(spacing: 12) {
                    VStack(alignment: .leading, spacing: 6) {
                        meterRow("IN", ctl.inDb, peakDb: ctl.inPeakDb)
                        meterRow("OUT", ctl.outDb, peakDb: ctl.outPeakDb)
                        let pc = ctl.pitchNoteAndCents
                        HStack(spacing: 8) {
                            badge("K", ctl.kickFlash, .orange)
                            badge("S", ctl.snareFlash, .yellow)
                            badge("H", ctl.hatFlash, .cyan)
                            Text(String(format: "GR %.1f (pk %.1f)", ctl.grDb, ctl.grHeldDb))
                                .font(.caption2.monospaced())
                                .foregroundColor(ctl.grHeldDb < -0.5 ? .orange : .secondary)
                            Spacer()
                            Text(ctl.voiced ? "\(pc.note) \(pc.cents >= 0 ? "+" : "")\(pc.cents)c" : "--")
                                .font(.system(.headline, design: .monospaced))
                                .foregroundColor(abs(pc.cents) < 15 && ctl.voiced ? .green : .primary)
                        }
                        CentsTunerBar(cents: pc.cents, active: ctl.voiced)
                    }
                    .frame(maxWidth: .infinity)
                    VowelMapView(f1: ctl.f1Hz, f2: ctl.f2Hz, voiced: ctl.voiced,
                                 showWhisper: ctl.showWhisperCursor, trail: ctl.vowelTrail)
                        .frame(width: 210)
                }

                Divider()

                // Routing
                GroupBox("Audio Routing") {
                    Grid(alignment: .leading, horizontalSpacing: 10, verticalSpacing: 6) {
                        GridRow {
                            Text("Input").frame(width: 55, alignment: .trailing)
                            Picker("", selection: $ctl.selectedInId) {
                                ForEach(ctl.inputDevices) { d in
                                    Text("\(d.name) [#\(d.id), \(d.inputChannels)ch, \(d.rateLabel)]").tag(d.id)
                                }
                            }.labelsHidden().onChange(of: ctl.selectedInId) { ctl.clampChannelSelections() }
                            Picker("Ch", selection: $ctl.selectedInCh) {
                                Text("All Ch").tag(UInt32(0))
                                ForEach(1...max(1, Int(ctl.currentIn?.inputChannels ?? 1)), id: \.self) { c in
                                    Text("Ch \(c)").tag(UInt32(c))
                                }
                            }.frame(width: 90)
                        }
                        GridRow {
                            Text("Output").frame(width: 55, alignment: .trailing)
                            Picker("", selection: $ctl.selectedOutId) {
                                ForEach(ctl.outputDevices) { d in
                                    Text("\(d.name) [#\(d.id), \(d.outputChannels)ch, \(d.rateLabel)]").tag(d.id)
                                }
                            }.labelsHidden().disabled(ctl.noPrimaryOut).onChange(of: ctl.selectedOutId) { ctl.clampChannelSelections() }
                            Picker("Out Ch", selection: $ctl.selectedOutCh) {
                                ForEach(1...max(1, Int(ctl.currentOut?.outputChannels ?? 2) - 1), id: \.self) { c in
                                    Text("\(c)-\(c+1)").tag(UInt32(c))
                                }
                            }.frame(width: 115).disabled(ctl.noPrimaryOut)
                        }
                        if !ctl.classroomLocked {
                            GridRow {
                                Text("Aux").frame(width: 55, alignment: .trailing)
                                Picker("", selection: $ctl.selectedAuxId) {
                                    Text("None").tag(UInt32(0))
                                    ForEach(ctl.outputDevices) { d in
                                        Text("\(d.name) [#\(d.id), \(d.outputChannels)ch, \(d.rateLabel)]").tag(d.id)
                                    }
                                }.labelsHidden()
                                Toggle("Stems", isOn: $ctl.stemsMode)
                            }
                        }
                    }
                    HStack(spacing: 10) {
                        Picker("Rate", selection: $ctl.sampleRateChoice) {
                            Text("Auto").tag(0.0)
                            Text("44.1 kHz").tag(44100.0)
                            Text("48 kHz").tag(48000.0)
                            Text("88.2 kHz").tag(88200.0)
                            Text("96 kHz").tag(96000.0)
                            Text("176.4 kHz").tag(176400.0)
                            Text("192 kHz").tag(192000.0)
                        }.frame(width: 145)
                        Picker("Buffer", selection: $ctl.bufferFrames) {
                            Text("32").tag(UInt32(32))
                            Text("64").tag(UInt32(64))
                            Text("128").tag(UInt32(128))
                            Text("256").tag(UInt32(256))
                        }.frame(width: 110)
                        Toggle("Require Headphones", isOn: $ctl.requireHeadphones)
                            .disabled(ctl.classroomLocked)
                            .help("Refuse built-in speakers to prevent acoustic feedback")
                        if !ctl.classroomLocked {
                            Toggle("Aux Only", isOn: $ctl.noPrimaryOut)
                        }
                        Spacer()
                        Button("Refresh") { ctl.refreshDevices(); ctl.refreshMidiPorts() }
                    }
                    if !ctl.classroomLocked && ctl.stemsMode {
                        HStack(spacing: 12) {
                            Picker("Stem Layout", selection: $ctl.stemLayout) {
                                Text("Stereo 12ch").tag(0)
                                Text("Mono 6ch").tag(1)
                                Text("Compact 4ch (K/S/H/T)").tag(2)
                            }.frame(width: 245)
                            Stepper("Start Ch: \(ctl.stemStartCh)", value: $ctl.stemStartCh, in: 1...32)
                            Spacer()
                        }
                    }
                }

                // Presets & Synthesis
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
                        if !ctl.selectedPresetDesc.isEmpty {
                            Text(ctl.selectedPresetDesc)
                                .font(.caption)
                                .foregroundColor(.secondary)
                        }
                        HStack(spacing: 10) {
                            Picker("Voice", selection: $ctl.voiceId) {
                                ForEach(0..<voiceOptions.count, id: \.self) { i in
                                    Text(voiceOptions[i]).tag(i)
                                }
                            }
                            .onChange(of: ctl.voiceId) { ctl.pushLiveParams() }
                            .frame(width: 175)
                            Toggle("Bypass", isOn: $ctl.bypass).onChange(of: ctl.bypass) { ctl.pushLiveParams() }
                            Toggle("Mute Wet", isOn: $ctl.muteWetBypass).onChange(of: ctl.muteWetBypass) { ctl.pushLiveParams() }
                            Toggle("Mute P", isOn: $ctl.percMute).onChange(of: ctl.percMute) { ctl.pushLiveParams() }
                            Toggle("Mute T", isOn: $ctl.tonalMute).onChange(of: ctl.tonalMute) { ctl.pushLiveParams() }
                            Toggle("Breath", isOn: $ctl.breathBypass).onChange(of: ctl.breathBypass) { ctl.pushLiveParams() }
                            Toggle("Overlap", isOn: $ctl.allowOverlap).onChange(of: ctl.allowOverlap) { ctl.pushLiveParams() }
                        }
                        HStack(spacing: 14) {
                            sliderCol("Gain dB", $ctl.inputGainDb, -24...36)
                            sliderCol("Out Trim", $ctl.outputTrimDb, -24...24)
                            sliderCol("Dry Mix", $ctl.dryMix, 0...1)
                            sliderCol("Sub", $ctl.subLevel, 0...2)
                            sliderCol("Perc Lvl", $ctl.percLevel, 0...2)
                            sliderCol("Tonal Lvl", $ctl.tonalLevel, 0...2)
                        }
                        HStack(spacing: 14) {
                            sliderCol("Perc Sens", $ctl.percThresh, 0.25...2.5)
                            sliderCol("Tonal dB", $ctl.tonalThreshDb, -75 ... -20)
                            sliderCol("Formant st", $ctl.formantShiftSt, -12...12)
                            sliderCol("Reson Q", $ctl.resonatorQ, 0.25...4.0)
                            sliderCol("Drone Lvl", $ctl.droneLevel, 0...1)
                        }
                        // Drone Hz / Note / Sa-Pa vs Sa-Ma controls
                        HStack(spacing: 12) {
                            Text("Drone Hz").font(.caption.monospaced())
                            Picker("Note", selection: Binding(
                                get: {
                                    kDroneNotes.min(by: { abs($0.hz - ctl.droneHz) < abs($1.hz - ctl.droneHz) })?.hz ?? 130.81
                                },
                                set: { ctl.droneHz = $0; ctl.pushLiveParams() }
                            )) {
                                ForEach(kDroneNotes, id: \.hz) { n in
                                    Text("\(n.label) (\(Int(round(n.hz))))").tag(n.hz)
                                }
                            }.labelsHidden().frame(width: 115)
                            Slider(value: $ctl.droneHz, in: 55...440)
                                .onChange(of: ctl.droneHz) { ctl.pushLiveParams() }
                            Text(String(format: "%.1f Hz", ctl.droneHz)).font(.caption2.monospaced()).frame(width: 60, alignment: .trailing)
                            Picker("", selection: $ctl.droneIsMa) {
                                Text("Sa/Pa").tag(false)
                                Text("Sa/Ma").tag(true)
                            }
                            .pickerStyle(.segmented)
                            .frame(width: 120)
                            .onChange(of: ctl.droneIsMa) { ctl.pushLiveParams() }
                        }
                    }
                }

                // Stage & Extended (hidden when Classroom Lock is active)
                if !ctl.classroomLocked {
                    DisclosureGroup("Stage & Extended (Gate, HPF, Pitch, Drum Thresh, MIDI, Profiles)", isExpanded: $ctl.showExtended) {
                        VStack(alignment: .leading, spacing: 10) {
                            HStack(spacing: 14) {
                                sliderCol("Gate dB", $ctl.noiseGateDb, -90 ... -6)
                                sliderCol("HPF Hz", $ctl.windHpfHz, 5...300)
                                sliderCol("Min F0", $ctl.minF0Hz, 30...200)
                                sliderCol("Max F0", $ctl.maxF0Hz, 200...2000)
                                sliderCol("Voicing D'", $ctl.voicingDPrime, 0.20...0.65)
                                sliderCol("Breath Gn", $ctl.breathGain, 0...2)
                            }
                            HStack(spacing: 14) {
                                sliderCol("Kick Thr", $ctl.kickThresh, 0.25...4.0)
                                sliderCol("Snare Thr", $ctl.snareThresh, 0.25...4.0)
                                sliderCol("Hat Thr", $ctl.hatThresh, 0.25...4.0)
                                sliderCol("Cooldown ms", $ctl.percCooldownMs, 15...200)
                                Toggle("Start Bypassed", isOn: $ctl.startBypassed)
                                Toggle("Auto-Reconnect", isOn: $ctl.autoReconnect)
                            }
                            HStack(spacing: 12) {
                                Toggle("Tonal Only", isOn: $ctl.tonalOnly).onChange(of: ctl.tonalOnly) {
                                    if ctl.tonalOnly && ctl.percOnly { ctl.percOnly = false }
                                    ctl.pushLiveParams()
                                }
                                Toggle("Perc Only", isOn: $ctl.percOnly).onChange(of: ctl.percOnly) {
                                    if ctl.percOnly && ctl.tonalOnly { ctl.tonalOnly = false }
                                    ctl.pushLiveParams()
                                }
                                Spacer()
                                Button(ctl.calibrating ? "Calibrating..." : "Calibrate Room (2s)") { ctl.calibrateRoom() }
                                    .disabled(ctl.calibrating)
                            }
                            Divider()
                            HStack(spacing: 10) {
                                Picker("MIDI Out", selection: $ctl.midiOutTarget) {
                                    Text("Off").tag("")
                                    Text("Virtual Port").tag("virtual")
                                    ForEach(ctl.midiDestinations, id: \.self) { d in Text(d).tag(d) }
                                }.frame(width: 210)
                                Picker("MIDI In", selection: $ctl.midiInTarget) {
                                    Text("Off").tag("")
                                    Text("All Sources").tag("all")
                                    ForEach(ctl.midiSources, id: \.self) { s in Text(s).tag(s) }
                                }.frame(width: 210)
                                Stepper("Bypass CC: \(ctl.bypassCc)", value: $ctl.bypassCc, in: 0...127)
                                Toggle("Toggle", isOn: $ctl.bypassCcToggle)
                            }
                            Divider()
                            HStack(spacing: 10) {
                                Text("Profile").font(.caption.monospaced())
                                TextField("Name", text: $ctl.profileNameInput)
                                    .textFieldStyle(.roundedBorder)
                                    .frame(width: 140)
                                Button("Save Profile") { ctl.saveProfile() }
                                Picker("", selection: $ctl.selectedSavedProfile) {
                                    ForEach(ctl.profiles, id: \.self) { p in Text(p).tag(p) }
                                }.labelsHidden().frame(width: 140)
                                Button("Load Profile") { ctl.loadProfile(ctl.selectedSavedProfile) }
                                    .disabled(ctl.profiles.isEmpty)
                                Spacer()
                            }
                        }
                        .padding(.top, 6)
                    }
                    .padding(8)
                    .background(Color.secondary.opacity(0.08))
                    .cornerRadius(8)
                }
            }
            .padding(16)
        }
        .frame(minWidth: 780, minHeight: 590)
        .sheet(isPresented: $ctl.showSetupGuide) {
            SetupGuideSheet()
        }
    }

    private func meterRow(_ label: String, _ db: Float, peakDb: Float) -> some View {
        HStack {
            Text(label).font(.caption.monospaced()).frame(width: 30, alignment: .trailing)
            ProgressView(value: max(0, min(1, (Double(db) + 60.0) / 60.0)))
                .tint(peakDb > -1 ? .red : (db > -12 ? .yellow : .green))
            Text(String(format: "%5.1f (pk %5.1f)", db, peakDb))
                .font(.caption2.monospaced())
                .frame(width: 112, alignment: .trailing)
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