class Blipterm < Formula
  desc "Sci-fi sounds and text animations for your terminal"
  homepage "https://github.com/HyTeYT/blipterm"
  url "https://github.com/HyTeYT/blipterm/archive/refs/tags/v0.1.0.tar.gz"
  sha256 "5a4a20f311c8a3d218d6b0939c574735e8133135e5c5c46861c5719a68a1b26e"
  license "MIT"

  depends_on :macos

  def install
    system "make", "install", "PREFIX=#{prefix}"
  end

  def caveats
    <<~EOS
      To start blipterm in every new terminal window, add this near the top of ~/.zshrc:
        command -v blipterm >/dev/null && eval "$(blipterm init zsh)"
    EOS
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/blipterm --version")
    system bin/"blipterm", "--render", testpath/"demo.wav"
    assert_equal "RIFF", (testpath/"demo.wav").binread(4)
  end
end
