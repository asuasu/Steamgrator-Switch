"""Usage: py -3 app/tools/check_lang.py
Exits with 1 when en.txt lacks a key or a placeholder doesn't match.
"""
import pathlib
import re
import sys

APP = pathlib.Path(__file__).resolve().parents[1]
SRC = APP / "source"
LANG = APP / "romfs" / "lang"


def read_table(p):
    t = {}
    for line in p.read_text(encoding="utf-8-sig").splitlines():
        s = line.strip()
        if not s or s.startswith("#") or "=" not in line:
            continue
        k, v = line.split("=", 1)
        t[k.strip()] = v[1:] if v.startswith(" ") else v
    return t


def used_keys():
    keys = set()
    for f in list(SRC.glob("*.cpp")) + list(SRC.glob("*.h")):
        text = f.read_text(encoding="utf-8")
        keys |= set(re.findall(r'\btrf?\(\s*"([a-z][A-Za-z0-9_.]+)"', text))
        # keys passed through a variable
        keys |= set(re.findall(r'"((?:val|lender_pos|opt\.[A-Za-z0-9_]+\.v|msg|launch|row|hint|meta|filter\.ram|filter\.type|order|upd|acct)\.[A-Za-z0-9_.]+)"', text))
        if f.name == "ui.cpp":
            m = re.search(r"kFexOpts = \{(.*?)\n\};", text, re.S)
            for k in re.findall(r'^    \{"([A-Za-z0-9_]+)",', m.group(1), re.M):
                keys |= {f"opt.{k}.label", f"opt.{k}.desc"}
            m = re.search(r"kFexCats = \{(.*?)\n\};", text, re.S)
            for c in re.findall(r'\{"([a-z0-9]+)",', m.group(1)):
                keys |= {f"cat.{c}", f"cat.{c}.desc"}
            m = re.search(r"kPresets\[\] = \{(.*?)\};", text, re.S)
            for p in re.findall(r'\{"([a-z]+)",', m.group(1)):
                keys |= {f"preset.{p}", f"preset.{p}.desc"}
            keys |= set(re.findall(r'data-i18n=\\?"([a-z][A-Za-z0-9_.]+)', text))
    for f in (APP / "romfs" / "theme").glob("*.rml"):
        keys |= set(re.findall(r'data-i18n="([a-z][A-Za-z0-9_.]+)"', f.read_text(encoding="utf-8")))
    keys.discard("opt.SMCChecks.v")
    return keys


def main():
    keys = used_keys()
    tables = {p.stem: read_table(p) for p in sorted(LANG.glob("*.txt"))}
    en = tables.get("en", {})
    bad = False
    missing = sorted(keys - en.keys())
    if missing:
        bad = True
        print(f"en.txt lacks {len(missing)} key(s) the code uses:")
        for k in missing:
            print("  ", k)
    for code, t in tables.items():
        lacks = sorted(k for k in en if k not in t)
        unused = sorted(k for k in t if k not in keys and not k.startswith("fmt."))
        ph = [k for k in t if k in en and sorted(re.findall(r"\{\d\}", t[k])) != sorted(re.findall(r"\{\d\}", en[k]))]
        print(f"{code}: {len(t)} keys, {len(lacks)} missing (English shown), {len(unused)} unused, {len(ph)} placeholder mismatches")
        for k in lacks:
            print("   missing:", k)
        for k in unused:
            print("   unused:", k)
        for k in ph:
            print("   placeholders differ:", k)
            bad = True
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
