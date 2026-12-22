"""Runs every suite in parallel.  usage: run.py BLIPTERM [--retry]

--retry gives a failed suite one more try: these tests are about timing, and
shared CI machines stall now and then. Retries are always reported.
"""
import os, re, subprocess, sys, time

here = os.path.dirname(os.path.abspath(__file__))
with open(here + "/suites.py") as f:
    names = re.search(r"^ALL = \[(.*)\]", f.read(), re.M)[1].split(", ")
binary = os.path.abspath(sys.argv[1])
subprocess.run([binary, "--version"], check=True)


def run(names):
    started = time.time()
    jobs = {n: subprocess.Popen([sys.executable, here + "/suites.py", binary, n], text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT) for n in names}
    failed = []
    for name, job in jobs.items():
        out = job.communicate()[0]
        print(f"== {name}: {out.count('PASS ')} passed" + (", FAILED" if job.returncode else ""))
        if job.returncode or "-v" in sys.argv:
            print(out)
        if job.returncode:
            failed.append(name)
    print(f"{time.time() - started:.0f} seconds")
    return failed


failed = run(names)
if failed and "--retry" in sys.argv:
    print("retrying:", ", ".join(failed))
    failed = run(failed)
sys.exit(1 if failed else 0)
