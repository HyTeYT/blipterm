"""usage: suites.py BLIPTERM SUITE  (or use run.py to run them all)"""
import collections, hashlib, shutil, signal, subprocess
from concurrent.futures import ThreadPoolExecutor
from harness import *

ESC = "\x1b"


def typing():
    configure("")
    s = Session.shell()

    def hears(name, data, want):
        n = len(s.events())
        s.type(data)
        s.read(.3)
        got = s.sounds(n)
        check(name, got == want, got)

    n = len(s.events())
    for c in "ls":
        s.type(c)
        s.read(.25)
    check("typing makes key sounds, its echo doesn't", s.sounds(n) == ["key", "key"], s.sounds(n))
    n = len(s.events())
    s.run("", 1.5)                   # long enough for ls to finish animating
    check("enter", s.sounds(n)[:1] == ["enter"])
    hears("arrow is one key", ESC + "[A", ["nav"])
    hears("ctrl-u", "\x15", ["nav"])
    hears("paste is one sound", ESC + "[200~echo pasted text" + ESC + "[201~", ["paste"])
    s.type("\x15")
    s.run("stty -echo; echo rea''dy; cat >/dev/null", 10, b"ready")
    s.read(1.5)                      # let that line's own sounds finish
    hears("terminal replies are silent",
          f"{ESC}[12;5R{ESC}[?62;4c{ESC}[I{ESC}[O{ESC}[<0;3;4M{ESC}]11;rgb:0/0/0{ESC}\\", [])
    n = len(s.events())
    s.type("\x03")
    s.read(.5)
    check("ctrl-c sound", "ctrl" in s.sounds(n))
    s.run("stty echo")
    s.close()


def shell():
    configure("")
    s = Session.shell()
    s.run("sleep 30", .4)
    s.type("\x1a")
    check("ctrl-z suspends", b"suspended" in s.read(.6))
    s.run("fg", .4)
    s.type("\x03")
    s.read(.4)
    check("fg, then ctrl-c", b"alive" in s.run("echo al''ive"))
    s.resize(44, 123)
    os.kill(s.pid, signal.SIGWINCH)
    s.read(.3)
    check("resize", b"44 123" in s.run("stty size"))
    if shutil.which("vim"):
        s.run("vim -u NONE -N /etc/hosts", 1.2)
        n = len(s.events())
        s.type("\x06\x02")
        s.read(.5)
        check("vim: only key sounds", set(s.sounds(n)) == {"nav"}, s.sounds(n))
        s.run(":q!")
    check("won't nest", b"already running" in s.run(QUOTED, .8))
    check("exit code", (s.type("exit 7\r"), s.wait())[1] == 7)
    check("exit code after signal", Session("--", "sh", "-c", "kill -9 $$").wait() == 137)
    check("missing command", Session("--", "nonexistent_cmd").wait() == 127)


def output():
    configure("anim off\n")
    s = Session.shell()
    n, t = len(s.events()), time.time()
    s.run("seq 1 200000; echo DO''NE", 20, b"DONE")
    took = time.time() - t
    s.read(1)
    heard = collections.Counter(s.sounds(n))
    check("a flood of text isn't a flood of sound", sum(heard.values()) < 60 * (took + 1), dict(heard))
    s.close()
    s = Session("--", "sh", "-c", "for i in $(seq 40); do printf '\\r| working %s' $i; sleep .05; done")
    t = time.time()
    s.wait(20)
    took = time.time() - t
    check("spinners only blip", len(s.events()) <= took / .15 + 2, f"{len(s.events())} in {took:.1f}s")
    configure("")
    binary = ("import random,sys,tty;random.seed(5);tty.setraw(1);"
              "sys.stdout.buffer.write(random.randbytes(3000000));sys.stdout.flush()")
    a, b = (Session(*pre, "python3", "-c", binary, direct=d) for pre, d in (((), True), (("--",), False)))
    codes = a.wait(30), b.wait(30)
    check("3 MB of binary passes unchanged", codes == (0, 0) and a.out == b.out and len(a.out) == 3000000, codes)


def restore():
    configure("")
    read_all = ("import sys,tty,hashlib;tty.setraw(0);print('GO',flush=True);n=0;h=hashlib.md5()\n"
                "while n<400000:\n b=sys.stdin.buffer.raw.read(4096);n+=len(b);h.update(b)\nprint(h.hexdigest())")
    s = Session("--", "python3", "-c", read_all)
    s.read(10, b"GO")
    data = bytes(97 + i % 23 for i in range(400000))
    s.type(data)
    s.read(10, b"\n")
    s.wait()
    check("400 KB paste arrives intact", hashlib.md5(data).hexdigest().encode() in s.out)

    def settings(path):       # ignoring PENDIN, a flag the kernel sets by itself
        with open(path) as f:
            return [int(v[6:], 16) & ~0x20000000 if v.startswith("lflag=") else v for v in f.read().strip().split(":")]
    for sig in (None, signal.SIGTERM, signal.SIGHUP):
        s = Session.shell("sh", "-c", f"stty -g >'{TMP}/b'; {QUOTED} --no-boot; echo $? >'{TMP}/rc'; stty -g >'{TMP}/a'", direct=True)
        if sig:
            os.kill(int(subprocess.check_output(["pgrep", "-P", str(s.pid)]).split()[0]), sig)
        else:
            s.type("exit 3\r")
        s.wait()
        with open(TMP + "/rc") as f:
            code = int(f.read())
        check(f"terminal settings restored after {sig.name if sig else 'exit'}",
              code == (128 + sig if sig else 3) and settings(TMP + "/a") == settings(TMP + "/b"), code)


def fade():
    configure("fade 1\n")
    s = Session.shell()
    s.run("for i in $(seq 40); do echo line of text $i; sleep .1; done", 30, b"text 40\r\n")
    s.read(1.5)
    events = s.events()
    start = [e[0] for e in events if e[1] in ("enter", "paste")][0]
    gains = lambda a, b: [e[3] for e in events if e[1] in ("line", "data", "flood") and a <= e[0] - start < b]
    early, mid = gains(0, .9), gains(1.2, 2)
    check("full volume at first", early and min(early) == 1, early)
    check("then fades", mid and max(mid) < 1 and mid == sorted(mid, reverse=True), mid)
    check("then silent", not gains(2.3, 4), gains(2.3, 4))
    check("one chime at the end", [e[1] for e in events].count("done") == 1, [(round(e[0] - start, 2), *e[1:]) for e in events])

    def chimes(name, want, act):
        n = len(s.events())
        act()
        check(name, s.sounds(n).count("done") == want, s.sounds(n))
    chimes("short command: no chime", 0, lambda: s.run("sleep .4", 1.2))
    chimes("quiet long command: chime", 1, lambda: s.run("sleep 1.8", 2.6))
    chimes("shell itself busy: chime", 1, lambda: s.run("x=$(sleep 1.6)", 2.4))
    s.close()


def attention():
    configure("fade 1\n")
    s = Session.shell()

    def no_chime(name, act):
        n = len(s.events())
        act()
        check(name, "done" not in s.sounds(n), s.sounds(n))
    no_chime("typing meanwhile: no chime", lambda: (s.run("sleep 2", 1.5), s.type("x"), s.read(1.2), s.type("\x15")))
    no_chime("ctrl-c: no chime", lambda: (s.run("sleep 9", 1.6), s.type("\x03"), s.read(.6)))
    n = len(s.events())
    s.read(1.8)
    check("idle prompt is silent", len(s.events()) == n)
    s.run(f"{QUOTED} fade off")
    no_chime("fade off: no chime", lambda: s.run("sleep 1.6", 2.4))
    s.close()
    configure("fade 1\n")
    s = Session("--", "sh", "-c", "sleep 1.3; exit 4")
    code = s.wait()
    check("single command: chime and exit code", code == 4 and "done" in s.sounds(), code)


def settings():
    configure("")
    s = Session.shell()
    for theme in ("droid", "void", "reactor", "bridge"):
        n = len(s.events())
        s.run(f"{QUOTED} theme {theme}", .8)
        check(f"switch to {theme} live", any(e[1:3] == ("boot", theme) for e in s.events()[n:]))
    s.run(f"{QUOTED} theme next", .7)
    saved = config()
    check("saved, other settings kept", saved == "theme reactor\nvolume 0\n", repr(saved))
    for name, value in (("theme", "bogus"), ("volume", "200"), ("fade", "abc"), ("anim", "x"), ("color", "x")):
        r = subprocess.run([BIN, name, value], env=ENV, capture_output=True, text=True)
        check(f"{name} {value} refused", r.returncode == 2 and "isn't a valid" in r.stderr and config() == saved, r)
    check("list marks the current one", b"* reactor" in s.run(f"{QUOTED} theme", .9))
    s.close()
    s = Session.shell()
    s.type("x")
    s.read(.3)
    check("a new window remembers", s.events()[-1][2] == "reactor")
    s.close()
    # A blipterm too old to know the reload signal would be killed by it.
    old = subprocess.Popen(["sleep", "20"])
    out = subprocess.run([BIN, "theme", "droid"], env={**ENV, "BLIPTERM_PID": str(old.pid)}, capture_output=True, text=True).stdout
    time.sleep(.1)
    check("older sessions aren't signalled", old.poll() is None and "Open a new terminal" in out)
    old.kill()


def animations():
    configure("")
    source = HERE + "/random_text.py"
    for seed in "12345":
        effects = ("off", "type", "decrypt", "scan", "glitch", "fade")
        runs = {fx: Session("--anim", fx, "--", "python3", source, seed) for fx in effects}
        plain = Session("python3", source, seed, direct=True)
        # Read them all at once: blipterm stops animating for a stalled terminal.
        with ThreadPoolExecutor() as pool:
            list(pool.map(lambda s: s.wait(20), (*runs.values(), plain)))
        check(f"text {seed}, off: exact bytes", runs["off"].out == plain.out)
        for fx in effects[1:]:
            frames = runs[fx].out.count(FRAME)
            check(f"text {seed}, {fx}: same final screen", Screen(runs[fx].out) == Screen(plain.out))
            # Slow machines draw fewer frames in the same time; about 50 is typical.
            check(f"text {seed}, {fx}: animated", frames >= 10, f"{frames} frames")


def interaction():
    configure("")
    s = Session.shell()
    animated = 0
    for _ in range(5):
        s.type("ls -la /usr")
        s.read(.12)
        s.type("\r")
        animated += s.read(2, b"READY> ").count(FRAME) > 5
        s.read(.1)
    check("ls animates every time", animated == 5, animated)
    n = len(s.out)
    s.type("x")
    s.read(.3)
    s.type("\t")
    s.read(.4)
    check("typing and completion aren't animated", FRAME not in s.out[n:])
    s.type("\x15")

    def timed(command):
        s.read(.4)
        t = time.time()
        s.run(command + "; echo DO''NE", 20, b"DONE")
        return time.time() - t
    few, many = timed("seq 1 40"), timed("seq 1 200000")
    s.run(f"{QUOTED} anim off", 1)
    few0, many0 = timed("seq 1 40"), timed("seq 1 200000")
    s.run(f"{QUOTED} anim auto", 1.5)
    check("added time is bounded", few - few0 < 1.1 and many - many0 < 1.1,
          f"40 lines {few0:.2f} -> {few:.2f}s, 200000 lines {many0:.2f} -> {many:.2f}s")
    s.read(.4)
    s.run("seq 1 40", .12)
    s.type("q")
    out = s.read(.2)
    check("a keypress skips the animation", b"40\r\n" in out and out.count(FRAME) < 4)
    s.type("\x15")
    s.run(f"{QUOTED} anim glitch", 1)
    s.run(f"{QUOTED} color red", 1)
    check("color switches live", b"38;5;203m" in s.run("ls -la /usr", 1.8, b"READY> "))
    s.run(f"{QUOTED} anim off", .8)
    out = s.run("ls /usr", .8)
    check("off means off", out.count(FRAME) <= 1 and b"bin" in out)
    s.close()


def startup():
    configure("")
    folder = os.path.dirname(BIN)
    os.makedirs(TMP + "/bin", exist_ok=True)
    os.symlink(BIN, TMP + "/bin/blipterm")
    path = TMP + "/bin:" + ENV["PATH"]
    hook = 'command -v blipterm >/dev/null && eval "$(blipterm init zsh)"\n'
    with open(TMP + "/.zshrc", "w") as f:
        f.write(hook + "PS1='READY> '\nunset HISTFILE\n")
    probe = 'echo "on=[${BLIPTERM_PID:+yes}]"'

    def go(name, want, env={}, args=()):
        if args:
            s = Session("/bin/zsh", *args, direct=True, env={"PATH": path, **env})
            s.wait()
            out = s.out
        else:
            s = Session.shell("/bin/zsh", direct=True, env={"PATH": path, **env})
            out = s.run(probe)
            s.close()
        check(name, want in out)
    go("new shell starts with blipterm", b"on=[yes]")
    go("BLIPTERM_OFF", b"on=[]", {"BLIPTERM_OFF": "1"})
    go("not in VS Code", b"on=[]", {"TERM_PROGRAM": "vscode"})
    go("not over SSH", b"on=[]", {"SSH_TTY": "/dev/ttys000"})
    go("not for zsh -ic", b"on=[]", args=("-ic", probe))
    go("shell still works without blipterm", b"on=[]", {"PATH": "/usr/bin:/bin:/usr/sbin:/sbin"})
    bash = subprocess.run([BIN, "init", "bash"], capture_output=True, text=True).stdout
    check("bash hook parses", "exec blipterm" in bash and subprocess.run(["bash", "-n"], input=bash, text=True).returncode == 0)


ALL = [typing, shell, output, restore, fade, attention, settings, animations, interaction, startup]

if __name__ == "__main__":
    try:
        next(f for f in ALL if f.__name__ == sys.argv[2])()
    finally:
        shutil.rmtree(TMP, ignore_errors=True)
    sys.exit(1 if failed else 0)
