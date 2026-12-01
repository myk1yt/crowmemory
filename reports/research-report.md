# Research Report: Model2Vec Multilingual Suitability & SQLite FTS5 CJK Support

## Executive Summary
This report evaluates the multilingual capabilities of Model2Vec static embedding models (`potion-base-8M` vs `potion-multilingual-128M`) and compares SQLite FTS5 tokenizers (`unicode61` vs `trigram`) for CJK full-text search integration.

---

## 1. Model2Vec Static Embedding Models

### `minishlab/potion-base-8M`
* **Training Language:** English-only [Hugging Face Model Card](https://huggingface.co/minishlab/potion-base-8M).
* **Base Model / Tokenizer:** Distilled from `BAAI/bge-base-en-v1.5`. Inherits the English-focused vocabulary and tokenizer stack. Unsuitable for non-English multilingual memory stores.

### Multilingual Alternatives (`potion-multilingual-128M`)
* **Model Name:** `minishlab/potion-multilingual-128M` [Hugging Face Model Card](https://huggingface.co/minishlab/potion-multilingual-128M).
* **Base Model:** Distilled from `BAAI/bge-m3`.
* **Dimensions & Size:** 256 dimensions, ~128MB.
* **Language Coverage:** 101 languages trained via Tokenlearn on the C4 dataset.
* **Performance:** Extreme speed (static embedding lookup & pooling) with robust zero-shot cross-lingual retrieval.

---

## 2. SQLite FTS5 Tokenizers & CJK Support

According to official [SQLite FTS5 Documentation](https://www.sqlite.org/fts5.html):

* **`unicode61` (Default):** Splits text by whitespace and punctuation. **Fails on CJK** languages because CJK writing systems do not use spaces to delimit words.
* **`trigram` (Introduced in SQLite 3.34.0):** Breaks text into overlapping 3-character Unicode sequences.
  * **CJK Support:** Provides native substring and partial-word matching without whitespace delimitation.
  * **Limitations:** Queries with **fewer than 3 characters** return zero results. Index size expands significantly (typically 3x–4x compared to word-based indexes).

---

## Claims Register

| Claim # | Statement | Verdict | Primary Citations |
|---|---|---|---|
| 1 | `potion-base-8M` is English-only and distilled from `bge-base-en-v1.5`. | **CONFIRMED** | [Hugging Face Model Card](https://huggingface.co/minishlab/potion-base-8M) |
| 2 | `potion-multilingual-128M` covers 101 languages and is distilled from `bge-m3`. | **CONFIRMED** | [Hugging Face Model Card](https://huggingface.co/minishlab/potion-multilingual-128M) |
| 3 | SQLite FTS5 `trigram` tokenizer was introduced in version 3.34.0 and supports CJK substrings. | **CONFIRMED** | [SQLite FTS5 Docs](https://www.sqlite.org/fts5.html) |
