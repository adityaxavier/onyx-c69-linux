#!/usr/bin/env python3
"""Download Ubuntu arm64 packages plus everything they depend on.
usage: debs.py CACHEDIR package... ; prints the path of each .deb"""
import gzip, hashlib, os, re, sys, urllib.request
BASE = "http://ports.ubuntu.com/"
cache, want = sys.argv[1], sys.argv[2:]
os.makedirs(cache, exist_ok=True)
def get(path, name):
    f = os.path.join(cache, name)
    if not os.path.exists(f):
        with urllib.request.urlopen(BASE + path, timeout=60) as r, open(f + ".part", "wb") as o:
            o.write(r.read())
        os.rename(f + ".part", f)
    return f
pk, prov = {}, {}
base = os.environ.get("SUITE", "noble")
for suite in (base, base + "-updates", base + "-security"):
    for comp in ("main", "universe"):
        f = get(f"dists/{suite}/{comp}/binary-arm64/Packages.gz", f"{suite}-{comp}.gz")
        for para in gzip.open(f, "rt", encoding="utf-8").read().split("\n\n"):
            d = dict(l.split(": ", 1) for l in para.split("\n") if ": " in l and l[0] != " ")
            if d:
                pk[d["Package"]] = d
                for p in d.get("Provides", "").split(","):
                    if p.strip(): prov[p.split()[0]] = d["Package"]
# Only needed by maintainer scripts, which never run here.
SKIP = {"adduser", "debconf", "debconf-2.0", "gcc-14-base", "readline-common", "qrtr-tools"}
done = set()
while want:
    n = want.pop()
    n = n if n in pk else prov.get(n, n)
    if n in done or n in SKIP: continue
    done.add(n)
    for dep in re.split(r",\s*", pk[n].get("Depends", "")):
        if dep: want.append(re.split(r"[ :(|]", dep)[0])
for n in sorted(done):
    f = get(pk[n]["Filename"], os.path.basename(pk[n]["Filename"]))
    if hashlib.sha256(open(f, "rb").read()).hexdigest() != pk[n]["SHA256"]:
        sys.exit("bad checksum: " + f)
    print(f)
