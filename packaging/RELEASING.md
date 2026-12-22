# Releasing

1. Update `VERSION` in `blipterm.c`, commit, then tag and push: `git tag v0.1.0 && git push origin v0.1.0`
2. Get the checksum: `curl -sL https://github.com/HyTeYT/blipterm/archive/refs/tags/v0.1.0.tar.gz | shasum -a 256`
3. Put the version and checksum in `packaging/blipterm.rb`, and copy it to `Formula/blipterm.rb` in the `HyTeYT/homebrew-tap` repository.

People can then install it with `brew install HyTeYT/tap/blipterm`.

Homebrew's main catalogue asks for 225 stars, or 90 forks or watchers, when authors submit their own project. Until then, the tap is the way.
