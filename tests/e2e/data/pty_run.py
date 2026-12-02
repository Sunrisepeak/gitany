#!/usr/bin/env python3
"""Run a program under a pseudo-terminal, feed it keystrokes, and print what the terminal showed.

usage: pty_run.py <spec.json>
  spec: {"argv": [...], "env": {name: value|null}, "cwd": "...",
         "steps": [{"send": "text"}, {"expect": "regex", "timeout": 20}, {"mark": "name"}, {"eof": true}]}
stdout: one JSON document — {"transcript": what the terminal wrote, "marks": {name: offset},
         "status": the exit status, "restored": the terminal's mode after the program ended
         equals the mode before it started, "met": [the expects that were met]}
Where python has no pty (Windows), it prints {"skipped": "no pty"} instead.

The transcript is what a person would have seen: the program's own bytes, and
whatever the terminal echoed — which is nothing once the program sets raw mode.
"""
import json
import os
import re
import select
import sys
import time

try:
    import pty
    import termios
except ImportError:
    print(json.dumps({"skipped": "no pty"}))
    sys.exit(0)


def run():
    with open(sys.argv[1], encoding="utf-8") as f:
        spec = json.load(f)
    env = dict(os.environ)
    for key, value in spec.get("env", {}).items():
        if value is None:
            env.pop(key, None)
        else:
            env[key] = value
    pid, master = pty.fork()
    if pid == 0:  # the child: the pty is its controlling terminal and its three standard streams
        try:
            if spec.get("cwd"):
                os.chdir(spec["cwd"])
            os.execvpe(spec["argv"][0], spec["argv"], env)
        except Exception as e:  # noqa: BLE001 - reported to the parent through the transcript
            os.write(2, ("cannot start: %s\n" % e).encode())
            os._exit(127)
    before = termios.tcgetattr(master)
    out = bytearray()
    dead = False

    def pump(seconds):
        """Read what the terminal wrote for up to `seconds`; False once the child's side is closed."""
        nonlocal dead
        deadline = time.time() + seconds
        while not dead and time.time() < deadline:
            ready, _, _ = select.select([master], [], [], 0.05)
            if master not in ready:
                continue
            try:
                data = os.read(master, 65536)
            except OSError:  # EIO: the child closed its side
                dead = True
                break
            if not data:
                dead = True
                break
            out.extend(data)
        return not dead

    marks, met = {}, []
    for step in spec.get("steps", []):
        if "send" in step:
            os.write(master, step["send"].encode())
        if "mark" in step:
            marks[step["mark"]] = len(out)
        if "expect" in step:
            deadline = time.time() + step.get("timeout", 20)
            while not re.search(step["expect"], out.decode("utf-8", "replace")) and time.time() < deadline:
                if not pump(0.1):
                    break
            if re.search(step["expect"], out.decode("utf-8", "replace")):
                met.append(step["expect"])
        if step.get("eof"):
            while pump(0.2):
                pass
    _, status = os.waitpid(pid, 0)
    try:
        after = termios.tcgetattr(master)
        restored = before == after
    except termios.error:
        restored = True
    print(json.dumps({"transcript": out.decode("utf-8", "replace"), "marks": marks,
                      "status": os.waitstatus_to_exitcode(status), "restored": restored, "met": met}))


def main():
    # The test reads this document; a failure the driver can name is one it can report.
    try:
        run()
    except Exception as e:  # noqa: BLE001 - the test prints this
        print(json.dumps({"error": "%s: %s" % (type(e).__name__, e)}))


if __name__ == "__main__":
    main()
