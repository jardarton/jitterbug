"""jb-view's tests (tools/jb-view/CMakeLists.txt, jb_view_json_values): an
inspect --json report read back with Python's own JSON parser, and a few of
its values checked, the input's UTF-8 path among them.

    python3 -I json_check.py REPORT.json PATH-SUFFIX
"""
import json
import sys


def main():
    with open(sys.argv[1], encoding="utf-8") as f:
        d = json.load(f)
    want = sys.argv[2]
    checks = [
        ("input.path ends with " + want, d["input"]["path"].endswith(want)),
        ("input.kind", d["input"]["kind"] == "mesh"),
        ("input.faces", d["input"]["faces"] == 9),
        ("input.checker_slots", d["input"]["checker_slots"] == 0),
        ("settings.scale", d["settings"]["scale"] == 1),
        ("settings.geometry", d["settings"]["geometry"] == "gte"),
        ("frame", d["frame"] == {"width": 320, "height": 240}),
        ("stats.faces", d["stats"]["faces"] == 9),
        ("stats.refused", d["stats"]["refused"] == 0 and d["stats"]["first_refused"] is None),
        ("pixels.total", d["pixels"]["total"] == 320 * 240),
        ("pixels add up", d["pixels"]["drawn"] + d["pixels"]["no_id"] + d["pixels"]["console"]
         + d["pixels"]["earlier"] == d["pixels"]["total"]),
        ("draws' pixels", sum(x["pixels"] for x in d["draws"]) == d["pixels"]["drawn"]),
        ("at", d["at"][0]["x"] == 160 and d["at"][0]["what"] == "draw"
         and d["at"][0]["draw"]["id"] == d["at"][0]["id"]),
        ("undrawn", d["undrawn"] == []),
        ("status", d["status"] == 0),
    ]
    bad = [name for name, ok in checks if not ok]
    if bad:
        print("json_check.py: wrong: " + ", ".join(bad))
        return 1
    print("json_check.py: values read back")
    return 0


if __name__ == "__main__":
    sys.exit(main())
