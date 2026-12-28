class VoiceTransducer < Formula
  desc "Ultra-low-latency causal Live Voice & Beatbox Musical Transducer"
  homepage "https://github.com/clintburgos/voice-transducer"
  head "https://github.com/clintburgos/voice-transducer.git", branch: "main"
  license "MIT"

  depends_on :macos

  def install
    system "make", "all"
    bin.install "voice-transducer"
    lib.install "build/libdsp.a"
    (include/"voice_transducer/dsp").install Dir["src/dsp/*.h", "src/dsp/*.hpp"]
  end

  test do
    assert_match "Live Voice & Beatbox Musical Transducer", shell_output("#{bin}/voice-transducer --help")
    system "#{bin}/voice-transducer", "--list-presets"
  end
end
