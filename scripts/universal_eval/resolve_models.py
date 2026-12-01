#!/usr/bin/env python3
"""U6a candidate resolution. Stdlib only, downloads nothing.

For each candidate this records the identity a run file has to quote before
its numbers count (fix-list-8 R8-05):

  * `full_name@revision` with the revision a 40-hex commit. A mutable branch
    is never accepted as identity: `--pin` requires the caller to state the
    commit, and a repo whose resolved HEAD differs from the pin is marked
    unresolved rather than silently re-pinned.
  * license, gated/private flags, total snapshot bytes,
  * per-file size and, where the Hub exposes an LFS oid, the sha256 of the
    bytes. A file without an oid is reported as `sha256: null`, never as a
    passing hash.

`native_feasible` is deliberately *not* decided here. It is written as
`false` with a reason, and only a U6b spike that actually loads the artifact
in a native runtime may flip it. `select_u6a.legal()` refuses a candidate
whose resolution has no feasibility record, which is what stops a Python
measurement from being promoted on the strength of a Hugging Face API reply.

Paths are arguments, not author absolute paths (R8-12). The default output
path is relative to the repository root derived from `__file__`.

Usage:
  python resolve_models.py --out resolution.json [--pin label=sha40 ...]
      [--timeout 60]
"""
import argparse
import json
import os
import sys
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import integrity  # noqa: E402

API = "https://huggingface.co/api/models/"
HDRS = {"User-Agent": "crow-u6a-resolve"}

# (label, repo, frozen_revision_or_None)
CANDIDATES = [
    ("production-blink", "minishlab/blink-multilingual-64M",
     "a7198ef875b9a756b8b641ab064542f7408e50f3"),
    ("bge-m3", "BAAI/bge-m3", None),
    ("Qwen3-Embedding-0.6B", "Qwen/Qwen3-Embedding-0.6B", None),
    ("microsoft/harrier-oss-v1-0.6b", "microsoft/harrier-oss-v1-0.6b", None),
    ("bge-reranker-v2-m3", "BAAI/bge-reranker-v2-m3", None),
    ("Qwen3-Reranker-0.6B", "Qwen/Qwen3-Reranker-0.6B", None),
]


def fetch_json(url, timeout):
    req = urllib.request.Request(url, headers=HDRS)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def resolve_one(label, repo, frozen, pins, timeout):
    record = {"label": label, "repo": repo, "frozen_revision": frozen,
              "pin": pins.get(label)}
    try:
        info = fetch_json(API + repo, timeout)
        head = info.get("sha")
        rev = frozen or pins.get(label) or head
        integrity.check_revision(rev, "%s revision" % label)
        record["head_revision"] = head
        if head and head != rev:
            record["error"] = ("resolved HEAD %s differs from the pinned "
                               "revision %s: re-pin explicitly" % (head, rev))
            record["native_feasible"] = False
            record["native_feasible_reason"] = "identity drift"
            return record
        tree = fetch_json(API + repo + "/tree/" + rev + "?recursive=true",
                          timeout)
        files = []
        total = 0
        hashed = 0
        for item in tree:
            if item.get("type") != "file":
                continue
            size = item.get("size") or 0
            total += size
            oid = (item.get("lfs") or {}).get("oid")
            if oid:
                hashed += 1
            files.append({"path": item.get("path"), "size": size,
                          "sha256": oid})
        files.sort(key=lambda f: f["path"])
        record.update({
            "revision": rev,
            "full_identity": "%s@%s" % (repo, rev),
            "license": (info.get("cardData") or {}).get("license"),
            "license_name": (info.get("cardData") or {}).get("license_name"),
            "private": info.get("private"),
            "gated": info.get("gated"),
            "total_bytes": total,
            "n_files": len(files),
            "n_files_with_sha256": hashed,
            "native_feasible": False,
            "native_feasible_reason": (
                "no native load measured; U6b spike required before this "
                "artifact may be promoted"),
            "files": files,
        })
    except Exception as exc:                              # noqa: BLE001
        record["error"] = "%s: %s" % (type(exc).__name__, exc)
        record["native_feasible"] = False
        record["native_feasible_reason"] = "unresolved"
    return record


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(
        integrity.REPO_ROOT, "scratch", "u6a", "resolution.json"))
    ap.add_argument("--pin", nargs="*", default=[],
                    help="label=sha40 for candidates with no frozen revision")
    ap.add_argument("--timeout", type=int, default=60)
    ap.add_argument("--offline", action="store_true",
                    help="write only the frozen/pinned records, no network")
    args = ap.parse_args(argv)

    pins = {}
    for item in args.pin:
        if "=" not in item:
            raise SystemExit("--pin expects label=sha40, got %r" % item)
        label, rev = item.split("=", 1)
        pins[label] = integrity.check_revision(rev, "%s pin" % label)

    out = []
    for label, repo, frozen in CANDIDATES:
        if args.offline:
            rev = frozen or pins.get(label)
            out.append({
                "label": label, "repo": repo, "frozen_revision": frozen,
                "pin": pins.get(label), "revision": rev,
                "full_identity": ("%s@%s" % (repo, rev)) if rev else None,
                "native_feasible": False,
                "native_feasible_reason": "offline: identity not re-verified",
                "files": [],
            })
            print("OFFLINE", label, rev, flush=True)
            continue
        rec = resolve_one(label, repo, frozen, pins, args.timeout)
        out.append(rec)
        if "error" in rec:
            print("UNRESOLVED", label, rec["error"], flush=True)
        else:
            print("RESOLVED", label, rec["revision"],
                  "%.1f MB" % (rec["total_bytes"] / 1e6),
                  "license=%s" % rec.get("license"),
                  "hashed=%d/%d" % (rec["n_files_with_sha256"], rec["n_files"]),
                  flush=True)

    parent = os.path.dirname(os.path.abspath(args.out))
    if parent:
        os.makedirs(parent, exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as fh:
        json.dump(out, fh, indent=2, sort_keys=True)
    print("wrote", args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())