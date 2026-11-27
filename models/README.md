# Vendored encoder model: potion-base-8M

`models/potion-base-8M/` holds the pinned Model2Vec static-embedding artifact
that the native encoder memory-maps. It is committed to the repository, read
only, and copied to `<CROW_HOME>/models/potion-base-8M/` by `crow install`.
Neither configure, build, test, nor install ever downloads it.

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
