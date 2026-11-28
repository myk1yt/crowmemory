#!/usr/bin/env python3
"""Independent reference-golden generator for fixtures/multilingual/.

Authoring-time only; CTest never runs this. Goldens are the output of the PINNED
REFERENCE (see golden_metadata.json), never of the native crow binary.

  generate:  python generate_goldens.py --tokenizer tokenizer.json \
                 [--model model.safetensors] [--out goldens_token_ids.json]
  verify:    python generate_goldens.py --tokenizer tokenizer.json \
                 --verify goldens_token_ids.json

The tokenizer file must hash to the value pinned in golden_metadata.json
(169193dd66d750ee493719971bb325ecd35347fe2145d1e7eb4b863f7b5a19c0) and the
model file to e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f38bfe2d4a965b3d0.

Pieces are counted after the reference pipeline and capped at 1024 by dropping
the tail (the declared Crow cap). Texts where the reference itself emits [UNK]
keep their exact IDs and are listed under texts_with_reference_unk.
"""
import argparse
import hashlib
import json
import sys
from pathlib import Path

PIN_TOKENIZER = "169193dd66d750ee493719971bb325ecd35347fe2145d1e7eb4b863f7b5a19c0"
PIN_MODEL = "e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f38bfe2d4a965b3d0"
CAP = 1024
UNK_ID = 1
PANGRAM = "the quick brown fox jumps over the lazy dog "
PANGRAM_REPEATS = 150  # >1024 WordPiece pieces so the 1024-piece cap bites


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def corpus_texts(corpus: dict) -> dict:
    texts = {}
    for m in corpus["memories"]:
        texts[f"mem:{m['id']}:key"] = m["key"]
        texts[f"mem:{m['id']}:value"] = m["value"]
        texts[f"q:{m['id']}:exact"] = m["exact"]
        texts[f"q:{m['id']}:paraphrase"] = m["paraphrase"]
        texts[f"q:{m['id']}:cross"] = m["cross"]["query"]
    for i, u in enumerate(corpus["unrelated"]):
        texts[f"unrelated:{i}"] = u["query"]
    for e in corpus["edge_cases"]:
        for j, q in enumerate(e["match"]):
            texts[f"edge:{e['name']}:match:{j}"] = q
        for j, q in enumerate(e["forbid"]):
            texts[f"edge:{e['name']}:forbid:{j}"] = q
        texts[f"edge:{e['name']}:key"] = e["key"]
        texts[f"edge:{e['name']}:value"] = e["value"]
    for mx in corpus["mixed"]:
        texts[f"mixed:{mx['name']}:query"] = mx["query"]
        texts[f"mixed:{mx['name']}:control"] = mx["control_query"]
        for k, mm in enumerate(mx["memories"]):
            texts[f"mixed:{mx['name']}:mem{k}:key"] = mm["key"]
            texts[f"mixed:{mx['name']}:mem{k}:value"] = mm["value"]
    texts["trunc:repeat_pangram"] = PANGRAM * PANGRAM_REPEATS
    return texts


def encode_all(tokenizer_path: Path, texts: dict, model_path: Path | None):
    from tokenizers import Tokenizer  # pinned runtime, see golden_metadata.json

    if sha256_file(tokenizer_path) != PIN_TOKENIZER:
        raise SystemExit(f"tokenizer sha256 mismatch: {tokenizer_path}")
    if model_path is not None and sha256_file(model_path) != PIN_MODEL:
        raise SystemExit(f"model sha256 mismatch: {model_path}")
    tok = Tokenizer.from_file(str(tokenizer_path))
    unk_count = tok.token_to_id("[UNK]")
    assert unk_count == UNK_ID, unk_count

    out = {}
    unk_texts = []
    for label, text in texts.items():
        enc = tok.encode(text, add_special_tokens=False)
        ids = list(enc.ids)
        capped = ids[:CAP]
        unk = sum(1 for i in ids if i == UNK_ID)
        if unk:
            unk_texts.append(label)
        out[label] = {
            "text": text,
            "ids": capped,
            "n_pieces_full": len(ids),
            "truncated": len(ids) > CAP,
            "unk_count": unk,
        }
    return out, unk_texts


def encode_vectors(model_path: Path, goldens: dict):
    import numpy as np
    from safetensors import safe_open

    with safe_open(str(model_path), framework="np") as f:
        matrix = f.get_tensor("embeddings")
        if matrix.dtype != np.float32:
            matrix = matrix.astype(np.float32)
    if matrix.shape != (250000, 256):
        raise SystemExit(f"unexpected matrix shape {matrix.shape}")

    vectors = {}
    for label, g in goldens.items():
        if not label.startswith(("mem:", "edge:", "mixed:")):
            continue
        if not label.endswith((":key", ":value")):
            continue
        ids = [i for i in g["ids"] if i != UNK_ID]
        if not ids:
            continue
        v = matrix[np.asarray(ids, dtype=np.int64)].mean(axis=0)
        n = float(np.linalg.norm(v))
        if n > 0:
            v = v / n
        vectors[label] = [round(float(x), 7) for x in v]
    return vectors


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tokenizer", required=True, type=Path)
    ap.add_argument("--model", type=Path, default=None)
    ap.add_argument("--corpus", type=Path,
                    default=Path(__file__).with_name("corpus.json"))
    ap.add_argument("--out", type=Path,
                    default=Path(__file__).with_name("goldens_token_ids.json"))
    ap.add_argument("--verify", type=Path, default=None,
                    help="re-encode and diff against an existing golden file")
    args = ap.parse_args()

    corpus = json.loads(args.corpus.read_text(encoding="utf-8"))
    texts = corpus_texts(corpus)
    goldens, unk_texts = encode_all(args.tokenizer, texts, args.model)

    if args.verify:
        existing = json.loads(args.verify.read_text(encoding="utf-8"))
        diffs = []
        for label, g in goldens.items():
            old = existing.get("texts", {}).get(label)
            if old is None:
                diffs.append(f"missing in golden: {label}")
            elif old["ids"] != g["ids"]:
                diffs.append(f"id mismatch: {label}")
        for label in existing.get("texts", {}):
            if label not in goldens:
                diffs.append(f"extra in golden: {label}")
        print(f"verified {len(goldens)} texts against {args.verify.name}: "
              f"{len(diffs)} diff(s)")
        for d in diffs[:20]:
            print("  D", d)
        return 1 if diffs else 0

    doc = {
        "schema": "crow-multilingual-goldens-token-ids/1",
        "generator": "generate_goldens.py (pinned reference, never native output)",
        "reference": json.loads(Path(__file__).with_name("golden_metadata.json")
                                .read_text(encoding="utf-8"))["reference"],
        "piece_cap": CAP,
        "corpus_sha256": sha256_file(args.corpus),
        "tokenizer_sha256": PIN_TOKENIZER,
        "texts_with_reference_unk": unk_texts,
        "texts": goldens,
    }
    if args.model is not None:
        doc["model_sha256"] = PIN_MODEL
        vectors = encode_vectors(args.model, goldens)
        vpath = args.out.with_name("goldens_vectors.json")
        vpath.write_text(json.dumps(
            {"schema": "crow-multilingual-goldens-vectors/1",
             "model_sha256": PIN_MODEL,
             "tokenizer_sha256": PIN_TOKENIZER,
             "pipeline": "drop [UNK], mean of ID rows over F32 matrix, L2 normalize",
             "dim": 256,
             "vectors": vectors}, ensure_ascii=False, indent=1),
            encoding="utf-8")
        print(f"wrote {vpath.name} ({len(vectors)} vectors)")
    args.out.write_text(json.dumps(doc, ensure_ascii=False, indent=1),
                        encoding="utf-8")
    trunc = goldens["trunc:repeat_pangram"]
    print(f"wrote {args.out.name}: {len(goldens)} texts, "
          f"{len(unk_texts)} with reference [UNK], "
          f"truncation case n_pieces_full={trunc['n_pieces_full']} "
          f"capped={len(trunc['ids'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
