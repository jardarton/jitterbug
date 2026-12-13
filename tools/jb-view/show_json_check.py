"""jb-view's tests (tools/jb-view/CMakeLists.txt, jb_view_show*, through
show_check.cmake): each view show --self-test saved, its JSON read back with
Python's own parser. The line printed is the file beside the PNG; it names
the PNG and what was on show; its commands are the lines printed, split as a
shell splits them; and the inspect --json its inspect command prints has the
same input, settings, probes, backend, frame, camera, stats, pixels and
pixel ("at") as the saved JSON.

    python3 -I show_json_check.py STDOUT.txt JB-VIEW [ARG...]

JB-VIEW [ARG...] runs jb-view (after an emulator where there is one).
"""
import json
import re
import shlex
import subprocess
import sys

SHARED = ["input", "settings", "probes", "backend", "frame", "stats", "pixels"]
KEYS = ["tool", "version", "jb_view_show", "png", "view", "threads", "lights",
        "backend_asked", "pinned", "at", "commands"] + SHARED


def check(block, jbview, wrong):
    saved, at_line, png_line, inspect_line, json_line = block
    name = saved
    state = json.loads(json_line)
    path = saved[:-4] + ".json" if saved.endswith(".png") else saved + ".json"
    with open(path, encoding="utf-8") as f:
        if f.read() != json_line + "\n":
            wrong.append(name + ": the JSON printed is not the file beside the PNG")
    for key in KEYS:
        if key not in state:
            wrong.append(name + ": no " + key)
    mesh = state["input"]["kind"] == "mesh"
    for key in (["orbit", "camera"] if mesh else ["zoom", "zoom_asked"]):
        if key not in state:
            wrong.append(name + ": no " + key)
    if state["jb_view_show"] != 1 or state["png"] != saved:
        wrong.append(name + ": jb_view_show or png")
    for which, line in (("png", png_line), ("inspect", inspect_line)):
        cmd = state["commands"][which]
        if cmd["line"] != line or shlex.split(line) != cmd["argv"]:
            wrong.append(name + ": commands." + which + " is not the line printed, split")
    if (state["at"] is None) != (at_line is None):
        wrong.append(name + ": at, with no readout or the other way round")
    argv = state["commands"]["inspect"]["argv"]
    run = subprocess.run(jbview + argv[1:] + ["--json"], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, check=False)
    if run.returncode != 0:
        wrong.append(name + ": inspect --json exited with %d" % run.returncode)
        return
    report = json.loads(run.stdout.decode("utf-8"))
    # inspect --json gives "probes" only when one is asked for.
    report.setdefault("probes", {"only_face": None, "opaque": False, "unblend_face": None})
    for key in SHARED + (["camera"] if mesh else []):
        if report.get(key) != state.get(key):
            wrong.append(name + ": " + key + " is not inspect --json's")
    if state["at"] is not None and report["at"] != [state["at"]]:
        wrong.append(name + ": at is not inspect --json's")


def main():
    with open(sys.argv[1], encoding="utf-8") as f:
        lines = f.read().split("\n")
    jbview = sys.argv[2:]
    blocks = []
    i = 0
    while i < len(lines):
        m = re.match(r"saved (.*): [0-9]+ x [0-9]+, [A-Za-z -]+ \(and ", lines[i])
        if m:
            saved = m.group(1)
            j = i + 1
            at_line = None
            if lines[j].startswith("at ("):
                at_line = lines[j]
                j += 1
            blocks.append((saved, at_line, lines[j], lines[j + 1], lines[j + 2]))
            i = j + 3
        else:
            i += 1
    wrong = []
    for block in blocks:
        check(block, jbview, wrong)
    if not blocks:
        wrong.append("no saved view")
    if wrong:
        print("show_json_check.py: wrong:\n  " + "\n  ".join(wrong))
        return 1
    print("show_json_check.py: %d saved views' JSON read back, and as inspect --json"
          % len(blocks))
    return 0


if __name__ == "__main__":
    sys.exit(main())
