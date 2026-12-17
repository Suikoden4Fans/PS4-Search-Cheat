"""
Check the .json files that the C tests wrote, with a real JSON parser.

  python3 -I verify_json.py tests <dir>     files written by test_main (CS_TEST_OUT)
  python3 -I verify_json.py corpus <dir>    output of json_corpus <dir> <files...>

Run with -I so that nothing in the current folder is imported.
"""
import json
import os
import sys

EXPECT_A = {"name": "Corpus test A", "type": "checkbox",
            "memory": [{"offset": "1EE0898", "on": "3F420F00", "off": "64000000"}]}
# what the menu scenario in test_app.c exports: ON value 999 at program offset 0x100, OFF value left equal to it
EXPECT_APP = {"name": "Infinite HP", "type": "checkbox",
              "memory": [{"offset": "100", "on": "E7030000", "off": "E7030000"}]}
EXPECT_B = {"name": 'Corpus test "B"', "type": "checkbox",
            "memory": [{"offset": "10", "on": "FF", "off": "00"},
                       {"offset": "20", "on": "3412", "off": "0000"}]}

problems = []


def bad(msg):
    problems.append(msg)
    print("PROBLEM:", msg)


def load_bytes(raw):
    return json.loads(raw.decode("utf-8-sig"))


def mod_ok(m):
    if not isinstance(m, dict) or m.get("type") != "checkbox" or not isinstance(m.get("name"), str):
        return False
    mem = m.get("memory")
    if not isinstance(mem, list) or not mem:
        return False
    for e in mem:
        if set(e) != {"offset", "on", "off"}:
            return False
        int(e["offset"], 16)
        a, b = bytes.fromhex(e["on"]), bytes.fromhex(e["off"])
        if len(a) != len(b) or len(a) not in (1, 2, 4):
            return False
    return True


def check_tests(d):
    names = sorted(n for n in os.listdir(d) if n.endswith(".json"))
    if not names:
        bad("no files in " + d)
    for n in names:
        path = os.path.join(d, n)
        with open(path, "rb") as f:
            raw = f.read()
        try:
            doc = load_bytes(raw)
        except Exception as e:  # noqa: BLE001
            bad("%s is not valid JSON: %s" % (n, e))
            continue
        mods = doc.get("mods")
        if not isinstance(mods, list):
            bad("%s: mods is not a list" % n)
            continue
        by_name = {m.get("name"): m for m in mods if isinstance(m, dict)}
        hp = by_name.get("Infinite HP")
        if n.startswith("new_file"):
            hp = None  # these files are made from a different, smaller list
        if n == "app_export.json":
            hp = None  # made by the menu scenario, with its own values (checked below)
            if by_name.get("Infinite HP") != EXPECT_APP or len(mods) != 1:
                bad("app_export.json: wrong content: %r" % (mods,))
            if (doc.get("id"), doc.get("version")) != ("CUSA00001", "01.00"):
                bad("app_export.json: wrong game id or version")
        if hp is not None and hp != {"name": "Infinite HP", "type": "checkbox",
                                     "memory": [{"offset": "1EE0898", "on": "3F420F00", "off": "64000000"}]}:
            bad("%s: Infinite HP is wrong: %r" % (n, hp))
        q = by_name.get('Quote "x" and back\\slash')
        if q is not None and q["memory"] != [{"offset": "10", "on": "FF", "off": "00"},
                                              {"offset": "20", "on": "3412", "off": "0000"}]:
            bad("%s: quote cheat is wrong: %r" % (n, q))
        for m in mods:
            if isinstance(m, dict) and m.get("name") in ("Infinite HP", 'Quote "x" and back\\slash', "Max Money") \
                    and not mod_ok(m):
                bad("%s: mod %r has the wrong shape" % (n, m.get("name")))
        names_list = [m.get("name") for m in mods if isinstance(m, dict)]
        for nm in set(names_list):
            if nm in ("Infinite HP", "Max Money") and names_list.count(nm) != 1:
                bad("%s: %r appears %d times" % (n, nm, names_list.count(nm)))
        if n == "merge_basic.json":
            if names_list != ["Old cheat", "Infinite HP", 'Quote "x" and back\\slash']:
                bad("merge_basic order: %r" % names_list)
            if doc.get("credits") != ["somebody"] or doc.get("id") != "CUSA00001":
                bad("merge_basic lost other keys")
        if n == "export_into_foreign.json":
            if names_list[0] != "Old cheat" or doc.get("credits") != ["somebody"]:
                bad("export_into_foreign: %r" % names_list)
        if n == "export_merged.json" and names_list != ["Infinite HP", "Max Money"]:
            bad("export_merged: %r" % names_list)
        if n == "merge_big.json" and len(mods) != 4002:
            bad("merge_big: %d mods" % len(mods))
        if n == "new_file.json":
            if doc.get("name") != 'My "Game"' or doc.get("id") != "CUSA00001" or doc.get("process") != "eboot.bin":
                bad("new_file header: %r" % {k: doc.get(k) for k in ("name", "id", "process")})
        if n == "new_file_empty.json" and mods != []:
            bad("new_file_empty has mods")
    print("tests: %d file(s) parsed" % len(names))


def check_corpus(d):
    idx = sorted({int(n.split(".")[0]) for n in os.listdir(d) if n.endswith(".src")})
    merged = refused = invalid_src = 0
    for i in idx:
        with open(os.path.join(d, "%d.src" % i), "rb") as f:
            src = f.read()
        with open(os.path.join(d, "%d.rc" % i)) as f:
            rc, added, idem = (int(x) for x in f.read().split())
        try:
            sdoc = load_bytes(src)
            src_valid = True
        except Exception:  # noqa: BLE001
            src_valid = False
        has_mods = src_valid and isinstance(sdoc, dict) and isinstance(sdoc.get("mods"), list)

        if rc != 0:
            refused += 1
            if has_mods:
                bad("file %d: valid cheat file was refused (rc %d)" % (i, rc))
            continue

        if not src_valid:
            invalid_src += 1
            print("note: file %d is not valid JSON by Python's parser but was merged anyway" % i)
        with open(os.path.join(d, "%d.json" % i), "rb") as f:
            out = f.read()
        merged += 1
        if added != 2:
            bad("file %d: added %d" % (i, added))
        if idem != 1:
            bad("file %d: merging twice added something" % i)
        if not src_valid:
            continue
        try:
            odoc = load_bytes(out)
        except Exception as e:  # noqa: BLE001
            bad("file %d: merged text is not valid JSON: %s" % (i, e))
            continue
        old_mods = sdoc["mods"]
        new_mods = odoc["mods"]
        if new_mods != old_mods + [EXPECT_A, EXPECT_B]:
            bad("file %d: mods differ from old + two new ones" % i)
        so = {k: v for k, v in sdoc.items() if k != "mods"}
        oo = {k: v for k, v in odoc.items() if k != "mods"}
        if so != oo or list(sdoc.keys()) != list(odoc.keys()):
            bad("file %d: other keys changed" % i)
        if old_mods:  # a pure insertion: everything else is byte for byte what it was
            p = 0
            m = min(len(src), len(out))
            while p < m and src[p] == out[p]:
                p += 1
            k = len(out) - len(src)
            if k <= 0 or out[p + k:] != src[p:]:
                bad("file %d: not a pure insertion" % i)
    print("corpus: %d files, %d merged, %d refused, %d merged although not strict JSON, %d problem(s) so far"
          % (len(idx), merged, refused, invalid_src, len(problems)))


def main():
    if len(sys.argv) != 3 or sys.argv[1] not in ("tests", "corpus"):
        print(__doc__)
        return 2
    (check_tests if sys.argv[1] == "tests" else check_corpus)(sys.argv[2])
    if problems:
        print("%d problem(s)" % len(problems))
        return 1
    print("all good")
    return 0


if __name__ == "__main__":
    sys.exit(main())
