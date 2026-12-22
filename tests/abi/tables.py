#!/usr/bin/env python3
"""Writes tests/abi/tables.h, what tests/abi_layout.c pins of the public
headers: every struct's size, alignment, tail padding, fields and a full
initialiser, every constant, and every function's and callback's signature.

    tests/abi/tables.py CLANG [--check]

CLANG is a clang that can compile for any target, an unwrapped one:

    nix build --no-link --print-out-paths --inputs-from . nixpkgs#clang.cc

(its bin/clang). --check writes nothing and fails if tables.h would change.
Nothing is built or run: clang parses the headers and says how it lays the
structs out for each of TARGETS64, which must all agree, and for wasm32.

Run it after adding to the API, and read the diff: the test exists to be
failed by any other change, and from 1.0 a row already in tables.h never
changes (docs/testing.md, "The ABI's tables and symbol lists").
"""
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
INCLUDE = os.path.join(HERE, "..", "..", "include")
HEADERS = ["jitterbug.h", "jitterbug_vk.h"]
TARGETS64 = [
    "x86_64-unknown-linux-gnu",
    "aarch64-unknown-linux-gnu",
    "arm64-apple-macosx14",
    "x86_64-w64-windows-gnu",
    "x86_64-pc-windows-msvc",
]
TARGET32 = "wasm32-unknown-emscripten"

INCLUDES = "#include <stddef.h>\n" + "".join("#include <%s>\n" % h for h in HEADERS)


def clang(target, source, *flags):
    p = subprocess.run(
        [CLANG, "-target", target, "-std=c11", "-ffreestanding", "-I", INCLUDE,
         "-x", "c", "-", *flags],
        input=source, capture_output=True, text=True)
    if p.returncode:
        sys.exit("%s:\n%s" % (target, p.stderr))
    return p.stdout


def ast(source, target=TARGETS64[0]):
    return json.loads(clang(target, source, "-fsyntax-only", "-Xclang",
                            "-ast-dump=json"))["inner"]


def layouts(target, structs):
    """{struct: (size, align, tail padding, {field: offset})}"""
    probe = "".join("char tail_%s[1 + sizeof(%s) - offsetof(%s, %s) - sizeof(((%s *)0)->%s)];\n"
                    % (s, s, s, f[-1][0], s, f[-1][0]) for s, f in structs.items())
    tail = {d["name"][5:]: int(re.search(r"\[(\d+)\]", d["type"]["qualType"]).group(1)) - 1
            for d in ast(INCLUDES + probe, target) if d.get("name", "").startswith("tail_")}
    out = clang(target, INCLUDES + probe, "-fsyntax-only", "-Xclang",
                "-fdump-record-layouts-complete")
    found = {}
    for block in out.split("*** Dumping AST Record Layout")[1:]:
        name = re.search(r"^\s*0 \| (?:struct )?(\w+)\s*$", block, re.M)
        if not name or name.group(1) not in structs:
            continue
        size, align = re.search(r"sizeof=(\d+).*?\balign=(\d+)", block, re.S).groups()
        # A struct's own members are indented by three spaces, theirs by more.
        fields = {f: int(o) for o, f in
                  re.findall(r"^\s*(\d+) \|   \S.*?(\w+)$", block, re.M)}
        found[name.group(1)] = (int(size), int(align), tail[name.group(1)], fields)
    return found


def pointer_to(type_):
    """How C spells a pointer to type_ (a type name, or an array of one)."""
    m = re.fullmatch(r"(.*?)((?:\[\d+\])+)", type_)
    if m:
        return "%s (*)%s" % (m.group(1).strip(), m.group(2))
    return type_ + ("*" if type_.endswith("*") else " *")


def zero(type_, structs, callbacks, enums):
    """A full initialiser of type_: every member of every struct in it."""
    m = re.fullmatch(r"(.*?)\[(\d+)\]((?:\[\d+\])*)", type_)
    if m:
        element = m.group(1).strip() + m.group(3)
        of_struct = element in structs
        return "{%s}" % ", ".join([zero(element, structs, callbacks, enums)] *
                                  (int(m.group(2)) if of_struct else 1))
    if type_ in structs:
        return "{%s}" % ", ".join(zero(t, structs, callbacks, enums) for _, t in structs[type_])
    if type_ in enums:  # C++ converts no integer to an enum by itself
        return "(%s)0" % type_
    return "NULL" if type_.endswith("*") or type_ in callbacks else "0"


def signature(type_):
    result, params = re.fullmatch(r"([^()]*?) ?(\(.*\))", type_).groups()
    return result, params


def row(macro, *args):
    """MACRO(args), wrapped at 95 columns."""
    line, lines = "%s(" % macro, []
    words = ", ".join(str(a) for a in args).split(" ")
    for i, w in enumerate(words):
        if len(line) + len(w) + 1 > 95:
            lines.append(line.rstrip())
            line = "    "
        line += w + (" " if i + 1 < len(words) else ")")
    return "\n".join(lines + [line]) + "\n"


def tables():
    text = "".join(open(os.path.join(INCLUDE, h)).read() for h in HEADERS)
    structs, callbacks, functions, enums, enumerators = {}, {}, {}, set(), []
    records, typedefs = set(), set()
    for d in ast(INCLUDES):
        name = d.get("name", "")
        if d["kind"] == "RecordDecl":
            records.add(name)
        elif d["kind"] == "TypedefDecl" and name.startswith("jb_"):
            typedefs.add(name)
        if d["kind"] == "RecordDecl" and name.startswith("jb_") and "inner" in d:
            structs[name] = [(f["name"], re.sub(r"\b(struct|enum) ", "", f["type"]["qualType"]))
                             for f in d["inner"] if f["kind"] == "FieldDecl"]
        elif d["kind"] == "TypedefDecl" and re.match(r"jb_\w+_fn$", name):
            callbacks[name] = d["type"]["qualType"]
        elif d["kind"] == "TypedefDecl" and d["type"]["qualType"].startswith("enum "):
            enums.add(name)
        elif d["kind"] == "FunctionDecl" and name.startswith("jb_"):
            functions[name] = d["type"]["qualType"]
        elif d["kind"] == "EnumDecl":
            enumerators += [e["name"] for e in d["inner"] if e["kind"] == "EnumConstantDecl"]
    if len(structs) != len(re.findall(r"^typedef struct \w+ \{", text, re.M)):
        sys.exit("a struct of the headers was not read")
    # What would be left out of the tables is an error, not a gap.
    for name in sorted(typedefs - records - set(callbacks) - enums):
        sys.exit("%s: not a kind of type this script pins (write `typedef struct jb_x {`, "
                 "and name a callback jb_x_fn)" % name)
    with open(os.path.join(HERE, "..", "abi_layout.c")) as f:
        pinned = set(re.findall(r"ABI_MACRO\((JB_\w+)\(", f.read()))
    for name in re.findall(r"^#define (JB_\w+)\(", text, re.M):
        if name not in pinned:
            sys.exit("%s: a macro with parameters, pinned by hand: add ABI_MACRO rows for it "
                     "to tests/abi_layout.c" % name)

    # The constants: the enumerators, and the macros without parameters. The
    # version is left out: the test pins its encoding, not its value.
    macros = [m for m in re.findall(
        r"^#define (JB_\w+) \S", clang(TARGETS64[0], INCLUDES, "-dM", "-E"), re.M)
        if not re.match(r"JB_(VK_)?(API|CALL)$|JB_VERSION", m)]
    code = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    names = sorted((c for c in enumerators + macros if c.startswith("JB_")),
                   key=lambda c: re.search(r"\b%s\b" % c, code).start())
    probe = "".join("enum { value_%s = %s };\n__typeof__(%s) type_%s;\n" % (c, c, c, c)
                    for c in names)
    value, type_ = {}, {}
    for d in ast(INCLUDES + probe):
        if d["kind"] == "EnumDecl":
            for e in d["inner"]:
                if e.get("name", "").startswith("value_"):
                    v = e["inner"][0]
                    while "value" not in v:  # a cast around the constant
                        v = v["inner"][0]
                    value[e["name"][6:]] = int(v["value"])
        elif d["kind"] == "VarDecl" and d["name"].startswith("type_"):
            type_[d["name"][5:]] = d["type"]["desugaredQualType"]

    all64 = [layouts(t, structs) for t in TARGETS64]
    for t, l in zip(TARGETS64, all64):
        if l != all64[0]:
            sys.exit("%s lays the structs out unlike %s" % (t, TARGETS64[0]))
    of64, of32 = all64[0], layouts(TARGET32, structs)

    out = ["""\
/*
 * What tests/abi_layout.c pins of <jitterbug.h> and <jitterbug_vk.h>: made
 * by tests/abi/tables.py, not by hand. Each row is a macro the includer
 * defines (one it does not define expands to nothing); all are undefined
 * again at the end. Sizes and offsets are the 64-bit targets' (LP64 and
 * Windows' LLP64 alike) and then wasm32's.
 *
 *   ABI_STRUCT(struct, size, alignment, size and alignment on wasm32)
 *   ABI_FIELD(struct, field, pointer to its type, offset, offset on wasm32)
 *   ABI_TAIL(struct, last field, padding after it, the same on wasm32)
 *   ABI_INIT(struct, an initialiser of every member)
 *   ABI_CONSTANT(name, type in C, value)
 *   ABI_CALLBACK(typedef, result, (parameters))
 *   ABI_FUNCTION(function, result, (parameters))      jitterbug's
 *   ABI_VK_FUNCTION(function, result, (parameters))   jitterbug_vk's
 */
"""]
    kinds = ["STRUCT", "FIELD", "TAIL", "INIT", "CONSTANT", "CALLBACK", "FUNCTION", "VK_FUNCTION"]
    out += ["#ifndef ABI_%s\n#define ABI_%s(...)\n#endif\n" % (k, k) for k in kinds]
    for s, fields in structs.items():
        out.append("\n" + row("ABI_STRUCT", s, *of64[s][:2], *of32[s][:2]))
        if [f for f, _ in fields] != list(of64[s][3]) or list(of64[s][3]) != list(of32[s][3]):
            sys.exit("%s: its fields were not read" % s)
        out += [row("ABI_FIELD", s, f, pointer_to(t), of64[s][3][f], of32[s][3][f])
                for f, t in fields]
        out.append(row("ABI_TAIL", s, fields[-1][0], of64[s][2], of32[s][2]))
        out.append(row("ABI_INIT", s, zero(s, structs, callbacks, enums)))
    out.append("\n")
    for c in names:
        v = str(value[c]) if type_[c] == "int" else "0x%xu" % value[c]
        out.append(row("ABI_CONSTANT", c, type_[c], v))
    out.append("\n")
    for f, t in callbacks.items():
        result, params = re.fullmatch(r"(.*?) ?\(\*\)(\(.*\))", t).groups()
        out.append(row("ABI_CALLBACK", f, result, params))
    out.append("\n")
    for f, t in functions.items():
        vk = re.search(r"JB_VK_API[^;(]*\b%s\(" % f, text)
        out.append(row("ABI_VK_FUNCTION" if vk else "ABI_FUNCTION", f, *signature(t)))
    out.append("\n" + "".join("#undef ABI_%s\n" % k for k in kinds))
    print("%d structs with %d fields, %d constants, %d callbacks, %d functions" % (
        len(structs), sum(map(len, structs.values())), len(names), len(callbacks),
        len(functions)))
    return "".join(out)


if len(sys.argv) not in (2, 3) or sys.argv[2:] not in ([], ["--check"]):
    sys.exit(__doc__)
CLANG = sys.argv[1]
PATH = os.path.join(HERE, "tables.h")
new = tables()
if sys.argv[2:]:
    if open(PATH).read() != new:
        sys.exit("tests/abi/tables.h is not what tests/abi/tables.py writes")
else:
    open(PATH, "w").write(new)
