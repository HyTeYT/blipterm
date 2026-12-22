# blipterm

Sci-fi sounds and text animations for your Mac terminal. Keys click, data chatters as text appears, and output decrypts, glitches or glows its way onto the screen.

![Five text animations playing in a terminal](docs/animations.gif)

It's one small C program with no dependencies. It runs your normal shell inside it, so there's nothing to change about how you work. All sounds are synthesized live; there are no audio files.

## Install

With [Homebrew](https://brew.sh):

```sh
brew install HyTeYT/tap/blipterm
```

Or from source, with Apple's command line tools (`xcode-select --install`):

```sh
git clone https://github.com/HyTeYT/blipterm.git
cd blipterm
make
sudo make install
```

Then try it with `blipterm`, and type `exit` to leave.

To start it in every new terminal window, add this near the top of `~/.zshrc`:

```sh
command -v blipterm >/dev/null && eval "$(blipterm init zsh)"
```

Put it after any line that changes `PATH` if blipterm isn't in a standard place. For bash, use `init bash` in `~/.bashrc`. The hook skips VS Code, JetBrains, tmux, SSH sessions and one-off commands. Set `BLIPTERM_OFF=1` to skip it yourself.

## Sounds

| Theme | Character | Preview |
|---|---|---|
| `bridge` | clean starship console, glassy blips | [listen](docs/bridge.m4a) |
| `reactor` | old industrial freighter: relays, hum, heavy clunks | [listen](docs/reactor.m4a) |
| `droid` | chatty little robot: whistles, warbles, chirps | [listen](docs/droid.m4a) |
| `void` | deep space: soft, slow, lots of echo | [listen](docs/void.m4a) |

During long commands the sound fades out, and a chime tells you when the command is done. The fade counts from your last keypress: touch a key and the sound comes back. The chime only plays if you were away from the keyboard.

## Animations

`scan`, `type`, `decrypt`, `glitch` and `fade`, in cyan, amber, green, blue, violet or red. By default they follow the sound theme. Run `blipterm demo` to see them all.

They're designed to stay out of the way:

- Every line ends as exactly the text the program printed.
- They add at most about 0.8 seconds per command and skip large outputs.
- Any keypress finishes them instantly.
- Your prompt, your typing, and full-screen or interactive apps are never animated. Neither are lines wider than the window or lines with emoji or double-width characters.

## Settings

These are remembered, and change the current window right away.

```sh
blipterm theme droid      # or: blipterm theme next
blipterm anim decrypt     # type, decrypt, scan, glitch, fade, auto, off
blipterm color green      # cyan, amber, green, blue, violet, red, auto
blipterm volume 30        # 0-100, default 55
blipterm fade 10          # fade long commands after 10 seconds; or: off
blipterm toggle           # mute / unmute this window
```

Leave out the value to see the choices. `blipterm --help` lists options for a single session, such as `--no-keys` and `--no-output`.

## Privacy

blipterm sees what passes through your terminal, as any terminal program does. It never stores it or sends it anywhere, and it has no network code. It writes one file, `~/.config/blipterm`, with your settings. The `--debug` log records which sounds played, never what you typed.

## Good to know

- Terminal may ask for confirmation when you close a window, because it sees a program running. Change that in Settings → Profiles → Shell.
- The colors are designed for dark backgrounds.
- The finish chime sounds the same whether the command worked or failed.

## Development

```sh
make test        # every test, silently, in about 30 seconds
make test-asan   # the same with memory and undefined-behavior checks
make previews    # re-render the sound previews in docs/
```

Everything is in `blipterm.c`. To add a sound theme, write a `trigger_*` function and add it to the theme tables. To add an animation, add a case in `draw_frame`. The tests drive the real program through a pseudo-terminal.

## License

[MIT](LICENSE)
