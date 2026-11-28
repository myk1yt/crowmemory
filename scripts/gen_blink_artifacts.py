#!/usr/bin/env python3
"""Derive Crow's blink-multilingual-64M artifacts from the pinned tokenizer.

Development-time only: CTest never runs this and the runtime never reads
`tokenizer.json`. The pinned reference (see
native_tests/fixtures/multilingual/golden_metadata.json) is reduced once to two
compact data files the native loader maps, plus a provenance manifest that
install governance pins.

  derive artifacts:
      python gen_blink_artifacts.py --tokenizer tokenizer.json \
          --model model.safetensors --out models/blink-multilingual-64M
  verify a derived tree against the pinned sources:
      python gen_blink_artifacts.py --tokenizer tokenizer.json \
          --model model.safetensors --out models/blink-multilingual-64M --verify
  print the Unicode tables the native normalizer needs:
      python gen_blink_artifacts.py --tokenizer tokenizer.json --print-tables

Layout written by --out (all derived deterministically, no timestamps):

  vocab.txt         220000 lines, WordPiece vocabulary, ID = line index
  added_tokens.txt  30002 lines: line 0 = "[PAD]" (ID 0), line 1 = "[UNK]"
                    (ID 1), line 2 + k = ID 220000 + k
  vocab.index         compiled, mmap-able WordPiece index (offsets, lengths,
                      prebuilt open-addressing hash table) for the loader
  added_tokens.index  the same compiled form for the added-token block
  blink_manifest.json  source pins, derived hashes, counts, recipe

The two .index files are a pure function of the text files' bytes: the
loader maps them, binds a 128-bit content hash of the text file against
the bytes it mapped, and only then skips its per-process table build. A
missing or mismatched index falls back to the runtime build exactly as
before, so hand-copied and CRLF-translated trees keep working.

The runtime maps `vocab.txt` for greedy WordPiece and `added_tokens.txt` for
the raw leftmost-longest added-token match that runs before normalisation.
The two ID blocks are validated arithmetically at load: the tensor row count
must equal 220000 + 30002 - 2, so a foreign tokenizer cannot be mapped onto
the pinned matrix.

Derivation of vocab.txt and added_tokens.txt needs only the JSON file. The
Unicode tables (--print-tables) need the pinned reference normalizer itself
(`tokenizers==0.23.3`), because blink's clean_text and lowercase use Unicode
tables that are newer and older than the Unicode 14 tables the rest of the
encoder carries; measuring the reference over every code point is the only
honest source for them.
"""
import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

PIN_TOKENIZER = "169193dd66d750ee493719971bb325ecd35347fe2145d1e7eb4b863f7b5a19c0"
PIN_MODEL = "e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f38bfe2d4a965b3d0"
PIN_REVISION = "a7198ef875b9a756b8b641ab064542f7408e50f3"
MODEL_REPO = "minishlab/blink-multilingual-64M"

SCHEMA_MANIFEST = "crow-blink-manifest/1"
ADDED_TOKENS = 30002          # 2 specials + the contiguous 220000..249999 block
EMBEDDING_DIM = 256

# Compiled index (crow_encoder.cpp consumes these; the two sides must agree
# bit for bit). Little-endian throughout, so the layout is deterministic.
INDEX_MAGIC = b"CRVOCIDX"
INDEX_VERSION = 1
MASK64 = (1 << 64) - 1
FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211
CONTENT_SEED0 = 0x243F6A8885A308D3
CONTENT_SEED1 = 0x452821E638D01377


def splitmix_finalize(value: int) -> int:
    value = (value + 0x9E3779B97F4A7C15) & MASK64
    value = ((value ^ (value >> 30)) * 0xBF58476D1CE4E5B9) & MASK64
    value = ((value ^ (value >> 27)) * 0x94D049BB133111EB) & MASK64
    return (value ^ (value >> 31)) & MASK64


def vocab_hash64(token: bytes) -> int:
    """The exact hash the native flat table indexes with (FNV-1a + splitmix)."""
    value = FNV_OFFSET
    for byte in token:
        value ^= byte
        value = (value * FNV_PRIME) & MASK64
    return splitmix_finalize(value)


def content_hash64(data: bytes, seed: int) -> int:
    """Binds an index to the exact bytes of its text file. Word-at-a-time
    FNV-1a (little-endian) plus the same splitmix finalize; the native loader
    recomputes it over the mapped file before trusting the table."""
    value = (FNV_OFFSET ^ seed) & MASK64
    index = 0
    size = len(data)
    while index + 8 <= size:
        word = int.from_bytes(data[index:index + 8], "little")
        value ^= word
        value = (value * FNV_PRIME) & MASK64
        index += 8
    while index < size:
        value ^= data[index]
        value = (value * FNV_PRIME) & MASK64
        index += 1
    return splitmix_finalize(value)


def build_index(text: bytes) -> bytes:
    """Compile one token-per-line text file into the mmap-able index the
    runtime maps instead of rebuilding the table per process. Row order is
    line order, token bytes exclude the newline and a trailing CR, duplicate
    tokens keep their first row, and the probe sequence replicates the
    runtime build exactly (linear probing, power-of-two slots at <= 0.5
    load), so a runtime-built table and a compiled one are identical."""
    offsets: list[int] = []
    lengths: list[int] = []
    start = 0
    size = len(text)
    while start < size:
        end = text.find(b"\n", start)
        if end == -1:
            end = size
        stop = end
        if stop > start and text[stop - 1:stop] == b"\r":
            stop -= 1
        if stop == start:
            raise SystemExit(f"index derivation: blank line at row {len(offsets) + 1}")
        offsets.append(start)
        lengths.append(stop - start)
        start = end + 1
    rows = len(offsets)
    if rows == 0 or rows > 0xFFFFFFFF:
        raise SystemExit(f"index derivation: {rows} rows is outside the u32 limits")
    slots = 1
    while slots < rows * 2:
        slots *= 2
    table = [0] * slots
    mask = slots - 1
    token_row: dict[bytes, int] = {}
    for row in range(rows):
        token = text[offsets[row]:offsets[row] + lengths[row]]
        previous = token_row.get(token)
        if previous is not None:
            continue  # duplicate token: keep the first (lowest) row
        token_row[token] = row
        slot = vocab_hash64(token) & mask
        while table[slot] != 0:
            slot = (slot + 1) & mask
        table[slot] = row + 1
    header = struct.pack(
        "<8sIIIQQQ", INDEX_MAGIC, INDEX_VERSION, rows, slots,
        size, content_hash64(text, CONTENT_SEED0), content_hash64(text, CONTENT_SEED1))
    body = struct.pack(f"<{rows}I", *offsets) + struct.pack(f"<{rows}I", *lengths)
    body += struct.pack(f"<{slots}I", *table)
    return header + body


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def read_safetensors_shape(path: Path) -> tuple:
    """(rows, dim) of the `embeddings` tensor, without loading the payload."""
    with open(path, "rb") as handle:
        prefix = handle.read(8)
        if len(prefix) != 8:
            raise SystemExit(f"{path}: shorter than its 8-byte header length")
        header_bytes = int.from_bytes(prefix, "little")
        header = json.loads(handle.read(header_bytes).decode("utf-8"))
    tensor = header.get("embeddings")
    if not isinstance(tensor, dict):
        raise SystemExit(f"{path}: no `embeddings` tensor")
    shape = tensor.get("shape")
    if tensor.get("dtype") != "F32" or not isinstance(shape, list) or len(shape) != 2:
        raise SystemExit(f"{path}: `embeddings` is not a two-dimensional F32 tensor")
    return int(shape[0]), int(shape[1])


def derive(tokenizer_path: Path, model_path: Path) -> dict:
    tokenizer_sha = sha256_file(tokenizer_path)
    if tokenizer_sha != PIN_TOKENIZER:
        raise SystemExit(f"tokenizer sha256 {tokenizer_sha} != pin {PIN_TOKENIZER}")
    model_sha = sha256_file(model_path)
    if model_sha != PIN_MODEL:
        raise SystemExit(f"model sha256 {model_sha} != pin {PIN_MODEL}")
    rows, dim = read_safetensors_shape(model_path)
    if dim != EMBEDDING_DIM:
        raise SystemExit(f"model embeds {dim} dimensions, not {EMBEDDING_DIM}")

    document = json.loads(tokenizer_path.read_text(encoding="utf-8"))
    vocab = document["model"]["vocab"]
    added = document["added_tokens"]

    ids = sorted(vocab.values())
    if ids != list(range(len(ids))):
        raise SystemExit("vocab IDs are not contiguous from 0")
    by_row = [""] * len(ids)
    for token, index in vocab.items():
        by_row[index] = token
    if by_row[0] != "[PAD]" or by_row[1] != "[UNK]":
        raise SystemExit("vocab rows 0/1 are not the [PAD]/[UNK] specials")

    specials = sorted((entry for entry in added if entry["special"]), key=lambda e: e["id"])
    if [entry["id"] for entry in specials] != [0, 1]:
        raise SystemExit("the special added tokens are not exactly [PAD]/[UNK] at 0/1")
    block = sorted((entry for entry in added if not entry["special"]), key=lambda e: e["id"])
    if [entry["id"] for entry in block] != list(range(len(ids), len(ids) + len(block))):
        raise SystemExit(f"the added-token block is not the contiguous ID run at {len(ids)}")
    if len(added) != ADDED_TOKENS or len(block) != ADDED_TOKENS - 2:
        raise SystemExit(f"added tokens are {len(added)}, not {ADDED_TOKENS}")
    for entry in added:
        if entry["single_word"] or entry["lstrip"] or entry["rstrip"] or entry["normalized"]:
            raise SystemExit(
                f"added token {entry['content']!r} needs raw unbounded longest-match "
                "flags (single_word=false, lstrip=false, rstrip=false, normalized=false)")
        if not entry["content"]:
            raise SystemExit("an added token is empty")
        # The two specials are also vocab rows 0/1; the block must be new text,
        # otherwise the raw match and the WordPiece match would disagree.
        if entry["special"]:
            if by_row[entry["id"]] != entry["content"]:
                raise SystemExit(f"special {entry['content']!r} is not vocab row {entry['id']}")
        elif entry["content"] in vocab:
            raise SystemExit(f"added token {entry['content']!r} is already a vocab row")
    if len({entry["content"] for entry in added}) != len(added):
        raise SystemExit("added tokens repeat")
    if rows != len(ids) + len(block):
        raise SystemExit(
            f"the tensor has {rows} rows but the vocab and added block need "
            f"{len(ids) + len(block)}")

    vocab_text = "".join(token + "\n" for token in by_row)
    added_rows = ["[PAD]", "[UNK]"] + [entry["content"] for entry in block]
    added_text = "".join(token + "\n" for token in added_rows)
    return {
        "vocab_text": vocab_text,
        "added_text": added_text,
        "vocab_rows": len(by_row),
        "added_rows": len(added_rows),
        "added_block": len(block),
        "rows": rows,
        "dim": dim,
        "tokenizer_sha256": tokenizer_sha,
        "model_sha256": model_sha,
        "max_added_code_points": max(len(token) for token in added_rows),
    }


def write_text_lf(path: Path, text: str) -> None:
    """LF-only UTF-8: the manifest hashes the bytes, so the platform's default
    newline translation must not leak into a hash-pinned artifact."""
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def write_tree(out: Path, derived: dict, model_path: Path) -> None:
    out.mkdir(parents=True, exist_ok=True)
    write_text_lf(out / "vocab.txt", derived["vocab_text"])
    write_text_lf(out / "added_tokens.txt", derived["added_text"])
    vocab_bytes = derived["vocab_text"].encode("utf-8")
    added_bytes = derived["added_text"].encode("utf-8")
    vocab_index = build_index(vocab_bytes)
    added_index = build_index(added_bytes)
    (out / "vocab.index").write_bytes(vocab_index)
    (out / "added.index").write_bytes(added_index)
    manifest = {
        "schema": SCHEMA_MANIFEST,
        "generator": "scripts/gen_blink_artifacts.py (derived from the pinned reference)",
        "source": {
            "model_repo": MODEL_REPO,
            "model_revision": PIN_REVISION,
            "model_sha256": derived["model_sha256"],
            "tokenizer_sha256": derived["tokenizer_sha256"],
            "fetch": "see native_tests/fixtures/multilingual/golden_metadata.json",
        },
        "layout": {
            "model.safetensors": f"float32 {derived['rows']}x{derived['dim']} "
                                 "(the pinned reference file, unmodified)",
            "vocab.txt": f"{derived['vocab_rows']} lines, WordPiece vocabulary, "
                          "ID = line index",
            "vocab.index": "compiled mmap-able index over vocab.txt (content-hash "
                           "bound, prebuilt hash table, offsets, lengths)",
            "added_tokens.index": "compiled mmap-able index over added_tokens.txt",
            "added_tokens.txt": f"{derived['added_rows']} lines: line 0 = [PAD] (ID 0), "
                                "line 1 = [UNK] (ID 1), line 2 + k = ID "
                                f"{derived['vocab_rows']} + k",
        },
        "pipeline": {
            "added_tokens": "raw text, leftmost-longest, non-overlapping, before normalisation",
            "normalizer": "clean_text + CJK spacing + lowercase, strip_accents=false, "
                          "no NFC/NFD",
            "pre_tokenizer": "whitespace split, punctuation isolated, then 100-character chunks",
            "wordpiece": "greedy longest match with ## continuations, [UNK] dropped",
            "piece_cap": 1024,
        },
        "counts": {
            "vocab_rows": derived["vocab_rows"],
            "added_rows": derived["added_rows"],
            "added_block": derived["added_block"],
            "rows": derived["rows"],
            "dim": derived["dim"],
            "max_added_code_points": derived["max_added_code_points"],
        },
        "derived_sha256": {
            "vocab.txt": sha256_text(derived["vocab_text"]),
            "added_tokens.txt": sha256_text(derived["added_text"]),
            "vocab.index": hashlib.sha256(vocab_index).hexdigest(),
            "added.index": hashlib.sha256(added_index).hexdigest(),
        },
    }
    (out / "blink_manifest.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8",
        newline="\n")
    print(f"wrote {out} ({derived['rows']} rows x {derived['dim']}, "
          f"vocab {derived['vocab_rows']}, added {derived['added_rows']})")
    for name, digest in manifest["derived_sha256"].items():
        print(f"  {name}: {digest}")
    print(f"  model.safetensors: {sha256_file(model_path)} (copy the pinned file "
          "into the tree)")


def verify_tree(out: Path, derived: dict) -> int:
    diffs = []
    for name, expected in (("vocab.txt", derived["vocab_text"]),
                           ("added_tokens.txt", derived["added_text"])):
        path = out / name
        if not path.is_file():
            diffs.append(f"missing {name}")
        elif path.read_text(encoding="utf-8") != expected:
            diffs.append(f"{name} differs from the pinned derivation")
    for name, text in (("vocab.index", derived["vocab_text"]),
                       ("added_tokens.index", derived["added_text"])):
        path = out / name
        expected = build_index(text.encode("utf-8"))
        if not path.is_file():
            diffs.append(f"missing {name}")
        elif path.read_bytes() != expected:
            diffs.append(f"{name} differs from the compiled derivation")
    model_path = out / "model.safetensors"
    if not model_path.is_file():
        diffs.append("missing model.safetensors")
    elif sha256_file(model_path) != derived["model_sha256"]:
        diffs.append("model.safetensors differs from the pinned model")
    print(f"verified {out}: {len(diffs)} diff(s)")
    for line in diffs:
        print(f"  D {line}")
    return 1 if diffs else 0


def build_indexes_only(out: Path) -> int:
    """Recompile the .index files from an existing derived tree. The text
    files are hash-checked against the pinned derivation first, so a tree
    that drifted can never receive a fresh index."""
    pins = {
        "vocab.txt": "327f3e0264c9922ce2bec56b250e5b5eaee5b66c4da878d984e203d39f570e40",
        "added_tokens.txt": "54edb1651568cbf8c0546545a9ad43012411cce5acbcb79d0788b2fb7aebaf5c",
    }
    diffs = []
    for name, pin in pins.items():
        path = out / name
        if not path.is_file():
            diffs.append(f"missing {name}")
            continue
        digest = sha256_file(path)
        if digest != pin:
            diffs.append(f"{name} sha256 {digest} != pin {pin}")
    if diffs:
        print(f"refusing to build indexes: {len(diffs)} diff(s)")
        for line in diffs:
            print(f"  D {line}")
        return 1
    for name in pins:
        text = (out / name).read_bytes()
        index = build_index(text)
        target = out / (Path(name).stem + ".index")
        target.write_bytes(index)
        print(f"  {target.name}: {hashlib.sha256(index).hexdigest()} "
              f"({len(index)} bytes)")
    manifest_path = out / "blink_manifest.json"
    if manifest_path.is_file():
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest["layout"]["vocab.index"] = (
            "compiled mmap-able index over vocab.txt (content-hash bound, "
            "prebuilt hash table, offsets, lengths)")
        manifest["layout"]["added_tokens.index"] = (
            "compiled mmap-able index over added_tokens.txt")
        manifest["derived_sha256"]["vocab.index"] = sha256_file(out / "vocab.index")
        manifest["derived_sha256"]["added_tokens.index"] = sha256_file(
            out / "added_tokens.index")
        manifest_path.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
                                 encoding="utf-8", newline="\n")
        print(f"  blink_manifest.json: {sha256_file(manifest_path)} (updated)")
    print(f"compiled indexes in {out}")
    return 0


def print_tables(tokenizer_path: Path) -> None:
    from tokenizers import Tokenizer  # pinned reference, dev-time only

    normalizer = Tokenizer.from_file(str(tokenizer_path)).normalizer
    drop, space, chinese, lowercase, expansions = [], [], [], [], []
    for code_point in range(0x110000):
        if 0xD800 <= code_point <= 0xDFFF:
            continue
        char = chr(code_point)
        out = normalizer.normalize_str(char)
        if out == "":
            drop.append(code_point)
        elif out == " ":
            space.append(code_point)
        elif out == " " + char + " ":
            chinese.append(code_point)
        elif out != char.lower():
            # Only the codes the encoder's own Unicode 14 lowercase table
            # lacks need an override; everything else is already carried.
            if len(out) != 1:
                expansions.append((code_point, out))
            else:
                lowercase.append((code_point, ord(out) - code_point))

    def ranges(code_points):
        merged = []
        for code_point in code_points:
            if merged and code_point == merged[-1][1] + 1:
                merged[-1][1] = code_point
            else:
                merged.append([code_point, code_point])
        return merged

    def emit_runs(pairs):
        runs = []
        index = 0
        while index < len(pairs):
            first, delta = pairs[index]
            last = first
            index += 1
            while (index < len(pairs) and pairs[index][0] == last + 1
                   and pairs[index][1] == delta):
                last = pairs[index][0]
                index += 1
            runs.append((first, last, delta))
        return runs

    print("// drop ranges (measured: normalizes to nothing)")
    for first, last in ranges(drop):
        print(f"        {{0x{first:04X}, 0x{last:04X}}},")
    print(f"// {len(ranges(drop))} ranges")
    print("// space ranges (measured: normalizes to U+0020)")
    for first, last in ranges(space):
        print(f"        {{0x{first:04X}, 0x{last:04X}}},")
    print(f"// {len(ranges(space))} ranges")
    print("// Chinese ranges (measured: wrapped in spaces)")
    for first, last in ranges(chinese):
        print(f"        {{0x{first:04X}, 0x{last:04X}}},")
    print(f"// {len(ranges(chinese))} ranges")
    print("// lowercase overrides the Unicode 14 table does not carry")
    runs = emit_runs(sorted(lowercase))
    for first, last, delta in runs:
        print(f"        {{0x{first:04X}, 0x{last:04X}, {delta}}},")
    print(f"// {len(runs)} runs, {len(lowercase)} code points")
    print("// lowercase expansions the Unicode 14 table does not carry")
    for code_point, out in expansions:
        parts = ", ".join(f"0x{ord(char):04X}" for char in out)
        print(f"        {{0x{code_point:04X}, {len(out)}, {{{parts}}}}},")
    print(f"// {len(expansions)} expansions")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--tokenizer", type=Path)
    parser.add_argument("--model", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--verify", action="store_true")
    parser.add_argument("--build-index", action="store_true")
    parser.add_argument("--print-tables", action="store_true")
    args = parser.parse_args()

    if args.print_tables:
        if args.tokenizer is None:
            raise SystemExit("--print-tables needs --tokenizer")
        print_tables(args.tokenizer)
        return 0
    if args.build_index:
        if args.out is None:
            raise SystemExit("--build-index needs --out")
        return build_indexes_only(args.out)
    if args.tokenizer is None:
        raise SystemExit("--tokenizer is required to derive or verify the artifacts")
    if args.model is None:
        raise SystemExit("--model is required to derive or verify the artifacts")
    derived = derive(args.tokenizer, args.model)
    if args.verify:
        if args.out is None:
            raise SystemExit("--verify needs --out")
        return verify_tree(args.out, derived)
    if args.out is None:
        raise SystemExit("deriving needs --out")
    write_tree(args.out, derived, args.model)
    return 0


if __name__ == "__main__":
    sys.exit(main())
