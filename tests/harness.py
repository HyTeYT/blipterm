"""Drives blipterm through a pseudo-terminal, the way a terminal app would.

Runs silently (volume 0) in a throwaway home directory, so it never touches
your settings or shell history.
"""
import fcntl, os, pty, re, select, struct, sys, tempfile, termios, time, unicodedata

BIN = os.path.abspath(sys.argv[1])
HERE = os.path.dirname(os.path.abspath(__file__))
TMP = tempfile.mkdtemp(prefix="blipterm-test-")
FRAME = b"\r\x1b[0m"                 # how every animation frame begins
QUOTED = f"'{BIN}'"
CONFIG = TMP + "/.config/blipterm"
failed = []

ENV = {k: v for k, v in os.environ.items()
       if not k.startswith("BLIPTERM") and k not in ("TERM_PROGRAM", "TMUX", "SSH_TTY", "TERMINAL_EMULATOR")}
ENV.update(SHELL="/bin/zsh", ZDOTDIR=TMP, HOME=TMP, TERM="xterm-256color", LC_ALL="en_US.UTF-8")
with open(TMP + "/.zshrc", "w") as f:
    f.write("PS1='READY> '\nunset HISTFILE\n")


def configure(text):
    os.makedirs(os.path.dirname(CONFIG), exist_ok=True)
    with open(CONFIG, "w") as f:
        f.write("volume 0\n" + text)


def config():
    with open(CONFIG) as f:
        return f.read()


def check(name, ok, detail=""):
    if not ok:
        failed.append(name)
    print("PASS" if ok else "FAIL", name, detail, flush=True)


class Session:
    count = 0

    def __init__(self, *args, direct=False, env={}):
        """Start blipterm with args, or run args themselves when direct."""
        Session.count += 1
        self.log = f"{TMP}/log{Session.count}"
        self.out = b""
        self.master, self.tty = pty.openpty()
        self.resize(30, 100)
        self.pid = os.fork()
        if self.pid == 0:
            os.setsid()
            fcntl.ioctl(self.tty, termios.TIOCSCTTY, 0)
            for fd in range(3):
                os.dup2(self.tty, fd)
            os.closerange(3, 50)
            argv = list(args) if direct else [BIN, "--no-boot", "--debug", self.log, *args]
            os.execvpe(argv[0], argv, {**ENV, **env})

    @classmethod
    def shell(cls, *args, **kw):
        s = cls(*args, **kw)
        s.read(10, b"READY> ")
        s.read(.4)
        return s

    def resize(self, rows, cols):
        fcntl.ioctl(self.tty, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))

    def read(self, seconds=.5, until=None):
        start, end = len(self.out), time.time() + seconds
        while time.time() < end:
            if not select.select([self.master], [], [], .02)[0]:
                continue
            try:
                data = os.read(self.master, 65536)
            except OSError:
                break
            if not data:
                break
            self.out += data
            if until and until in self.out[start:]:
                break
        return self.out[start:]

    def type(self, data):
        data = data.encode() if isinstance(data, str) else data
        while data:
            data = data[os.write(self.master, data[:512]):]
            if data:
                self.read(.002)

    def run(self, command, seconds=.6, until=None):
        self.type(command + "\r")
        return self.read(seconds, until)

    def events(self):
        """Sounds so far, as (time, sound, theme, gain)."""
        with open(self.log) as f:
            rows = [l.split() for l in f if " audio " not in l]
        return [(float(t), s, th, float(g)) for t, s, th, g in rows]

    def sounds(self, since=0):
        return [e[1] for e in self.events()[since:]]

    def wait(self, seconds=8):
        end = time.time() + seconds
        while time.time() < end:
            self.read(.02)
            pid, status = os.waitpid(self.pid, os.WNOHANG)
            if pid:
                self.read(.1)
                return os.waitstatus_to_exitcode(status)
        os.kill(self.pid, 9)
        os.waitpid(self.pid, 0)
        return "TIMEOUT"

    def close(self):
        self.type(b"\x03")
        self.read(.1)
        self.type("exit\r")
        self.wait()


class Screen:
    """Just enough terminal to compare what two runs leave on screen."""
    token = re.compile(r"\x1b\[([0-9;:?]*)([A-Za-z])|(.)", re.S)

    def __init__(self, data, cols=100):
        self.cells, self.x, self.y, self.style = {}, 0, 0, ()
        for params, final, ch in self.token.findall(data.decode()):
            if final == "m":
                if params in ("", "0"): self.style = ()
                elif params.startswith("0;"): self.style = (params[2:],)
                else: self.style += (params,)
            elif final == "K":
                for k in [k for k in self.cells if k[0] == self.y and k[1] >= self.x]:
                    del self.cells[k]
            elif final: raise ValueError(f"unexpected escape sequence {final}")
            elif ch == "\r": self.x = 0
            elif ch == "\n": self.y += 1
            elif ch == "\t": self.x = min((self.x // 8 + 1) * 8, cols - 1)
            elif unicodedata.combining(ch): self.cells[(self.y, self.x - 1, "mark")] = ch
            else:
                w = 2 if unicodedata.east_asian_width(ch) in "WF" else 1
                if self.x + w > cols: self.x, self.y = 0, self.y + 1
                self.cells[(self.y, self.x)] = (ch, self.style)
                self.x += w

    def __eq__(self, other):
        ink = lambda s: {k: v for k, v in s.cells.items() if v != (" ", ())}
        return ink(self) == ink(other) and (self.x, self.y, self.style) == (other.x, other.y, other.style)
