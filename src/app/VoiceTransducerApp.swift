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
    ("C2", 65.41), ("C#2/Db2", 69.30), ("D2", 73.42), ("D#2/Eb2", 77.78),
    ("E2", 82.41), ("F2", 87.31), ("F#2/Gb2", 92.50), ("G2", 98.00),
    ("G#2/Ab2", 103.83), ("A2", 110.00), ("A#2/Bb2", 116.54), ("B2", 123.47),
    ("C3", 130.81), ("C#3/Db3", 138.59), ("D3", 146.83), ("D#3/Eb3", 155.56),
    ("E3", 164.81), ("F3", 174.61), ("F#3/Gb3", 185.00), ("G3", 196.00),
    ("G#3/Ab3", 207.65), ("A3", 220.00), ("A#3/Bb3", 233.08), ("B3", 246.94),
    ("C4", 261.63)
]

enum AppMode: Int, CaseIterable, Identifiable {
    case simple = 0
    case coach = 1
    case studio = 2
    var id: Int { rawValue }
    var label: String {
        switch self {
        case .simple: return "Simple"
        case .coach:  return "Vocal Coach"
        case .studio: return "Studio Pro"
        }
    }
}

enum VowelVoiceType: String, CaseIterable, Identifiable {
    case bass = "Bass"
    case tenor = "Tenor"
    case alto = "Alto"
    case soprano = "Soprano"
    var id: String { rawValue }
    var f1Scale: Float {
        switch self {
        case .bass:    return 0.88
        case .tenor:   return 1.00
        case .alto:    return 1.12
        case .soprano: return 1.24
        }
    }
    var f2Scale: Float {
        switch self {
        case .bass:    return 0.86
        case .tenor:   return 1.00
        case .alto:    return 1.15
        case .soprano: return 1.28
        }
    }
}

struct PitchPoint: Identifiable {
    let id = UUID()
    let f0: Float
    let voiced: Bool
}

final class EngineController: ObservableObject {
    private var host: OpaquePointer?
    private var timer: Timer?
    private var keyMonitor: Any?
    private var audioPlayer: AVAudioPlayer?
    private var prevKick: UInt64 = 0
    private var prevSnare: UInt64 = 0
    private var prevHat: UInt64 = 0
    private var grHoldTicks: Int = 0
    private var inHoldTicks: Int = 0
    private var outHoldTicks: Int = 0
    private var rawHoldTicks: Int = 0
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
    @Published var selectedInCh: UInt32 = 1
    @Published var selectedOutCh: UInt32 = 1
    @Published var stemStartCh: UInt32 = 1
    @Published var stemLayout: Int = 0  // 0=stereo12, 1=mono6, 2=compact4, 3=stereo8, 4=stereo6_3to8
    @Published var bufferFrames: UInt32 = 64
    @Published var sampleRateChoice: Double = 0  // 0 = Auto/Follow
    @Published var stemsMode: Bool = false
    @Published var requireHeadphones: Bool = true
    @Published var noPrimaryOut: Bool = false
    @Published var startBypassed: Bool = false
    @Published var autoReconnect: Bool = true

    @Published var midiOutTarget: String = ""     // ""=Off, "virtual", or dest name
    @Published var midiInTarget: String = ""      // ""=Off, "all", or source name
    @Published var midiInCh: UInt32 = 0           // 0=All, 1..16
    @Published var midiDrumCh: UInt32 = 1         // 1..16
    @Published var midiTonalCh: UInt32 = 1        // 1..16
    @Published var midiKickNote: UInt32 = 36      // 1..127
    @Published var midiSnareNote: UInt32 = 38     // 1..127
    @Published var midiHatNote: UInt32 = 42       // 1..127
    @Published var midiRetriggerSt: Float = 2.0   // 0.5..12.0 st
    @Published var bypassCc: UInt32 = 64
    @Published var bypassCcToggle: Bool = true
    @Published var bypassNote: UInt32 = 200       // >=128=Off, 0..127=Note-On footswitch
    @Published var dryCc: UInt32 = 1
    @Published var percMuteCc: UInt32 = 65
    @Published var tonalMuteCc: UInt32 = 66
    @Published var subCc: UInt32 = 74
    @Published var kickHzCc: UInt32 = 200
    @Published var kickDecayCc: UInt32 = 200
    @Published var snareHzCc: UInt32 = 200
    @Published var snareDecayCc: UInt32 = 200
    @Published var hatDecayCc: UInt32 = 200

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
    @Published var droneHzText: String = "130.81"
    @Published var droneCents: Float = 0.0
    @Published var droneLevel: Float = 0.0
    @Published var droneIsMa: Bool = false  // false=Sa/Pa (1.5), true=Sa/Ma (4/3)
    @Published var lockTimbre: Bool = false
    @Published var lockCalibration: Bool = false
    @Published var appMode: AppMode = .simple
    @Published var vowelVoiceType: VowelVoiceType = .tenor
    @Published var kickHz: Float = 48.0
    @Published var kickDecayMs: Float = 140.0
    @Published var snareHz: Float = 185.0
    @Published var snareDecayMs: Float = 75.0
    @Published var hatDecayMs: Float = 38.0

    @Published var running: Bool = false
    @Published var recording: Bool = false
    @Published var calibrating: Bool = false
    @Published var clockMismatch: Bool = false
    @Published var engineSr: Double = 48000
    @Published var statusText: String = "Ready"
    @Published var errorBanner: String = ""
    @Published var midiStatus: String = "Off"
    @Published var inDb: Float = -96
    @Published var inRawPeakDb: Float = -96
    @Published var inRawHeldDb: Float = -96
    @Published var inPeakDb: Float = -96
    @Published var inHeldDb: Float = -96
    @Published var outDb: Float = -96
    @Published var outPeakDb: Float = -96
    @Published var outHeldDb: Float = -96
    @Published var grDb: Float = 0
    @Published var grHeldDb: Float = 0
    @Published var f0Hz: Float = 0
    @Published var f1Hz: Float = 500
    @Published var f2Hz: Float = 1500
    @Published var voiced: Bool = false
    @Published var vowelTrail: [TrailPoint] = []
    @Published var pitchHistory: [PitchPoint] = []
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
            if appMode == .studio { appMode = .simple }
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
            let mods = ev.modifierFlags.intersection([.command, .option, .control])
            // Cmd+B always toggles Bypass cleanly even when a button/control has keyboard focus.
            if mods == [.command], let chars = ev.charactersIgnoringModifiers?.lowercased(), chars == "b" {
                self.toggleBypassShortcut()
                return nil
            }
            // Only intercept unmodified Space when no text view or button/control owns focus
            // so VoiceOver and keyboard navigation can activate focused NSButton controls normally.
            if ev.keyCode == 49 && mods.isEmpty {
                if let responder = NSApp.keyWindow?.firstResponder {
                    if responder is NSTextView || responder is NSButton || responder is NSControl {
                        return ev
                    }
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
        if selectedInCh > maxIn {
            selectedInCh = maxIn >= 2 ? 1 : 0
        }
        let maxOutStart = max(1, (currentOut?.outputChannels ?? 2) > 1 ? (currentOut!.outputChannels - 1) : 1)
        if selectedOutCh < 1 || selectedOutCh > maxOutStart { selectedOutCh = 1 }
    }

    func switchToBuiltInMic() {
        if let mic = builtInMic {
            let wasRunning = running
            selectedInId = mic.id
            selectedInCh = mic.inputChannels >= 2 ? 1 : 0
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
        defaults.set(Int(midiInCh), forKey: "vt.midiInCh")
        defaults.set(Int(midiDrumCh), forKey: "vt.midiDrumCh")
        defaults.set(Int(midiTonalCh), forKey: "vt.midiTonalCh")
        defaults.set(Int(midiKickNote), forKey: "vt.midiKickNote")
        defaults.set(Int(midiSnareNote), forKey: "vt.midiSnareNote")
        defaults.set(Int(midiHatNote), forKey: "vt.midiHatNote")
        defaults.set(midiRetriggerSt, forKey: "vt.midiRetriggerSt")
        defaults.set(appMode.rawValue, forKey: "vt.appMode")
        defaults.set(vowelVoiceType.rawValue, forKey: "vt.vowelVoiceType")
        defaults.set(lockTimbre, forKey: "vt.lockTimbre")
        defaults.set(lockCalibration, forKey: "vt.lockCalibration")
        defaults.set(Int(bypassCc), forKey: "vt.bypassCc")
        defaults.set(bypassCcToggle, forKey: "vt.bypassCcToggle")
        defaults.set(Int(bypassNote), forKey: "vt.bypassNote")
        defaults.set(Int(dryCc), forKey: "vt.dryCc")
        defaults.set(Int(percMuteCc), forKey: "vt.percMuteCc")
        defaults.set(Int(tonalMuteCc), forKey: "vt.tonalMuteCc")
        defaults.set(Int(subCc), forKey: "vt.subCc")
        defaults.set(Int(kickHzCc), forKey: "vt.kickHzCc")
        defaults.set(Int(kickDecayCc), forKey: "vt.kickDecayCc")
        defaults.set(Int(snareHzCc), forKey: "vt.snareHzCc")
        defaults.set(Int(snareDecayCc), forKey: "vt.snareDecayCc")
        defaults.set(Int(hatDecayCc), forKey: "vt.hatDecayCc")
        defaults.set(requireHeadphones, forKey: "vt.requireHeadphones")
        defaults.set(stemsMode, forKey: "vt.stemsMode")
        defaults.set(noPrimaryOut, forKey: "vt.noPrimaryOut")
        defaults.set(inputGainDb, forKey: "vt.inputGainDb")
        defaults.set(outputTrimDb, forKey: "vt.outputTrimDb")
        defaults.set(noiseGateDb, forKey: "vt.noiseGateDb")
        defaults.set(windHpfHz, forKey: "vt.windHpfHz")
        defaults.set(tonalThreshDb, forKey: "vt.tonalThreshDb")
        defaults.set(percThresh, forKey: "vt.percThresh")
        defaults.set(kickThresh, forKey: "vt.kickThresh")
        defaults.set(snareThresh, forKey: "vt.snareThresh")
        defaults.set(hatThresh, forKey: "vt.hatThresh")
        defaults.set(percCooldownMs, forKey: "vt.percCooldownMs")
        defaults.set(voicingDPrime, forKey: "vt.voicingDPrime")
        defaults.set(minF0Hz, forKey: "vt.minF0Hz")
        defaults.set(maxF0Hz, forKey: "vt.maxF0Hz")
        defaults.set(voiceId, forKey: "vt.voiceId")
        defaults.set(formantShiftSt, forKey: "vt.formantShiftSt")
        defaults.set(resonatorQ, forKey: "vt.resonatorQ")
        defaults.set(subLevel, forKey: "vt.subLevel")
        defaults.set(breathGain, forKey: "vt.breathGain")
        defaults.set(percLevel, forKey: "vt.percLevel")
        defaults.set(tonalLevel, forKey: "vt.tonalLevel")
        defaults.set(dryMix, forKey: "vt.dryMix")
        defaults.set(droneHz, forKey: "vt.droneHz")
        defaults.set(droneCents, forKey: "vt.droneCents")
        defaults.set(droneLevel, forKey: "vt.droneLevel")
        defaults.set(droneIsMa, forKey: "vt.droneIsMa")
        defaults.set(kickHz, forKey: "vt.kickHz")
        defaults.set(kickDecayMs, forKey: "vt.kickDecayMs")
        defaults.set(snareHz, forKey: "vt.snareHz")
        defaults.set(snareDecayMs, forKey: "vt.snareDecayMs")
        defaults.set(hatDecayMs, forKey: "vt.hatDecayMs")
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
        if defaults.object(forKey: "vt.midiInCh") != nil { midiInCh = UInt32(max(0, min(16, defaults.integer(forKey: "vt.midiInCh")))) }
        if defaults.object(forKey: "vt.midiDrumCh") != nil { midiDrumCh = UInt32(max(1, min(16, defaults.integer(forKey: "vt.midiDrumCh")))) }
        if defaults.object(forKey: "vt.midiTonalCh") != nil { midiTonalCh = UInt32(max(1, min(16, defaults.integer(forKey: "vt.midiTonalCh")))) }
        if defaults.object(forKey: "vt.midiKickNote") != nil { midiKickNote = UInt32(max(1, min(127, defaults.integer(forKey: "vt.midiKickNote")))) }
        if defaults.object(forKey: "vt.midiSnareNote") != nil { midiSnareNote = UInt32(max(1, min(127, defaults.integer(forKey: "vt.midiSnareNote")))) }
        if defaults.object(forKey: "vt.midiHatNote") != nil { midiHatNote = UInt32(max(1, min(127, defaults.integer(forKey: "vt.midiHatNote")))) }
        if defaults.object(forKey: "vt.midiRetriggerSt") != nil { midiRetriggerSt = max(0.5, min(12.0, defaults.float(forKey: "vt.midiRetriggerSt"))) }
        if defaults.object(forKey: "vt.appMode") != nil, let m = AppMode(rawValue: defaults.integer(forKey: "vt.appMode")) { appMode = m }
        if let vt = defaults.string(forKey: "vt.vowelVoiceType"), let v = VowelVoiceType(rawValue: vt) { vowelVoiceType = v }
        if defaults.object(forKey: "vt.lockTimbre") != nil { lockTimbre = defaults.bool(forKey: "vt.lockTimbre") }
        if defaults.object(forKey: "vt.lockCalibration") != nil { lockCalibration = defaults.bool(forKey: "vt.lockCalibration") }
        if defaults.object(forKey: "vt.bypassCc") != nil { bypassCc = UInt32(max(0, min(127, defaults.integer(forKey: "vt.bypassCc")))) }
        if defaults.object(forKey: "vt.bypassCcToggle") != nil { bypassCcToggle = defaults.bool(forKey: "vt.bypassCcToggle") }
        if defaults.object(forKey: "vt.bypassNote") != nil { bypassNote = UInt32(max(0, min(200, defaults.integer(forKey: "vt.bypassNote")))) }
        if defaults.object(forKey: "vt.dryCc") != nil { dryCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.dryCc")))) }
        if defaults.object(forKey: "vt.percMuteCc") != nil { percMuteCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.percMuteCc")))) }
        if defaults.object(forKey: "vt.tonalMuteCc") != nil { tonalMuteCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.tonalMuteCc")))) }
        if defaults.object(forKey: "vt.subCc") != nil { subCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.subCc")))) }
        if defaults.object(forKey: "vt.kickHzCc") != nil { kickHzCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.kickHzCc")))) }
        if defaults.object(forKey: "vt.kickDecayCc") != nil { kickDecayCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.kickDecayCc")))) }
        if defaults.object(forKey: "vt.snareHzCc") != nil { snareHzCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.snareHzCc")))) }
        if defaults.object(forKey: "vt.snareDecayCc") != nil { snareDecayCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.snareDecayCc")))) }
        if defaults.object(forKey: "vt.hatDecayCc") != nil { hatDecayCc = UInt32(max(0, min(200, defaults.integer(forKey: "vt.hatDecayCc")))) }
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
        if defaults.object(forKey: "vt.tonalThreshDb") != nil { tonalThreshDb = defaults.float(forKey: "vt.tonalThreshDb") }
        if defaults.object(forKey: "vt.percThresh") != nil { percThresh = max(0.1, min(4.0, defaults.float(forKey: "vt.percThresh"))) }
        if defaults.object(forKey: "vt.kickThresh") != nil { kickThresh = max(0.25, min(4.0, defaults.float(forKey: "vt.kickThresh"))) }
        if defaults.object(forKey: "vt.snareThresh") != nil { snareThresh = max(0.25, min(4.0, defaults.float(forKey: "vt.snareThresh"))) }
        if defaults.object(forKey: "vt.hatThresh") != nil { hatThresh = max(0.25, min(4.0, defaults.float(forKey: "vt.hatThresh"))) }
        if defaults.object(forKey: "vt.percCooldownMs") != nil { percCooldownMs = max(15.0, min(200.0, defaults.float(forKey: "vt.percCooldownMs"))) }
        if defaults.object(forKey: "vt.voicingDPrime") != nil { voicingDPrime = max(0.20, min(0.65, defaults.float(forKey: "vt.voicingDPrime"))) }
        if defaults.object(forKey: "vt.minF0Hz") != nil { minF0Hz = max(30.0, min(200.0, defaults.float(forKey: "vt.minF0Hz"))) }
        if defaults.object(forKey: "vt.maxF0Hz") != nil { maxF0Hz = max(200.0, min(2000.0, defaults.float(forKey: "vt.maxF0Hz"))) }
        if lockTimbre {
            if defaults.object(forKey: "vt.voiceId") != nil { voiceId = max(0, min(4, defaults.integer(forKey: "vt.voiceId"))) }
            if defaults.object(forKey: "vt.formantShiftSt") != nil { formantShiftSt = defaults.float(forKey: "vt.formantShiftSt") }
            if defaults.object(forKey: "vt.resonatorQ") != nil { resonatorQ = defaults.float(forKey: "vt.resonatorQ") }
            if defaults.object(forKey: "vt.subLevel") != nil { subLevel = defaults.float(forKey: "vt.subLevel") }
            if defaults.object(forKey: "vt.breathGain") != nil { breathGain = defaults.float(forKey: "vt.breathGain") }
            if defaults.object(forKey: "vt.percLevel") != nil { percLevel = defaults.float(forKey: "vt.percLevel") }
            if defaults.object(forKey: "vt.tonalLevel") != nil { tonalLevel = defaults.float(forKey: "vt.tonalLevel") }
            if defaults.object(forKey: "vt.dryMix") != nil { dryMix = defaults.float(forKey: "vt.dryMix") }
        }
        if defaults.object(forKey: "vt.droneHz") != nil {
            let hz = defaults.float(forKey: "vt.droneHz")
            if hz >= 30 {
                droneHz = hz
                droneHzText = String(format: "%.2f", hz)
            }
        }
        if defaults.object(forKey: "vt.droneLevel") != nil { droneLevel = defaults.float(forKey: "vt.droneLevel") }
        if defaults.object(forKey: "vt.droneCents") != nil { droneCents = defaults.float(forKey: "vt.droneCents") }
        if defaults.object(forKey: "vt.droneIsMa") != nil { droneIsMa = defaults.bool(forKey: "vt.droneIsMa") }
        if defaults.object(forKey: "vt.kickHz") != nil { kickHz = defaults.float(forKey: "vt.kickHz") }
        if defaults.object(forKey: "vt.kickDecayMs") != nil { kickDecayMs = defaults.float(forKey: "vt.kickDecayMs") }
        if defaults.object(forKey: "vt.snareHz") != nil { snareHz = defaults.float(forKey: "vt.snareHz") }
        if defaults.object(forKey: "vt.snareDecayMs") != nil { snareDecayMs = defaults.float(forKey: "vt.snareDecayMs") }
        if defaults.object(forKey: "vt.hatDecayMs") != nil { hatDecayMs = defaults.float(forKey: "vt.hatDecayMs") }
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
        st.midi_in_ch = midiInCh
        st.midi_drum_ch = midiDrumCh
        st.midi_tonal_ch = midiTonalCh
        st.midi_kick_note = midiKickNote
        st.midi_snare_note = midiSnareNote
        st.midi_hat_note = midiHatNote
        st.midi_retrigger_st = midiRetriggerSt
        st.bypass_cc = bypassCc
        st.bypass_cc_toggle = bypassCcToggle ? 1 : 0
        st.bypass_note = bypassNote
        st.dry_cc = dryCc
        st.perc_mute_cc = percMuteCc
        st.tonal_mute_cc = tonalMuteCc
        st.sub_cc = subCc
        st.kick_hz_cc = kickHzCc
        st.kick_decay_cc = kickDecayCc
        st.snare_hz_cc = snareHzCc
        st.snare_decay_cc = snareDecayCc
        st.hat_decay_cc = hatDecayCc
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
        st.dsp.drone_hz = droneHz * pow(2.0, droneCents / 1200.0)
        st.dsp.drone_level = droneLevel
        st.dsp.drone_ratio = droneIsMa ? (4.0 / 3.0) : 1.5
        st.dsp.kick_hz = kickHz
        st.dsp.kick_decay_ms = kickDecayMs
        st.dsp.snare_hz = snareHz
        st.dsp.snare_decay_ms = snareDecayMs
        st.dsp.hat_decay_ms = hatDecayMs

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
        midiInCh = st.midi_in_ch
        midiDrumCh = st.midi_drum_ch >= 1 ? st.midi_drum_ch : 1
        midiTonalCh = st.midi_tonal_ch >= 1 ? st.midi_tonal_ch : 1
        midiKickNote = st.midi_kick_note >= 1 ? st.midi_kick_note : 36
        midiSnareNote = st.midi_snare_note >= 1 ? st.midi_snare_note : 38
        midiHatNote = st.midi_hat_note >= 1 ? st.midi_hat_note : 42
        midiRetriggerSt = st.midi_retrigger_st >= 0.5 ? st.midi_retrigger_st : 2.0
        bypassCc = st.bypass_cc
        bypassCcToggle = (st.bypass_cc_toggle != 0)
        bypassNote = st.bypass_note
        dryCc = st.dry_cc
        percMuteCc = st.perc_mute_cc
        tonalMuteCc = st.tonal_mute_cc
        subCc = st.sub_cc
        kickHzCc = st.kick_hz_cc
        kickDecayCc = st.kick_decay_cc
        snareHzCc = st.snare_hz_cc
        snareDecayCc = st.snare_decay_cc
        hatDecayCc = st.hat_decay_cc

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
        droneHzText = String(format: "%.2f", droneHz)
        droneCents = 0.0
        droneLevel = st.dsp.drone_level
        droneIsMa = st.dsp.drone_ratio < 1.42
        kickHz = st.dsp.kick_hz > 0 ? st.dsp.kick_hz : 48.0
        kickDecayMs = st.dsp.kick_decay_ms > 0 ? st.dsp.kick_decay_ms : 140.0
        snareHz = st.dsp.snare_hz > 0 ? st.dsp.snare_hz : 185.0
        snareDecayMs = st.dsp.snare_decay_ms > 0 ? st.dsp.snare_decay_ms : 75.0
        hatDecayMs = st.dsp.hat_decay_ms > 0 ? st.dsp.hat_decay_ms : 38.0
        syncingFromHost = false
        pushLiveParams()
        profileNameInput = name
        statusText = "Loaded profile '\(name)'"
        errorBanner = ""
    }

    private struct LockedSnapshot {
        let keepTimbre: Bool
        let keepCal: Bool
        let voiceId: Int
        let formantShiftSt: Float
        let resonatorQ: Float
        let subLevel: Float
        let breathGain: Float
        let percLevel: Float
        let tonalLevel: Float
        let dryMix: Float
        let inputGainDb: Float
        let outputTrimDb: Float
        let noiseGateDb: Float
        let windHpfHz: Float
        let tonalThreshDb: Float
        let percThresh: Float
        let kickThresh: Float
        let snareThresh: Float
        let hatThresh: Float
        let percCooldownMs: Float
        let voicingDPrime: Float
    }

    private func captureLocked() -> LockedSnapshot {
        LockedSnapshot(
            keepTimbre: lockTimbre, keepCal: lockCalibration,
            voiceId: voiceId, formantShiftSt: formantShiftSt, resonatorQ: resonatorQ,
            subLevel: subLevel, breathGain: breathGain, percLevel: percLevel,
            tonalLevel: tonalLevel, dryMix: dryMix,
            inputGainDb: inputGainDb, outputTrimDb: outputTrimDb,
            noiseGateDb: noiseGateDb, windHpfHz: windHpfHz,
            tonalThreshDb: tonalThreshDb, percThresh: percThresh,
            kickThresh: kickThresh, snareThresh: snareThresh, hatThresh: hatThresh,
            percCooldownMs: percCooldownMs, voicingDPrime: voicingDPrime
        )
    }

    private func restoreLocked(_ snap: LockedSnapshot) {
        guard snap.keepTimbre || snap.keepCal else { return }
        syncingFromHost = true
        if snap.keepTimbre {
            voiceId = snap.voiceId; formantShiftSt = snap.formantShiftSt; resonatorQ = snap.resonatorQ
            subLevel = snap.subLevel; breathGain = snap.breathGain; percLevel = snap.percLevel
            tonalLevel = snap.tonalLevel; dryMix = snap.dryMix
        }
        if snap.keepCal {
            inputGainDb = snap.inputGainDb; outputTrimDb = snap.outputTrimDb
            noiseGateDb = snap.noiseGateDb; windHpfHz = snap.windHpfHz
            tonalThreshDb = snap.tonalThreshDb; percThresh = snap.percThresh
            kickThresh = snap.kickThresh; snareThresh = snap.snareThresh; hatThresh = snap.hatThresh
            percCooldownMs = snap.percCooldownMs; voicingDPrime = snap.voicingDPrime
        }
        syncingFromHost = false
        pushLiveParams()
    }

    func applyPreset(_ name: String) {
        let snap = captureLocked()
        selectedPreset = name
        if let h = host {
            vt_host_apply_preset(h, name)
            syncKnobsFromHost()
            restoreLocked(snap)
        }
        persistSettings()
    }

    func commitDroneHzText() {
        let cleaned = droneHzText.trimmingCharacters(in: .whitespacesAndNewlines)
        if let val = Float(cleaned), val.isFinite {
            droneHz = max(30.0, min(1000.0, val))
            droneCents = 0.0
            droneHzText = String(format: "%.2f", droneHz)
            pushLiveParams()
        } else {
            droneHzText = String(format: "%.2f", droneHz)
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
        droneHzText = String(format: "%.2f", droneHz)
        droneCents = 0.0
        droneLevel = cfg.drone_level
        droneIsMa = cfg.drone_ratio < 1.42
        kickHz = cfg.kick_hz > 0 ? cfg.kick_hz : 48.0
        kickDecayMs = cfg.kick_decay_ms > 0 ? cfg.kick_decay_ms : 140.0
        snareHz = cfg.snare_hz > 0 ? cfg.snare_hz : 185.0
        snareDecayMs = cfg.snare_decay_ms > 0 ? cfg.snare_decay_ms : 75.0
        hatDecayMs = cfg.hat_decay_ms > 0 ? cfg.hat_decay_ms : 38.0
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
            var percThr: Float = 1.0
            var errBuf = [CChar](repeating: 0, count: 256)
            let ok = vt_host_calibrate_room(inId, outId, inCh, 2.0, gainDb, &gate, &hpf, &thresh, &percThr, &errBuf, errBuf.count)
            DispatchQueue.main.async {
                guard let self = self else { return }
                self.calibrating = false
                if ok != 0 {
                    self.noiseGateDb = gate
                    self.windHpfHz = hpf
                    self.tonalThreshDb = thresh
                    self.percThresh = percThr
                    self.pushLiveParams()
                    self.persistSettings()
                    self.statusText = String(format: "Calibrated: Gate %.0f dB, HPF %.0f Hz, Thresh %.0f dB, Perc %.2fx", gate, hpf, thresh, percThr)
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
            if appMode == .studio { appMode = .simple }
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
        opts.midi_in_ch = midiInCh
        opts.midi_drum_ch = midiDrumCh
        opts.midi_tonal_ch = midiTonalCh
        opts.midi_kick_note = midiKickNote
        opts.midi_snare_note = midiSnareNote
        opts.midi_hat_note = midiHatNote
        opts.midi_retrigger_st = midiRetriggerSt
        opts.bypass_cc = bypassCc
        opts.bypass_cc_toggle = bypassCcToggle ? 1 : 0
        opts.bypass_note = bypassNote
        opts.dry_cc = dryCc
        opts.perc_mute_cc = percMuteCc
        opts.tonal_mute_cc = tonalMuteCc
        opts.sub_cc = subCc
        opts.kick_hz_cc = kickHzCc
        opts.kick_decay_cc = kickDecayCc
        opts.snare_hz_cc = snareHzCc
        opts.snare_decay_cc = snareDecayCc
        opts.hat_decay_cc = hatDecayCc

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
        vt_host_set_drone_full(h, droneHz * pow(2.0, droneCents / 1200.0), droneLevel, droneIsMa ? (4.0 / 3.0) : 1.5)
        vt_host_set_drum_tuning(h, kickHz, kickDecayMs, snareHz, snareDecayMs, hatDecayMs)
    }

    func toggleRecording() {
        guard let h = host else { return }
        if recording {
            vt_host_stop_recording(h)
            recording = false
            let name = URL(fileURLWithPath: lastRecordedPath).lastPathComponent
            statusText = name.isEmpty ? "Saved take" : "Saved take: \(name)"
            return
        }
        // Instant non-blocking take save into ~/Music/VoiceTransducer/
        let fm = FileManager.default
        let musicDir = fm.urls(for: .musicDirectory, in: .userDomainMask).first
            ?? fm.homeDirectoryForCurrentUser.appendingPathComponent("Music")
        let takesDir = musicDir.appendingPathComponent("VoiceTransducer", isDirectory: true)
        do {
            try fm.createDirectory(at: takesDir, withIntermediateDirectories: true)
        } catch {
            errorBanner = "Could not create ~/Music/VoiceTransducer: \(error.localizedDescription)"
            return
        }
        let formatter = DateFormatter()
        formatter.dateFormat = "yyyyMMdd_HHmmss"
        let baseName = "VoiceTransducer_\(formatter.string(from: Date()))"
        var url = takesDir.appendingPathComponent("\(baseName).wav")
        var suffix = 2
        while fm.fileExists(atPath: url.path) {
            url = takesDir.appendingPathComponent("\(baseName)_\(suffix).wav")
            suffix += 1
        }
        var errBuf = [CChar](repeating: 0, count: 512)
        if vt_host_start_recording(h, url.path, &errBuf, errBuf.count) != 0 {
            recording = true
            lastRecordedPath = url.path
            statusText = "Recording \(url.lastPathComponent)"
        } else {
            errorBanner = String(cString: errBuf)
        }
    }

    func saveLastRecordingAs() {
        guard !lastRecordedPath.isEmpty else { return }
        let src = URL(fileURLWithPath: lastRecordedPath)
        guard FileManager.default.fileExists(atPath: src.path) else {
            errorBanner = "Take file no longer exists on disk."
            return
        }
        let panel = NSSavePanel()
        panel.nameFieldStringValue = src.lastPathComponent
        panel.directoryURL = src.deletingLastPathComponent()
        if panel.runModal() == .OK, let dst = panel.url {
            do {
                if FileManager.default.fileExists(atPath: dst.path) {
                    try FileManager.default.removeItem(at: dst)
                }
                try FileManager.default.copyItem(at: src, to: dst)
                lastRecordedPath = dst.path
                statusText = "Saved take to \(dst.lastPathComponent)"
            } catch {
                errorBanner = "Save As failed: \(error.localizedDescription)"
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
                    let snap = captureLocked()
                    selectedPreset = p
                    syncKnobsFromHost()
                    restoreLocked(snap)
                }
            }
        }
        inDb = max(-96, st.in_db)
        inRawPeakDb = max(-96, st.in_raw_peak_db)
        inPeakDb = max(-96, st.in_peak_db)
        outDb = max(-96, st.out_db)
        outPeakDb = max(-96, st.out_peak_db)
        grDb = st.gr_db
        // 1.5 s peak-hold @ 50 ms tick = 30 ticks
        if inRawPeakDb >= inRawHeldDb {
            inRawHeldDb = inRawPeakDb
            rawHoldTicks = 30
        } else if rawHoldTicks > 0 {
            rawHoldTicks -= 1
        } else {
            inRawHeldDb = max(-96, inRawHeldDb - 0.8)
        }
        if inPeakDb >= inHeldDb {
            inHeldDb = inPeakDb
            inHoldTicks = 30
        } else if inHoldTicks > 0 {
            inHoldTicks -= 1
        } else {
            inHeldDb = max(-96, inHeldDb - 0.8)
        }
        if outPeakDb >= outHeldDb {
            outHeldDb = outPeakDb
            outHoldTicks = 30
        } else if outHoldTicks > 0 {
            outHoldTicks -= 1
        } else {
            outHeldDb = max(-96, outHeldDb - 0.8)
        }
        if grDb < grHeldDb {
            grHeldDb = grDb
            grHoldTicks = 30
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
        pitchHistory.append(PitchPoint(f0: f0Hz, voiced: voiced))
        if pitchHistory.count > 120 { pitchHistory.removeFirst(pitchHistory.count - 120) }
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
    var voiceType: VowelVoiceType = .tenor
    var mapHeight: CGFloat = 118

    var body: some View {
        Canvas { ctx, size in
            ctx.fill(Path(CGRect(origin: .zero, size: size)), with: .color(Color(white: 0.12)))
            let baseTargets: [(String, Float, Float)] = [
                ("oo", 300, 820), ("oh", 460, 920), ("ah", 730, 1180),
                ("eh", 530, 1840), ("ee", 270, 2290)
            ]
            let targets: [(String, Float, Float)] = baseTargets.map {
                ($0.0, $0.1 * voiceType.f1Scale, $0.2 * voiceType.f2Scale)
            }
            func mapPoint(_ f1v: Float, _ f2v: Float) -> CGPoint {
                let x = CGFloat(1.0 - max(0, min(1, (f2v - 600) / 2600))) * (size.width - 36) + 18
                let y = CGFloat(max(0, min(1, (f1v - 220) / 760))) * (size.height - 32) + 16
                return CGPoint(x: x, y: y)
            }
            for (label, tf1, tf2) in targets {
                let pt = mapPoint(tf1, tf2)
                let box = CGRect(x: pt.x - 18, y: pt.y - 12, width: 36, height: 24)
                ctx.fill(Path(roundedRect: box, cornerRadius: 5), with: .color(Color.white.opacity(0.11)))
                ctx.stroke(Path(roundedRect: box, cornerRadius: 5), with: .color(Color.white.opacity(0.26)), lineWidth: 1)
                ctx.draw(Text(label).font(.caption2.bold()).foregroundColor(.white.opacity(0.8)), at: pt)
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
        .frame(height: mapHeight)
        .cornerRadius(8)
        .accessibilityLabel("Vowel target map for \(voiceType.rawValue) voice showing F1 \(Int(f1)) hertz and F2 \(Int(f2)) hertz")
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

struct PitchTraceView: View {
    let history: [PitchPoint]
    var minF0Hz: Float = 55.0
    var maxF0Hz: Float = 1400.0

    var body: some View {
        Canvas { ctx, size in
            ctx.fill(Path(CGRect(origin: .zero, size: size)), with: .color(Color(white: 0.10)))
            let obsMax = history.filter(\.voiced).map(\.f0).max() ?? 0
            let loHz = max(30.0, min(55.0, minF0Hz))
            let hiHz = max(880.0, max(maxF0Hz, obsMax) * 1.06)
            let lo = log2(loHz)
            let hi = log2(hiHz)
            let allRefs: [(String, Float)] = [
                ("C2", 65.41), ("C3", 130.81), ("C4", 261.63),
                ("C5", 523.25), ("C6", 1046.50), ("F6", 1396.91), ("C7", 2093.00)
            ]
            let refs = allRefs.filter { $0.1 >= loHz && $0.1 <= hiHz }
            func yFor(_ hz: Float) -> CGFloat {
                let norm = max(0, min(1, (log2(max(loHz, hz)) - lo) / max(0.01, hi - lo)))
                return (1.0 - CGFloat(norm)) * (size.height - 20) + 10
            }
            for (lbl, hz) in refs {
                let y = yFor(hz)
                var line = Path()
                line.move(to: CGPoint(x: 0, y: y))
                line.addLine(to: CGPoint(x: size.width, y: y))
                ctx.stroke(line, with: .color(Color.white.opacity(0.12)), lineWidth: 1)
                ctx.draw(Text(lbl).font(.caption2.monospaced()).foregroundColor(.white.opacity(0.45)),
                         at: CGPoint(x: 18, y: y - 7))
            }
            guard history.count > 1 else { return }
            let dx = size.width / CGFloat(max(1, history.count - 1))
            var path = Path()
            var drawing = false
            for (i, p) in history.enumerated() {
                if p.voiced && p.f0 >= 30 {
                    let pt = CGPoint(x: CGFloat(i) * dx, y: yFor(p.f0))
                    if !drawing {
                        path.move(to: pt)
                        drawing = true
                    } else {
                        path.addLine(to: pt)
                    }
                } else {
                    drawing = false
                }
            }
            ctx.stroke(path, with: .color(.mint), lineWidth: 2.5)
        }
        .cornerRadius(10)
        .accessibilityLabel("Pitch history trace scaled up to \(Int(max(880, maxF0Hz))) hertz")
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
                    Text("2. DAW Plugins: VST3 Multi-Out & AudioUnit v2").font(.headline)
                    Text("Copy VoiceTransducer.vst3 into:\n  ~/Library/Audio/Plug-Ins/VST3/ (1 stereo in, 6 stereo stem outs: Mix/Kick/Snare/Hat/Tonal/Dry)\nCopy VoiceTransducer.component into:\n  ~/Library/Audio/Plug-Ins/Components/\nClear quarantine if blocked (or run First-Time Open helper in the DMG).")
                        .font(.caption.monospaced())
                    Divider()
                    Text("3. BlackHole 16ch Virtual Routing (Optional for Stems)").font(.headline)
                    Text("Install via Existential Audio GUI .pkg installer (https://existential.audio/blackhole/) or Homebrew:\n  brew install blackhole-16ch\nSet both your interface and BlackHole to 48 kHz in Audio MIDI Setup to avoid resampling.")
                        .font(.caption)
                    Divider()
                    Text("4. Ableton Live Stem Channels").font(.headline)
                    Text("• stereo12 (12 ch): 1-2 Mix, 3-4 Kick, 5-6 Snare, 7-8 Hat, 9-10 Tonal, 11-12 Dry\n• stereo8 (8 ch): 1-2 Kick, 3-4 Snare, 5-6 Hat, 7-8 Tonal\n• stereo6_3to8 (6 ch): 3-4 Kick, 5-6 Snare+Hat, 7-8 Tonal (defaults to Start Ch 3)\n• mono6 (6 ch): 1 Mix, 2 Kick, 3 Snare, 4 Hat, 5 Tonal, 6 Dry\n• compact4 (4 ch): Kick, Snare, Hat, Tonal (e.g. BlackHole 3-6 with Stem Start Ch = 3)")
                        .font(.caption.monospaced())
                    Divider()
                    Text("5. Shortcuts & Safety").font(.headline)
                    Text("• Press Cmd+B (or Spacebar when no button/text field is focused) to toggle Bypass.\n• Keep 'Require Headphones' ON to prevent built-in speaker feedback.\n• Avoid AirPods / Bluetooth headsets for live vocal monitoring (100-250 ms lag).")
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

    private var availableModes: [AppMode] {
        ctl.classroomLocked ? [.simple, .coach] : AppMode.allCases
    }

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

                    Picker("Mode", selection: $ctl.appMode) {
                        ForEach(availableModes) { mode in
                            Text(mode.label).tag(mode)
                        }
                    }
                    .pickerStyle(.segmented)
                    .labelsHidden()
                    .frame(width: ctl.classroomLocked ? 190 : 275)
                    .onChange(of: ctl.appMode) { _ in ctl.persistSettings() }
                    .accessibilityLabel("Workspace mode: Simple, Vocal Coach, or Studio Pro")

                    // Stage-readable LIVE / BYPASSED badge
                    Button(action: { ctl.toggleBypassShortcut() }) {
                        Text(ctl.bypass ? "BYPASSED" : (ctl.running ? "LIVE" : "STANDBY"))
                            .font(.system(.caption, design: .rounded).bold())
                            .frame(minWidth: 82)
                            .padding(.vertical, 6)
                            .background(ctl.bypass ? Color.orange : (ctl.running ? Color.green : Color.gray.opacity(0.3)))
                            .foregroundColor(ctl.bypass || ctl.running ? .black : .primary)
                            .cornerRadius(6)
                    }
                    .buttonStyle(.plain)
                    .help("Click or press Cmd+B / Spacebar to toggle bypass")
                    .accessibilityLabel("Bypass status \(ctl.bypass ? "bypassed" : "live"). Press Command B to toggle.")

                    if !ctl.classroomLocked {
                        Button("Guide") { ctl.showSetupGuide = true }
                            .help("Open Setup & Ableton Guide")
                    }

                    Button(action: { ctl.toggleStartStop() }) {
                        Label(ctl.running ? "Stop" : "Start Live", systemImage: ctl.running ? "stop.fill" : "play.fill")
                            .frame(minWidth: 100)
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

                switch ctl.appMode {
                case .simple:
                    simpleModeView
                case .coach:
                    vocalCoachInlineView
                case .studio:
                    studioProModeView
                }
            }
            .padding(16)
        }
        .frame(minWidth: 780, minHeight: 560)
        .sheet(isPresented: $ctl.showSetupGuide) {
            SetupGuideSheet()
        }
    }

    private var recordControlsBar: some View {
        HStack(spacing: 8) {
            Button(action: { ctl.toggleRecording() }) {
                Label(ctl.recording ? String(format: "Stop Recording (%.1fs)", ctl.recordedSec) : "Instant Record WAV",
                      systemImage: ctl.recording ? "stop.circle.fill" : "record.circle")
            }
            .buttonStyle(.borderedProminent)
            .tint(ctl.recording ? .red : .accentColor)
            .disabled(!ctl.running && !ctl.recording)
            .help("Saves timestamped WAV immediately to ~/Music/VoiceTransducer/ with no blocking save dialog")

            if !ctl.lastRecordedPath.isEmpty && !ctl.recording {
                Button(action: { ctl.playLastRecording() }) {
                    Label("Play Take", systemImage: "play.circle")
                }
                .accessibilityLabel("Play last recorded WAV take")

                Button(action: { ctl.saveLastRecordingAs() }) {
                    Label("Save As...", systemImage: "square.and.arrow.down")
                }
                .accessibilityLabel("Save last recorded WAV take to a chosen folder")
            }
        }
    }

    private var simpleModeView: some View {
        let pc = ctl.pitchNoteAndCents
        return VStack(alignment: .leading, spacing: 14) {
            GroupBox("Quick Setup") {
                Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 10) {
                    GridRow {
                        Text("Mic").frame(width: 90, alignment: .trailing)
                        Picker("Mic", selection: $ctl.selectedInId) {
                            ForEach(ctl.inputDevices) { d in
                                Text("\(d.name) (\(d.inputChannels)ch)").tag(d.id)
                            }
                        }.labelsHidden().onChange(of: ctl.selectedInId) { _ in ctl.clampChannelSelections() }
                        Button(ctl.calibrating ? "Calibrating..." : "Calibrate Mic & Room") {
                            ctl.calibrateRoom()
                        }
                        .disabled(ctl.calibrating)
                        .accessibilityLabel("One-click Calibrate Mic and Room")
                    }
                    GridRow {
                        Text("Headphones").frame(width: 90, alignment: .trailing)
                        Picker("Headphones", selection: $ctl.selectedOutId) {
                            ForEach(ctl.outputDevices) { d in
                                Text(d.name).tag(d.id)
                            }
                        }.labelsHidden().onChange(of: ctl.selectedOutId) { _ in ctl.clampChannelSelections() }
                        Toggle("Require Headphones", isOn: $ctl.requireHeadphones)
                            .disabled(ctl.classroomLocked)
                    }
                    GridRow {
                        Text("Preset").frame(width: 90, alignment: .trailing)
                        Picker("Preset", selection: Binding(
                            get: { ctl.selectedPreset },
                            set: { ctl.applyPreset($0) }
                        )) {
                            ForEach(ctl.presets) { p in
                                Text(p.name).tag(p.name)
                            }
                        }.labelsHidden()
                        Button("Refresh") { ctl.refreshDevices() }
                    }
                }
                if !ctl.selectedPresetDesc.isEmpty {
                    Text(ctl.selectedPresetDesc)
                        .font(.callout)
                        .foregroundColor(.secondary)
                        .padding(.top, 4)
                }
            }

            GroupBox("Essential Controls") {
                VStack(alignment: .leading, spacing: 12) {
                    HStack(spacing: 24) {
                        VStack(alignment: .leading, spacing: 4) {
                            Text(String(format: "Mic Volume: %+.1f dB", ctl.inputGainDb))
                                .font(.callout.monospaced())
                            Slider(value: $ctl.inputGainDb, in: -24...36)
                                .onChange(of: ctl.inputGainDb) { _ in ctl.pushLiveParams() }
                        }
                        VStack(alignment: .leading, spacing: 4) {
                            Text(String(format: "Voice Blend: %.0f%%", ctl.dryMix * 100.0))
                                .font(.callout.monospaced())
                            Slider(value: $ctl.dryMix, in: 0...1)
                                .onChange(of: ctl.dryMix) { _ in ctl.pushLiveParams() }
                        }
                    }
                    HStack(spacing: 12) {
                        Toggle("Bypass", isOn: $ctl.bypass)
                            .toggleStyle(.switch)
                            .onChange(of: ctl.bypass) { _ in ctl.pushLiveParams() }
                        Spacer()
                        recordControlsBar
                    }
                }
            }

            GroupBox("Live Pitch & Drum Activity") {
                HStack(spacing: 20) {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(ctl.voiced ? pc.note : "--")
                            .font(.system(size: 48, weight: .bold, design: .rounded))
                            .foregroundColor(ctl.voiced ? (abs(pc.cents) < 15 ? .green : .orange) : .secondary)
                        Text(ctl.voiced ? "\(pc.cents >= 0 ? "+" : "")\(pc.cents) cents" : "Sing or hum into your mic")
                            .font(.caption.monospaced())
                            .foregroundColor(.secondary)
                        CentsTunerBar(cents: pc.cents, active: ctl.voiced)
                            .frame(maxWidth: 280)
                    }
                    Spacer()
                    HStack(spacing: 12) {
                        badge("K", ctl.kickFlash, .orange)
                        badge("S", ctl.snareFlash, .yellow)
                        badge("H", ctl.hatFlash, .cyan)
                    }
                }
                .padding(.vertical, 4)
            }
        }
    }

    private var vocalCoachInlineView: some View {
        let pc = ctl.pitchNoteAndCents
        return VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 20) {
                VStack(spacing: 8) {
                    Text(ctl.voiced ? pc.note : "--")
                        .font(.system(size: 92, weight: .bold, design: .rounded))
                        .foregroundColor(ctl.voiced ? (abs(pc.cents) < 15 ? .green : .orange) : .secondary)
                    Text(ctl.voiced ? String(format: "%@%d cents  •  %.1f Hz", pc.cents >= 0 ? "+" : "", pc.cents, ctl.f0Hz) : "Sing or hum a note")
                        .font(.title3.monospaced())
                        .foregroundColor(ctl.voiced ? (abs(pc.cents) < 15 ? .green : .orange) : .secondary)
                    CentsTunerBar(cents: pc.cents, active: ctl.voiced)
                        .frame(height: 26)
                }
                .frame(maxWidth: .infinity)

                VStack(alignment: .leading, spacing: 6) {
                    HStack {
                        Text("Vowel Targets").font(.caption.bold()).foregroundColor(.secondary)
                        Spacer()
                        Picker("Voice Type", selection: $ctl.vowelVoiceType) {
                            ForEach(VowelVoiceType.allCases) { vt in
                                Text(vt.rawValue).tag(vt)
                            }
                        }
                        .pickerStyle(.segmented)
                        .labelsHidden()
                        .frame(width: 240)
                        .onChange(of: ctl.vowelVoiceType) { _ in ctl.persistSettings() }
                    }
                    VowelMapView(f1: ctl.f1Hz, f2: ctl.f2Hz, voiced: ctl.voiced,
                                 showWhisper: ctl.showWhisperCursor, trail: ctl.vowelTrail,
                                 voiceType: ctl.vowelVoiceType, mapHeight: 190)
                        .frame(minWidth: 280, idealWidth: 340, maxWidth: 420)
                }
            }

            VStack(alignment: .leading, spacing: 4) {
                HStack {
                    Text("Pitch History Trace (up to \(Int(max(880, ctl.maxF0Hz))) Hz)")
                        .font(.caption.bold()).foregroundColor(.secondary)
                    Spacer()
                    Text(ctl.voiced ? String(format: "F1 %d Hz  •  F2 %d Hz", Int(ctl.f1Hz), Int(ctl.f2Hz)) : "Idle")
                        .font(.caption2.monospaced()).foregroundColor(.secondary)
                }
                PitchTraceView(history: ctl.pitchHistory, minF0Hz: ctl.minF0Hz, maxF0Hz: ctl.maxF0Hz)
                    .frame(minHeight: 170, idealHeight: 220, maxHeight: 360)
            }

            GroupBox("Inline Coach Controls") {
                VStack(alignment: .leading, spacing: 10) {
                    HStack(spacing: 12) {
                        Picker("Preset", selection: Binding(
                            get: { ctl.selectedPreset },
                            set: { ctl.applyPreset($0) }
                        )) {
                            ForEach(ctl.presets) { p in Text(p.name).tag(p.name) }
                        }.frame(width: 190)

                        Toggle("Breath Drill", isOn: $ctl.breathBypass)
                            .onChange(of: ctl.breathBypass) { _ in ctl.pushLiveParams() }
                            .help("Keep formant resonators active on unvoiced breath/whispers")

                        Spacer()
                        recordControlsBar
                    }
                    HStack(spacing: 16) {
                        sliderCol("Dry Mix", $ctl.dryMix, 0...1)
                        sliderCol("Drone Lvl", $ctl.droneLevel, 0...1)
                        Picker("Drone Note", selection: Binding(
                            get: {
                                kDroneNotes.min(by: { abs($0.hz - ctl.droneHz) < abs($1.hz - ctl.droneHz) })?.hz ?? 130.81
                            },
                            set: {
                                ctl.droneHz = $0
                                ctl.droneCents = 0
                                ctl.droneHzText = String(format: "%.2f", $0)
                                ctl.pushLiveParams()
                            }
                        )) {
                            ForEach(kDroneNotes, id: \.hz) { n in
                                Text("\(n.label) (\(Int(round(n.hz))))").tag(n.hz)
                            }
                        }.frame(width: 155)
                        Picker("", selection: $ctl.droneIsMa) {
                            Text("Sa/Pa").tag(false)
                            Text("Sa/Ma").tag(true)
                        }
                        .pickerStyle(.segmented)
                        .frame(width: 105)
                        .onChange(of: ctl.droneIsMa) { _ in ctl.pushLiveParams() }
                    }
                }
            }
        }
    }

    private var studioProModeView: some View {
        VStack(alignment: .leading, spacing: 12) {
            // Live Meters + Pitch/Cents Tuner + Vowel Map
            HStack(spacing: 12) {
                VStack(alignment: .leading, spacing: 6) {
                    meterRow("RAW", ctl.inRawPeakDb, peakDb: ctl.inRawHeldDb)
                    meterRow("IN", ctl.inDb, peakDb: ctl.inHeldDb)
                    meterRow("OUT", ctl.outDb, peakDb: ctl.outHeldDb)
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
                    recordControlsBar
                }
                .frame(maxWidth: .infinity)
                VowelMapView(f1: ctl.f1Hz, f2: ctl.f2Hz, voiced: ctl.voiced,
                             showWhisper: ctl.showWhisperCursor, trail: ctl.vowelTrail,
                             voiceType: ctl.vowelVoiceType)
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
                        }.labelsHidden().onChange(of: ctl.selectedInId) { _ in ctl.clampChannelSelections() }
                        Picker("Ch", selection: $ctl.selectedInCh) {
                            Text("All Ch (Downmix)").tag(UInt32(0))
                            ForEach(1...max(1, Int(ctl.currentIn?.inputChannels ?? 1)), id: \.self) { c in
                                Text("Ch \(c)").tag(UInt32(c))
                            }
                        }.frame(width: 145)
                    }
                    if ctl.selectedInCh == 0 && (ctl.currentIn?.inputChannels ?? 1) > 2 {
                        GridRow {
                            Spacer().frame(width: 55)
                            Text("Warning: Summing all \(ctl.currentIn?.inputChannels ?? 0) input channels may include loopbacks or instruments. Select Ch 1 to isolate your vocal mic.")
                                .font(.caption2)
                                .foregroundColor(.orange)
                        }
                    }
                    GridRow {
                        Text("Output").frame(width: 55, alignment: .trailing)
                        Picker("", selection: $ctl.selectedOutId) {
                            ForEach(ctl.outputDevices) { d in
                                Text("\(d.name) [#\(d.id), \(d.outputChannels)ch, \(d.rateLabel)]").tag(d.id)
                            }
                        }.labelsHidden().disabled(ctl.noPrimaryOut).onChange(of: ctl.selectedOutId) { _ in ctl.clampChannelSelections() }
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
                            Text("Stereo 8ch (K/S/H/T)").tag(3)
                            Text("Stereo 6ch (3-8: Kick/Tops/Tonal)").tag(4)
                            Text("Mono 6ch").tag(1)
                            Text("Compact 4ch (K/S/H/T)").tag(2)
                        }
                        .frame(width: 285)
                        .onChange(of: ctl.stemLayout) { layout in
                            if layout == 4 && ctl.stemStartCh == 1 {
                                ctl.stemStartCh = 3
                            }
                            ctl.persistSettings()
                        }
                        Stepper("Start Ch: \(ctl.stemStartCh)", value: $ctl.stemStartCh, in: 1...32)
                        Spacer()
                    }
                }
            }

            // Presets & Synthesis
            GroupBox("Preset & Synthesis") {
                VStack(alignment: .leading, spacing: 8) {
                    HStack(spacing: 8) {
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
                        Toggle("Lock Timbre", isOn: $ctl.lockTimbre)
                            .onChange(of: ctl.lockTimbre) { _ in ctl.persistSettings() }
                            .help("Preserve voice, formants, Q, sub, breath, levels, and dry mix across preset switches")
                        Toggle("Lock Cal", isOn: $ctl.lockCalibration)
                            .onChange(of: ctl.lockCalibration) { _ in ctl.persistSettings() }
                            .help("Preserve gain, trim, gate, HPF, and thresholds across preset switches")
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
                        .onChange(of: ctl.voiceId) { _ in ctl.pushLiveParams() }
                        .frame(width: 175)
                        Toggle("Bypass", isOn: $ctl.bypass).onChange(of: ctl.bypass) { _ in ctl.pushLiveParams() }
                        Toggle("Mute Wet", isOn: $ctl.muteWetBypass).onChange(of: ctl.muteWetBypass) { _ in ctl.pushLiveParams() }
                        Toggle("Mute P", isOn: $ctl.percMute).onChange(of: ctl.percMute) { _ in ctl.pushLiveParams() }
                        Toggle("Mute T", isOn: $ctl.tonalMute).onChange(of: ctl.tonalMute) { _ in ctl.pushLiveParams() }
                            .help("Mutes tracked vocal synth while keeping reference drone active")
                        Toggle("Breath", isOn: $ctl.breathBypass).onChange(of: ctl.breathBypass) { _ in ctl.pushLiveParams() }
                        Toggle("Overlap", isOn: $ctl.allowOverlap).onChange(of: ctl.allowOverlap) { _ in ctl.pushLiveParams() }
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
                        sliderCol("Perc Thresh", $ctl.percThresh, 0.1...4.0)
                        sliderCol("Tonal dB", $ctl.tonalThreshDb, -75 ... -20)
                        sliderCol("Formant st", $ctl.formantShiftSt, -12...12)
                        sliderCol("Reson Q", $ctl.resonatorQ, 0.25...4.0)
                        sliderCol("Drone Lvl", $ctl.droneLevel, 0...1)
                    }
                    // Drone Hz (typed + slider) / Chromatic Note / Cents Fine-Tune / Sa-Pa vs Sa-Ma controls
                    HStack(spacing: 8) {
                        Text("Drone").font(.caption.monospaced())
                        Picker("Note", selection: Binding(
                            get: {
                                kDroneNotes.min(by: { abs($0.hz - ctl.droneHz) < abs($1.hz - ctl.droneHz) })?.hz ?? 130.81
                            },
                            set: {
                                ctl.droneHz = $0
                                ctl.droneCents = 0
                                ctl.droneHzText = String(format: "%.2f", $0)
                                ctl.pushLiveParams()
                            }
                        )) {
                            ForEach(kDroneNotes, id: \.hz) { n in
                                Text("\(n.label) (\(Int(round(n.hz))))").tag(n.hz)
                            }
                        }.labelsHidden().frame(width: 115)
                        TextField("Hz", text: $ctl.droneHzText, onCommit: { ctl.commitDroneHzText() })
                            .textFieldStyle(.roundedBorder)
                            .font(.caption.monospaced())
                            .frame(width: 68)
                            .accessibilityLabel("Drone frequency in hertz")
                        Button("Set") { ctl.commitDroneHzText() }.controlSize(.small)
                        Slider(value: $ctl.droneHz, in: 30...1000)
                            .onChange(of: ctl.droneHz) { v in
                                ctl.droneHzText = String(format: "%.2f", v)
                                ctl.pushLiveParams()
                            }
                        Text("ct").font(.caption2.monospaced())
                        Slider(value: $ctl.droneCents, in: -50...50)
                            .frame(width: 75)
                            .onChange(of: ctl.droneCents) { _ in ctl.pushLiveParams() }
                        Text(String(format: "%+.0fc", ctl.droneCents)).font(.caption2.monospaced()).frame(width: 34, alignment: .trailing)
                        Picker("", selection: $ctl.droneIsMa) {
                            Text("Sa/Pa").tag(false)
                            Text("Sa/Ma").tag(true)
                        }
                        .pickerStyle(.segmented)
                        .frame(width: 102)
                        .onChange(of: ctl.droneIsMa) { _ in ctl.pushLiveParams() }
                    }
                }
            }

            // Stage & Extended (always expanded or toggleable inside Studio Pro)
            if !ctl.classroomLocked {
                DisclosureGroup("Stage & Extended (Gate, HPF, Pitch, Drum Tuning, MIDI, Profiles)", isExpanded: $ctl.showExtended) {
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
                            sliderCol("Kick Hz", $ctl.kickHz, 25...120)
                            sliderCol("Kick Dec", $ctl.kickDecayMs, 30...600)
                            sliderCol("Snare Hz", $ctl.snareHz, 100...400)
                            sliderCol("Snare Dec", $ctl.snareDecayMs, 20...400)
                            sliderCol("Hat Dec", $ctl.hatDecayMs, 10...200)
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
                            Toggle("Tonal Only", isOn: $ctl.tonalOnly).onChange(of: ctl.tonalOnly) { _ in
                                if ctl.tonalOnly && ctl.percOnly { ctl.percOnly = false }
                                ctl.pushLiveParams()
                            }
                            Toggle("Perc Only", isOn: $ctl.percOnly).onChange(of: ctl.percOnly) { _ in
                                if ctl.percOnly && ctl.tonalOnly { ctl.tonalOnly = false }
                                ctl.pushLiveParams()
                            }
                            Spacer()
                            Button(ctl.calibrating ? "Calibrating..." : "Calibrate Mic & Room (2s)") { ctl.calibrateRoom() }
                                .disabled(ctl.calibrating)
                        }
                        Divider()
                        HStack(spacing: 10) {
                            Picker("MIDI Out", selection: $ctl.midiOutTarget) {
                                Text("Off").tag("")
                                Text("Virtual Port").tag("virtual")
                                ForEach(ctl.midiDestinations, id: \.self) { d in Text(d).tag(d) }
                            }.frame(width: 195)
                            Picker("MIDI In", selection: $ctl.midiInTarget) {
                                Text("Off").tag("")
                                Text("All Sources").tag("all")
                                ForEach(ctl.midiSources, id: \.self) { s in Text(s).tag(s) }
                            }.frame(width: 195)
                            Picker("In Ch", selection: $ctl.midiInCh) {
                                Text("All").tag(UInt32(0))
                                ForEach(1...16, id: \.self) { c in Text("Ch \(c)").tag(UInt32(c)) }
                            }.frame(width: 105)
                        }
                        HStack(spacing: 10) {
                            Stepper("Drum Ch: \(ctl.midiDrumCh)", value: $ctl.midiDrumCh, in: 1...16)
                            Stepper("Tonal Ch: \(ctl.midiTonalCh)", value: $ctl.midiTonalCh, in: 1...16)
                            Stepper("Kick Note: \(ctl.midiKickNote)", value: $ctl.midiKickNote, in: 1...127)
                            Stepper("Snare Note: \(ctl.midiSnareNote)", value: $ctl.midiSnareNote, in: 1...127)
                            Stepper("Hat Note: \(ctl.midiHatNote)", value: $ctl.midiHatNote, in: 1...127)
                        }
                        HStack(spacing: 10) {
                            sliderCol("Retrigger st", $ctl.midiRetriggerSt, 0.5...12.0)
                                .frame(width: 210)
                            Spacer()
                            Text("MIDI Out drains on a dedicated 2 ms thread").font(.caption2).foregroundColor(.secondary)
                        }
                        HStack(spacing: 10) {
                            Stepper("Byp CC: \(ctl.bypassCc)", value: $ctl.bypassCc, in: 0...127)
                            Toggle("Toggle", isOn: $ctl.bypassCcToggle)
                            Stepper("Dry CC: \(ctl.dryCc)", value: $ctl.dryCc, in: 0...127)
                            Stepper("PMute CC: \(ctl.percMuteCc)", value: $ctl.percMuteCc, in: 0...127)
                            Stepper("TMute CC: \(ctl.tonalMuteCc)", value: $ctl.tonalMuteCc, in: 0...127)
                            Stepper("Sub CC: \(ctl.subCc)", value: $ctl.subCc, in: 0...127)
                        }
                        HStack(spacing: 10) {
                            Stepper(ctl.bypassNote >= 128 ? "Byp Note: Off" : "Byp Note: \(ctl.bypassNote)",
                                    value: Binding(
                                        get: { ctl.bypassNote >= 128 ? 128 : Int(ctl.bypassNote) },
                                        set: { ctl.bypassNote = $0 >= 128 ? 200 : UInt32(max(0, $0)) }
                                    ), in: 0...128)
                            Text("Drum CC Map (off=128):").font(.caption2.monospaced()).foregroundColor(.secondary)
                            Stepper("KHz:\(ctl.kickHzCc >= 128 ? "-" : "\(ctl.kickHzCc)")",
                                    value: Binding(get: { ctl.kickHzCc >= 128 ? 128 : Int(ctl.kickHzCc) },
                                                   set: { ctl.kickHzCc = $0 >= 128 ? 200 : UInt32(max(0, $0)) }), in: 0...128)
                            Stepper("KDec:\(ctl.kickDecayCc >= 128 ? "-" : "\(ctl.kickDecayCc)")",
                                    value: Binding(get: { ctl.kickDecayCc >= 128 ? 128 : Int(ctl.kickDecayCc) },
                                                   set: { ctl.kickDecayCc = $0 >= 128 ? 200 : UInt32(max(0, $0)) }), in: 0...128)
                            Stepper("SHz:\(ctl.snareHzCc >= 128 ? "-" : "\(ctl.snareHzCc)")",
                                    value: Binding(get: { ctl.snareHzCc >= 128 ? 128 : Int(ctl.snareHzCc) },
                                                   set: { ctl.snareHzCc = $0 >= 128 ? 200 : UInt32(max(0, $0)) }), in: 0...128)
                            Stepper("SDec:\(ctl.snareDecayCc >= 128 ? "-" : "\(ctl.snareDecayCc)")",
                                    value: Binding(get: { ctl.snareDecayCc >= 128 ? 128 : Int(ctl.snareDecayCc) },
                                                   set: { ctl.snareDecayCc = $0 >= 128 ? 200 : UInt32(max(0, $0)) }), in: 0...128)
                            Stepper("HDec:\(ctl.hatDecayCc >= 128 ? "-" : "\(ctl.hatDecayCc)")",
                                    value: Binding(get: { ctl.hatDecayCc >= 128 ? 128 : Int(ctl.hatDecayCc) },
                                                   set: { ctl.hatDecayCc = $0 >= 128 ? 200 : UInt32(max(0, $0)) }), in: 0...128)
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
                .onChange(of: binding.wrappedValue) { _ in ctl.pushLiveParams() }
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