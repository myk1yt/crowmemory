# Vendored encoder models

`models/` holds the pinned static-embedding artifacts the native encoder
memory-maps. Two tiers exist:

- `models/potion-base-8M/` (below) is committed to the repository: 30 MB,
  English-only, the long-standing fallback tier.
- `models/blink-multilingual-64M/` is the multilingual tier produced by the T4
  unit. Its 256 MB F32 matrix is **deliberately not a Git blob**: the directory
  is a hash-pinned, ignored model cache (`.gitignore` + `-text` in
  `.gitattributes`). Acquire it once with the fetch+verify recipe below;
  configure, build, test and install never download anything.

`crow install` copies each present tier into `<CROW_HOME>/models/<tier>/`,
verifies every pinned SHA-256, and records the result in
`<CROW_HOME>/models/manifest.json`. Neither configure, build, test, nor install
ever downloads a model.

## blink-multilingual-64M (multilingual tier, ignored cache)

Pinned reference: `https://huggingface.co/minishlab/blink-multilingual-64M` at
revision `a7198ef875b9a756b8b641ab064542f7408e50f3`, MIT.
`models/blink-multilingual-64M/blink_manifest.json` is the provenance record:
source pins, derived-file hashes, counts and the tokenization pipeline.

| File | Size (bytes) | SHA-256 | Role |
|---|---:|---|---|
| `blink-multilingual-64M/model.safetensors` | 256,000,088 | `e5709f744dde2ccdff6799e608308765cb55f7ca9287f33f38bfe2d4a965b3d0` | the pinned reference file, unmodified; F32 `[250000, 256]` |
| `blink-multilingual-64M/vocab.txt` | 1,958,753 | `327f3e0264c9922ce2bec56b250e5b5eaee5b66c4da878d984e203d39f570e40` | 220,000 WordPiece lines, ID = line index |
| `blink-multilingual-64M/vocab.index` | 3,857,196 | `fd0d77204a61e230f2fc76c6e91ccafebb4ca979735f1b8a3d6e78d89d830596` | compiled mmap-able index over `vocab.txt` (content-hash bound, prebuilt hash table) |
| `blink-multilingual-64M/added_tokens.txt` | 258,996 | `54edb1651568cbf8c0546545a9ad43012411cce5acbcb79d0788b2fb7aebaf5c` | 30,002 lines: line 0 = `[PAD]` (ID 0), line 1 = `[UNK]` (ID 1), line 2+k = ID 220000+k |
| `blink-multilingual-64M/added_tokens.index` | 502,204 | `bd61f4852358598b79689346dbc755f50857333839436a29790ae06eb14c4a01` | compiled mmap-able index over `added_tokens.txt` |
| `blink-multilingual-64M/config.json` | 87 | `c2b251ff9512d3ab9245089d3cef7e02b676b4116ff65cecf91a998a64a905ed` | the pinned model2vec config, provenance only |
| `blink-multilingual-64M/blink_manifest.json` | 2,550 | `19d90a6a5bbaee94aa1770bcdaf176f0306bf41ff082cba9c2c2be57663be937` | pins, derived hashes, counts, pipeline recipe |

### One-time acquisition (development only, never part of a build)

```bash
REV=a7198ef875b9a756b8b641ab064542f7408e50f3
mkdir -p models/blink-multilingual-64M
curl -L -o models/blink-multilingual-64M/model.safetensors \
  "https://huggingface.co/minishlab/blink-multilingual-64M/resolve/$REV/model.safetensors"
# model.safetensors must hash to e5709f74...3d0 before anything else runs:
sha256sum models/blink-multilingual-64M/model.safetensors
# Derive vocab.txt, added_tokens.txt, config.json, the two compiled indexes and
# blink_manifest.json from the pinned reference (writes LF-only, exits non-zero
# on a source hash drift):
python scripts/gen_blink_artifacts.py \
  --tokenizer <hash-pinned tokenizer.json> --model <hash-pinned model.safetensors> \
  --out models/blink-multilingual-64M --verify
```

Exact tokenizer fetch URLs and pins live in
`native_tests/fixtures/multilingual/golden_metadata.json`. The runtime never
opens `tokenizer.json`; only the derived files above ship.

`CMakeLists.txt` re-hashes all seven files at configure time (point
`-DCROW_BLINK_MODEL_DIR=<dir>` at another cache location if needed). A present
file whose size or hash disagrees is a **fatal** configure error; a missing
file is a warning, because the encoder ladder then serves potion or the
deterministic hash projection instead of silently using a wrong matrix.
`crow install` applies the same pins at install time: a digest-mismatched
source installs nothing and never overwrites a good installed copy.

## potion-base-8M (fallback tier, committed)

`models/potion-base-8M/` holds the pinned Model2Vec static-embedding artifact
that the native encoder memory-maps. It is committed to the repository, read
only, and copied to `<CROW_HOME>/models/potion-base-8M/` by `crow install`.

## Inventory

| File | Size (bytes) | SHA-256 | Role |
|---|---:|---|---|
| `potion-base-8M/model.safetensors` | 30,236,760 | `f65d0f325faadc1e121c319e2faa41170d3fa07d8c89abd48ca5358d9a223de2` | `embeddings` tensor, F32 `[29528, 256]`, data offsets `[0, 30236672]` |
| `potion-base-8M/vocab.txt` | 219,690 | `1394523a67ddd404a825428018c0582a6998bcfa044ecbcbf1f4d71adb94c61c` | 29,528 WordPiece tokens, one per line, trailing newline |
| `potion-base-8M/config.json` | 202 | `2a6ac0e9aaa356a68a5688070db78fc3a464fefe85d2f06a1905ce3718687553` | `hidden_dim: 256`, `normalize: true`, `apply_zipf: true`, `apply_pca: 256` |
| `potion-base-8M/LICENSE-MIT.txt` | - | - | MIT text plus upstream attribution and citation |

Source: `https://huggingface.co/minishlab/potion-base-8M` at revision
`bf8b056651a2c21b8d2565580b8569da283cab23`. License: MIT (declared in the model
card metadata; the upstream repository ships no LICENSE file, so the MIT text is
reproduced here with attribution).

## One-time acquisition (development only, never part of a build)

```bash
REV=bf8b056651a2c21b8d2565580b8569da283cab23
for f in model.safetensors vocab.txt config.json; do
  curl -L -o "models/potion-base-8M/$f" "https://huggingface.co/minishlab/potion-base-8M/resolve/$REV/$f"
done
sha256sum models/potion-base-8M/model.safetensors models/potion-base-8M/vocab.txt models/potion-base-8M/config.json
```

`CMakeLists.txt` re-hashes all three files at configure time. A mismatch is a
fatal configure error; a missing file is a warning, because the binary then
starts on the deterministic hash-projection fallback encoder instead of the
model.

## Format facts the loader depends on

- `model.safetensors` starts with a little-endian `u64` header length `N`, then
  `N` bytes of JSON, then the raw tensor bytes. Here `N = 80`.
- The header maps `embeddings` to `{"dtype":"F32","shape":[29528,256],"data_offsets":[0,30236672]}`.
  `29528 * 256 * 4 = 30,236,672`, and `8 + 80 + 30,236,672 = 30,236,760`, which
  is exactly the file size. The loader must still check all of these bounds
  itself instead of trusting the header.
- `vocab.txt` has exactly 29,528 non-empty lines, matching the tensor row count.
- Embeddings are already Zipf/SIF-weighted and PCA-reduced to 256 dimensions by
  the upstream release; the native encoder only tokenizes, mean-pools and
  L2-normalizes (`+1e-32` guard). It never re-weights rows.
- No `.cmvec` conversion is performed or accepted. The safetensors artifact is
  the first-class format, so a regenerated `.cmvec` file can never silently
  disagree with `vocab.txt`.

## Install-time copy

`crow install` copies the three artifact files plus `LICENSE-MIT.txt` into
`<CROW_HOME>/models/potion-base-8M/`, verifies each SHA-256 against the table
above, and records the result in `<CROW_HOME>/models/manifest.json`. If a copy is
corrupt, installation fails closed to the hash-projection encoder: the existing
file is left in place and never deleted, because a partially written model must
not be mistaken for a valid one.
