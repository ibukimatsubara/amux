#!/usr/bin/env python3
"""Replace one author/committer email on the commits in `BRANCH --not BASE`.

Every other commit object, including all of BASE and the tags on it, stays
byte-identical, so their SHAs do not change. A rewritten commit loses its
signature, because the signature no longer matches the content.

Usage:
  rewrite-email.py REPO BRANCH BASE OLD_EMAIL NEW_EMAIL

Updates refs/heads/BRANCH and prints how many commits were rewritten.
"""
import subprocess
import sys

repo, branch, base, old, new = sys.argv[1:6]
old_b, new_b = f"<{old}>".encode(), f"<{new}>".encode()


def git(*args, inp=None):
    return subprocess.run(["git", "-C", repo, *args], input=inp,
                          capture_output=True, check=True).stdout


def drop_signature(header):
    keep, in_sig = [], False
    for line in header.split(b"\n"):
        if line.startswith(b"gpgsig"):
            in_sig = True
            continue
        if in_sig and line.startswith(b" "):
            continue
        in_sig = False
        keep.append(line)
    return b"\n".join(keep)


revs = git("rev-list", "--reverse", "--topo-order", branch, "--not", base).split()
cat = subprocess.Popen(["git", "-C", repo, "cat-file", "--batch"],
                       stdin=subprocess.PIPE, stdout=subprocess.PIPE)
remap = {}
for c in revs:
    cat.stdin.write(c + b"\n")
    cat.stdin.flush()
    _, _, size = cat.stdout.readline().split()
    raw = cat.stdout.read(int(size))
    cat.stdout.read(1)
    head, sep, msg = raw.partition(b"\n\n")
    out = []
    for line in head.split(b"\n"):
        if line.startswith(b"parent "):
            p = line[7:]
            line = b"parent " + remap.get(p, p)
        elif line.startswith((b"author ", b"committer ")):
            line = line.replace(old_b, new_b)
        out.append(line)
    new_head = b"\n".join(out)
    if new_head != head:
        new_raw = drop_signature(new_head) + sep + msg
        remap[c] = git("hash-object", "-t", "commit", "-w", "--stdin",
                       inp=new_raw).strip()
cat.stdin.close()
cat.wait()

tip = git("rev-parse", branch).strip()
new_tip = remap.get(tip, tip).decode()
git("update-ref", f"refs/heads/{branch}", new_tip)
print(f"rewritten {len(remap)} of {len(revs)} commits; {branch} -> {new_tip}")
