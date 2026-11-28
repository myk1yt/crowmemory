#!/usr/bin/env python3
"""Authoring-time builder for fixtures/multilingual/legacy_native_v15/crow.db.

Never run by CTest. The fixture is a frozen pre-multilingual user home produced
by the CURRENT (v1.5.0) binary: 75 multilingual rows ingested through one
`crow serve-stdio` session with the vendored potion-base-8M model in place, so
the rows carry real model-space vectors and old-tokenizer tokens. Migration
tests copy this file into a private home and assert conversion/rollback.

Regeneration (from the repository root):

  python native_tests/fixtures/multilingual/make_legacy_fixture.py \
      --binary build/crow.exe --models models/potion-base-8M

then update native_tests/fixtures/MANIFEST.sha256 (sha256sum) as documented in
TEST_READY.md section 7.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", default="build/crow.exe", type=Path)
    ap.add_argument("--models", default="models/potion-base-8M", type=Path)
    ap.add_argument("--out", default=HERE / "legacy_native_v15" / "crow.db",
                    type=Path)
    args = ap.parse_args()

    corpus = json.loads((HERE / "corpus.json").read_text(encoding="utf-8"))
    binary = args.binary.resolve()
    if not binary.exists():
        raise SystemExit(f"binary not found: {binary}")

    tmp = Path(tempfile.mkdtemp(prefix="crow_t0_fixture_"))
    try:
        home = tmp / "home"
        (home / "models").mkdir(parents=True)
        shutil.copytree(args.models.resolve(),
                        home / "models" / args.models.name)
        env = dict(os.environ)
        env["CROW_HOME"] = str(home)
        env["CROW_DEPLOY_HOME"] = str(tmp / "deploy")
        env["CROW_TEST_NOW"] = "1763000000"

        frames = []
        for i, m in enumerate(corpus["memories"], start=1):
            frames.append(json.dumps({
                "jsonrpc": "2.0", "id": i, "method": "tools/call",
                "params": {"name": "crow_ingest", "arguments": {
                    "key": m["key"], "value": m["value"],
                    "register": m["register"], "polarity": m["polarity"]}},
            }, ensure_ascii=False))
        payload = "\n".join(frames) + "\n"
        proc = subprocess.run([str(binary), "serve-stdio"], input=payload,
                              capture_output=True, text=True, encoding="utf-8",
                              env=env, timeout=300)
        replies = [json.loads(l) for l in proc.stdout.splitlines() if l.strip()]
        ok = 0
        for r in replies:
            text = r.get("result", {}).get("content", [{}])[0].get("text", "")
            if json.loads(text).get("status") == "ingested":
                ok += 1
        print(f"session exit={proc.returncode} ingested={ok}/75")
        if ok != 75:
            print(proc.stderr[-2000:])
            raise SystemExit("fixture seed incomplete")

        db = home / "crow.db"
        if not db.exists():
            raise SystemExit("no crow.db produced")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(db, args.out)
        h = hashlib.sha256(args.out.read_bytes()).hexdigest()
        print(f"wrote {args.out} ({args.out.stat().st_size} bytes)")
        print(f"sha256 {h}  {args.out.relative_to(HERE.parent.parent)}")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
