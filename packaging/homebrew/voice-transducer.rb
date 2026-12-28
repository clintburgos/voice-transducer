class VoiceTransducer < Formula
  desc "Ultra-low-latency causal Live Voice & Beatbox Musical Transducer"
  homepage "https://github.com/clintburgos/voice-transducer"
  head "https://github.com/clintburgos/voice-transducer.git", branch: "main"
  license "MIT"

  depends_on :macos

  def install
    system "make", "all"
    bin.install "voice-transducer"
    bin.install "vt-offline"
    lib.install "build/libvoice_transducer_dsp.a"
    lib.install "build/libdsp.a"
    (include/"voice_transducer/dsp").install Dir["src/dsp/*.h", "src/dsp/*.hpp"]
  end

  def caveats
    <<~EOS
      For the macOS app / AU / VST3 cask or release zip (ad-hoc signed), clear quarantine if blocked:
        brew install --cask --no-quarantine voice-transducer
      or run:
        xattr -dr com.apple.quarantine /Applications/VoiceTransducer.app
      On macOS Sequoia+, you can also allow it under System Settings -> Privacy & Security -> Open Anyway.
    EOS
  end

  test do
    assert_match "Live Voice & Beatbox Musical Transducer", shell_output("#{bin}/voice-transducer --help")
    system "#{bin}/voice-transducer", "--list-presets"
  end
end
