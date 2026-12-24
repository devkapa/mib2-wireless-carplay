#!/usr/bin/env python3
"""D-092: a branch-for-branch model of the unit's uaputl 4.10 parse_domain_file (K4525 app.img /armle/sbin/uaputl,
0x116f44..0x117384), run against lab5g/config/80211d_domain.conf. Usage: check_80211d_domain.py <file>.

Model (from the disassembly): tokens = fscanf("%63s"). Phase 1: a token equal to "COUNTRY:" makes the NEXT token the
current domain name; the token equal to the country code ends phase 1. Phase 2: "DOMAIN:" + the domain name opens a
block; with band & 3 (2.4 GHz) the first block is used, with band 4 (5 GHz) only from the second one on (the first sets
dflag); a further "DOMAIN:" ends a block unless band & 4. Inside a block each token: field index += 1, a comma in the
token resets the index after this token; strtok(", ") piece -> "0x" hex or all-digit decimal, else "ERR: Only Number
values are allowed"; field 0/1/2 = first channel / channel count / max power, field 2 completes a subband; index > 2 =
"ERR: Incorrect 80211d_domain.conf file". The fscanf that hits end-of-file ends the parse BEFORE that token is used.
"""
import re, sys


def parse(text, country, band):
    toks = text.split()
    i = 0
    dom, nxt, found = None, False, False
    while i < len(toks):                       # phase 1
        t = toks[i]; i += 1
        if nxt:
            dom, nxt = t[:63], False
        if t == "COUNTRY:":
            nxt = True
        if t == country:
            found = True
            break
    if not found:
        return None, "No match found for Country = %s" % country
    subs, cur = [], [None, None, None]
    sl, comma, in_dom, dflag, want_name = -1, False, False, False, False
    while i < len(toks):                       # phase 2
        t = toks[i]; i += 1
        if i == len(toks) and not text.endswith(("\n", " ", "\t")):
            break                              # EOF reached by this fscanf: the token is never used
        if in_dom:
            if t == "DOMAIN:":
                if not band & 4:
                    break
                comma, sl, in_dom, want_name = False, -1, False, False
                continue
            sl += 1
            if "," in t:
                comma = True
            piece = [p for p in re.split(r"[ ,]", t) if p]
            if piece:
                p = piece[0]
                ok = re.fullmatch(r"0[xX][0-9a-fA-F]+", p) or re.fullmatch(r"[0-9]+", p)
                if not ok:
                    return None, "ERR: Only Number values are allowed"
                v = int(p, 16) if p.lower().startswith("0x") else int(p)
                if sl > 2:
                    return None, "ERR: Incorrect 80211d_domain.conf file"
                cur[sl] = v & 0xff
                if sl == 2:
                    subs.append(tuple(cur)); cur = [None, None, None]
            if comma:
                comma, sl = False, -1
            continue
        if want_name and t == dom:
            if (band & 3) or dflag:
                in_dom, want_name = True, False
                continue
            dflag, want_name = True, False
        if not in_dom and t == "DOMAIN:":
            want_name = True
    return subs, None


def main():
    text = open(sys.argv[1]).read()
    fails = 0

    def check(ok, what):
        nonlocal fails
        print(("PASS " if ok else "FAIL ") + what)
        fails += 0 if ok else 1

    s5, e5 = parse(text, "AU", 4)
    check(e5 is None and s5 == [(36, 4, 20), (149, 5, 20)], "5 GHz (channel > 14, band 4): %s" % (s5 or e5))
    s2, e2 = parse(text, "AU", 3)
    check(e2 is None and s2 == [(1, 13, 20)], "2.4 GHz (band 3): %s" % (s2 or e2))
    check(parse(text, "US", 4)[0] is None, "an unknown country is refused")
    check("#" not in text, "no comment characters (the parser reads every token)")
    check(text.endswith("\n"), "ends with a newline (the last token is read before end-of-file)")
    # the model reproduces the format pitfalls the disassembly shows
    check(parse("COUNTRY: D\nAU\nDOMAIN: D\n1 13 20\nDOMAIN: D\n36 4 20 149 5 20\n", "AU", 4)[1] is not None,
          "model: triples without commas are refused (index > 2)")
    check(parse("COUNTRY: D\nAU\nDOMAIN: D\n1 13 20\nDOMAIN: D\n# x\n36 4 20,\n", "AU", 4)[1] is not None,
          "model: a comment inside a block is refused")
    print("check_80211d_domain: " + ("ALL PASS" if not fails else "%d FAILED" % fails))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
