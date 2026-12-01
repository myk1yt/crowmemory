#!/usr/bin/env python3
"""Identity binding for the U5/U6 evaluation harness. Stdlib only.

Every scored run is bound to four identities before a single number is
trusted (fix-list-8 R8-05):

  * the delivered corpus bytes, via a digest over every file (path + bytes),
  * the frozen registry, via its file hash and the 30 panel split hashes,
  * the full `model@revision` identity, revision a 40-hex commit,
  * the declared split, metric and candidate-pool semantics.

A run that cannot be bound to all four is not scored. Nothing here downloads
or executes a model; this module only reads JSON and bytes.

Canonicalisation is the one `validate_u5.py` uses for registry split hashes,
so a hash computed here equals a registry value:

  sha256(json.dumps(obj, ensure_ascii=False, sort_keys=True,
                    separators=(",", ":")) + "\\n")
"""
import hashlib
import json
import os
import re

SCHEMA_RUN = "crow-u5-run/1"
SCHEMA_REPORT = "crow-u5-report/1"
SCHEMA_SELECTION = "crow-u5-selection/1"

# R9-02: sealed ids are mandatory. A run file carries no readable case,
# probe, metric or language identity, so an engine cannot recognise a case
# and abstain on it, and a reader cannot reconstruct the answer key from the
# file it is scoring. Legacy "raw" files are refused, not down-graded.
ID_SPACE_SEALED = "sealed"

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(
    os.path.abspath(__file__))))
DEFAULT_CORPUS_ROOT = os.path.join(
    REPO_ROOT, "native_tests", "fixtures", "universal")

N_PER_CELL = 200
NEG_PER_CASE = 15
POOL_SIZE = 1 + NEG_PER_CASE
FROZEN_N_LANGUAGES = 30
SPLITS = ("selection", "held_out")
METRICS = ("paraphrase", "cross")

# Frozen precision rule (IMPLEMENTATION_PLAN v3): violation rate <= 2.5% per
# metric panel, expressed as integers so the boundary is exact.
PRECISION_NUM, PRECISION_DEN = 25, 1000

# One abstention policy per model family, frozen before any run (R8-07).
# A run header must quote the family's policy exactly; a per-run threshold
# change is refused, so a family cannot tune abstention against the panel.
FROZEN_ABSTENTION = {
    "static-embedding": {"policy": "top1-cosine<0.5", "threshold": 0.5},
    "dense-embedding": {"policy": "top1-cosine<0.5", "threshold": 0.5},
    "cross-encoder": {"policy": "top1-logit<0.0", "threshold": 0.0},
}

_REV_RE = re.compile(r"^[0-9a-f]{40}$")
_HEX64 = re.compile(r"^[0-9a-f]{64}$")


class IntegrityError(Exception):
    """A run, registry or corpus failed a binding check."""


def canonical_json_bytes(obj):
    return (json.dumps(obj, ensure_ascii=False, sort_keys=True,
                       separators=(",", ":")) + "\n").encode("utf-8")


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha256_file(path):
    with open(path, "rb") as fh:
        return hashlib.sha256(fh.read()).hexdigest()


def load_json(path):
    try:
        with open(path, "r", encoding="utf-8") as fh:
            return json.load(fh)
    except FileNotFoundError:
        raise IntegrityError("required file missing: %s" % path)
    except ValueError as exc:
        raise IntegrityError("invalid JSON in %s: %s" % (path, exc))


# ---------------------------------------------------------------- identities

def check_revision(rev, where="revision"):
    """A revision must be a full 40-hex commit. Branch/tag names are refused."""
    if not isinstance(rev, str) or not _REV_RE.match(rev):
        raise IntegrityError(
            "%s must be a full 40-hex commit, got %r; a branch name cannot "
            "identify the weights that produced a number" % (where, rev))
    return rev


def model_identity(model, revision):
    """Full identity string, e.g. `BAAI/bge-m3@5617a9f6...`."""
    if not isinstance(model, str) or not model.strip():
        raise IntegrityError("model must be a nonempty repo id")
    return "%s@%s" % (model.strip(), check_revision(revision))


def corpus_dir(corpus_root):
    return os.path.join(corpus_root, "corpus")


def load_registry(corpus_root):
    path = os.path.join(corpus_root, "corpus_registry.json")
    if not os.path.exists(path):
        raise IntegrityError("registry missing: %s" % path)
    return load_json(path)


def registry_sha(corpus_root):
    return sha256_file(os.path.join(corpus_root, "corpus_registry.json"))


def frozen_languages(registry):
    """The exact delivered language list, sorted. Any subset is an error."""
    langs = sorted(entry["iso_code"] for entry in registry["languages"])
    if len(langs) != FROZEN_N_LANGUAGES:
        raise IntegrityError(
            "registry declares %d languages; the frozen panel is exactly %d"
            % (len(langs), FROZEN_N_LANGUAGES))
    if len(set(langs)) != len(langs):
        raise IntegrityError("registry declares duplicate iso codes")
    return langs


# ------------------------------------------------------------------- corpus

def corpus_content_digest(corpus_root):
    """Digest over every delivered corpus file (relative path + bytes)."""
    base = corpus_dir(corpus_root)
    if not os.path.isdir(base):
        raise IntegrityError("corpus directory missing: %s" % base)
    items = []
    for root, dirs, files in os.walk(base):
        dirs.sort()
        for name in sorted(files):
            path = os.path.join(root, name)
            rel = os.path.relpath(path, base).replace(os.sep, "/")
            items.append([rel, sha256_file(path)])
    if not items:
        raise IntegrityError("corpus directory is empty: %s" % base)
    items.sort()
    return sha256_bytes(canonical_json_bytes(items))


def compute_split_hash(cases_by_metric):
    return sha256_bytes(canonical_json_bytes(cases_by_metric))


def verify_split_hashes(corpus_root, registry, iso):
    """Recompute both split hashes from disk, compare with the registry."""
    entry = next((l for l in registry["languages"]
                  if l["iso_code"] == iso), None)
    if entry is None:
        raise IntegrityError("%s has no registry entry" % iso)
    out = {}
    for split in SPLITS:
        payload = {m: load_json(os.path.join(
            corpus_dir(corpus_root), iso, "%s.%s.json" % (split, m)))
            for m in METRICS}
        got = compute_split_hash(payload)
        want = entry["split_hashes"][split]
        if got != want:
            raise IntegrityError(
                "%s %s split hash mismatch: disk=%s registry=%s"
                % (iso, split, got, want))
        out[split] = got
    if out["selection"] == out["held_out"]:
        raise IntegrityError("%s selection and held_out hashes are identical"
                             % iso)
    return out


def panel_split_digest(registry, split, langs):
    """One value binding every panel language's split hash (R8-05)."""
    mapping = {}
    for iso in langs:
        entry = next((l for l in registry["languages"]
                      if l["iso_code"] == iso), None)
        if entry is None:
            raise IntegrityError("%s has no registry entry" % iso)
        mapping[iso] = entry["split_hashes"][split]
    return sha256_bytes(canonical_json_bytes(mapping))


def load_cell(corpus_root, iso, split, metric):
    return load_json(os.path.join(
        corpus_dir(corpus_root), iso, "%s.%s.json" % (split, metric)))


def load_texts(corpus_root, iso):
    return load_json(os.path.join(corpus_dir(corpus_root), iso, "texts.json"))


def load_unrelated(corpus_root, iso):
    return load_json(os.path.join(
        corpus_dir(corpus_root), iso, "unrelated.json"))


def case_pool(case):
    """Scoring candidate pool of a metric case: positive first, then negatives."""
    return [case["pos"]] + list(case["neg"])


# ------------------------------------------------------------ sealed ids

def sealed_salt(corpus_digest, split):
    return sha256_bytes(("%s|%s|u5-sealed-v1" % (corpus_digest, split))
                        .encode("utf-8"))


def _sealed(kind, lang, real_id, salt):
    """Opaque id for one delivered id.

    The language is part of the hash input: text ids are only unique within a
    language in the general case, so omitting it would let the same text id in
    two languages produce one sealed id and silently cross-map a case.
    """
    return "x" + hashlib.sha256(
        ("%s|%s|%s|%s" % (salt, lang, kind, real_id)).encode("utf-8")
    ).hexdigest()[:20]


def sealed_language_map(corpus_root, split, iso, salt):
    """{sealed id -> real id} for one language.

    Case ids, probe ids and every text id in the language share one opaque
    space, so a run file cannot be told apart as "case" or "probe", nor
    "paraphrase" from "cross", nor one language from another (R8-07). The
    salt derives from the corpus digest, so an auditor can rebuild the map
    but an engine holding only sealed ids learns nothing from them.
    """
    out = {}
    for metric in METRICS:
        for case in load_cell(corpus_root, iso, split, metric):
            out[_sealed("case", iso, case["id"], salt)] = case["id"]
            for tid in case_pool(case):
                out[_sealed("text", iso, tid, salt)] = tid
    for probe in load_unrelated(corpus_root, iso):
        out[_sealed("case", iso, probe["id"], salt)] = probe["id"]
        for tid in probe["pool"]:
            out[_sealed("text", iso, tid, salt)] = tid
        out[_sealed("text", iso, probe["q"], salt)] = probe["q"]
    if len(set(out.values())) != len(out):
        raise IntegrityError("%s sealed id collision" % iso)
    return out


def sealed_emitter(corpus_root, split, iso, corpus_digest):
    """Return a callable mapping a delivered id to its sealed id.

    Adapters must write sealed ids into run files (R9-02). The mapping is
    per language because a text id is only unique within one language.
    An unknown id is a hard error: silently emitting it raw would leak the
    answer key into the artifact being scored.
    """
    salt = sealed_salt(corpus_digest, split)
    forward = {real: sealed for sealed, real in
               sealed_language_map(corpus_root, split, iso, salt).items()}

    def emit(real_id):
        try:
            return forward[real_id]
        except KeyError:
            raise IntegrityError(
                "%s: id %r has no sealed form (not referenced by the %s split); "
                "refusing to write a raw id into a sealed run file"
                % (iso, real_id, split))

    return emit


# --------------------------------------------------------------- run files

def load_run(path):
    """Read a run file. Returns (header_or_None, {case_id: ranked}).

    Enforced here because every consumer trusts this function:
      * at most one header, first line only,
      * no duplicate case ids (a duplicate is a stitched or resumed file),
      * `ranked` is a list of strings.
    """
    header = None
    entries = {}
    with open(path, "r", encoding="utf-8") as fh:
        for lineno, line in enumerate(fh, 1):
            line = line.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except ValueError as exc:
                raise IntegrityError("%s:%d not JSON: %s"
                                     % (path, lineno, exc))
            if not isinstance(obj, dict):
                raise IntegrityError("%s:%d not a JSON object"
                                     % (path, lineno))
            if "__header__" in obj:
                if header is not None:
                    raise IntegrityError("%s:%d second header line"
                                         % (path, lineno))
                if entries:
                    raise IntegrityError("%s:%d header after data"
                                         % (path, lineno))
                header = obj["__header__"]
                continue
            cid = obj.get("case_id")
            if not isinstance(cid, str) or not cid:
                raise IntegrityError("%s:%d missing case_id" % (path, lineno))
            if cid in entries:
                raise IntegrityError("%s:%d duplicate case_id %s"
                                     % (path, lineno, cid))
            ranked = obj.get("ranked", [])
            if not isinstance(ranked, list) or \
                    any(not isinstance(t, str) for t in ranked):
                raise IntegrityError("%s:%d ranked must be a list of strings"
                                     % (path, lineno))
            entries[cid] = ranked
    return header, entries


def validate_header(header, corpus_root=None, split=None, metric=None,
                    require=True, registry=None, selection_digest=None):
    """Check a run header's shape and its frozen-policy bindings.

    Returns a normalised dict. Raises IntegrityError on anything that would
    let a number be attributed to the wrong artifact.
    """
    if header is None:
        if require:
            raise IntegrityError(
                "run file has no __header__: it cannot be bound to a registry "
                "split hash, corpus digest or model revision")
        return None
    if not isinstance(header, dict):
        raise IntegrityError("run header is not an object")
    if header.get("schema") != SCHEMA_RUN:
        raise IntegrityError("run header schema %r != %r"
                             % (header.get("schema"), SCHEMA_RUN))
    hsplit = header.get("split")
    if hsplit not in SPLITS:
        raise IntegrityError("run header split %r not in %s"
                             % (hsplit, list(SPLITS)))
    hmetric = header.get("metric")
    if hmetric not in METRICS:
        raise IntegrityError("run header metric %r not in %s"
                             % (hmetric, list(METRICS)))
    if split is not None and hsplit != split:
        raise IntegrityError(
            "run declares split %r but this panel is %r" % (hsplit, split))
    if metric is not None and hmetric != metric:
        raise IntegrityError(
            "run declares metric %r but this panel is %r" % (hmetric, metric))
    ident = model_identity(header.get("model"), header.get("revision"))
    for field in ("corpus_digest", "panel_split_digest"):
        if not isinstance(header.get(field), str) or \
                not _HEX64.match(header[field]):
            raise IntegrityError("run header %s missing or malformed" % field)
    if header.get("registry_sha") is not None and \
            not _HEX64.match(str(header["registry_sha"])):
        raise IntegrityError("run header registry_sha malformed")
    # R10-04: a run that claims a model identity must also carry the digest of
    # the verified loaded bytes, otherwise "model@revision" is a label the
    # loader never proved.
    adig = header.get("artifact_digest")
    if not isinstance(adig, str) or not _HEX64.match(adig):
        raise IntegrityError(
            "run header has no artifact_digest; a scored run must carry the "
            "digest of the bytes verified by integrity.verify_loaded_artifact "
            "(R10-04)")
    if header.get("candidate_pool") != "case_pool_ids":
        raise IntegrityError(
            "run header candidate_pool %r != 'case_pool_ids'; the scoring pool "
            "is exactly pos+neg for every engine" % (header.get("candidate_pool"),))
    id_space = header.get("id_space")
    if id_space is None:
        raise IntegrityError(
            "LEGACY_UNSEALED: run header declares no id_space; every scored "
            "run must declare id_space 'sealed' (R9-02)")
    if id_space == "raw":
        raise IntegrityError(
            "LEGACY_UNSEALED: run header declares id_space 'raw'; unsealed run "
            "files are no longer scoreable, regenerate it with sealed ids "
            "(R9-02)")
    if id_space != ID_SPACE_SEALED:
        raise IntegrityError(
            "run header id_space %r is not %r; sealed ids are mandatory for "
            "every scored run (R9-02)" % (id_space, ID_SPACE_SEALED))
    ab = header.get("abstention")
    if not isinstance(ab, dict) or "family" not in ab or "policy" not in ab:
        raise IntegrityError(
            "run header carries no abstention policy; one frozen policy per "
            "model family must be declared before the run")
    family = ab["family"]
    if family not in FROZEN_ABSTENTION:
        raise IntegrityError(
            "abstention family %r is not a frozen family %s"
            % (family, sorted(FROZEN_ABSTENTION)))
    frozen = FROZEN_ABSTENTION[family]
    if ab["policy"] != frozen["policy"]:
        raise IntegrityError(
            "abstention policy %r != frozen policy %r for family %r"
            % (ab["policy"], frozen["policy"], family))
    if "threshold" in ab and ab["threshold"] != frozen["threshold"]:
        raise IntegrityError(
            "abstention threshold %r != frozen %r for family %r"
            % (ab["threshold"], frozen["threshold"], family))
    out = {
        "engine": header.get("engine") or ident,
        "model": header["model"],
        "revision": header["revision"],
        "model_identity": ident,
        "artifact_digest": header.get("artifact_digest"),
        "split": hsplit,
        "metric": hmetric,
        "corpus_digest": header["corpus_digest"],
        "registry_sha": header.get("registry_sha"),
        "panel_split_digest": header["panel_split_digest"],
        "candidate_pool": header["candidate_pool"],
        "id_space": header["id_space"],
        "abstention": {"policy": frozen["policy"], "family": family,
                       "threshold": frozen["threshold"]},
        "first_stage": header.get("first_stage"),
        "coverage_at_32": header.get("coverage_at_32"),
        "created": header.get("created"),
    }
    if hsplit == "held_out":
        # R10-10: presence was never enough. A held-out run must quote the
        # digest of a real selection decision record, and the caller must
        # supply that record so the value can be compared rather than trusted.
        quoted = header.get("selection_report_sha")
        if quoted is None:
            raise IntegrityError(
                "a held_out run must quote the selection report hash it "
                "follows; held-out data is read once, after selection")
        if selection_digest is None:
            raise IntegrityError(
                "held_out run quotes selection_report_sha %r but no selection "
                "record was supplied; pass --selection-record so the claim is "
                "checked instead of asserted (R10-10)" % (quoted,))
        if quoted != selection_digest:
            raise IntegrityError(
                "held_out run quotes selection_report_sha %r but the supplied "
                "selection record digests to %r; this run does not follow that "
                "decision (R10-10)" % (quoted, selection_digest))
    if registry is not None and corpus_root is not None:
        if header["corpus_digest"] != corpus_content_digest(corpus_root):
            raise IntegrityError(
                "run was produced against corpus digest %s, the delivered "
                "corpus is %s" % (header["corpus_digest"],
                                  corpus_content_digest(corpus_root)))
        langs = frozen_languages(registry)
        want = panel_split_digest(registry, hsplit, langs)
        if header["panel_split_digest"] != want:
            raise IntegrityError(
                "run panel_split_digest does not match the frozen %s split "
                "hashes of the 30-language panel" % hsplit)
        if header["registry_sha"] != registry_sha(corpus_root):
            raise IntegrityError(
                "run was produced against registry %s, the delivered registry "
                "is %s" % (header["registry_sha"], registry_sha(corpus_root)))
    return out


def run_header(**fields):
    """Build a run header. Always sealed: there is no unsealed emitter (R9-02)."""
    header = {"schema": SCHEMA_RUN, "candidate_pool": "case_pool_ids",
              "id_space": ID_SPACE_SEALED}
    header.update(fields)
    if header.get("id_space") != ID_SPACE_SEALED:
        raise IntegrityError(
            "run headers are sealed-only (R9-02); refusing to build an "
            "id_space %r header" % (header.get("id_space"),))
    ab = header.get("abstention")
    if isinstance(ab, dict) and ab.get("family") in FROZEN_ABSTENTION and \
            "threshold" not in ab:
        header["abstention"] = dict(ab, threshold=FROZEN_ABSTENTION[
            ab["family"]]["threshold"])
    return {"__header__": header}


def as_run_line(obj):
    return json.dumps(obj, ensure_ascii=False, separators=(",", ":"))


def cache_key(model_identity, corpus_digest, panel_split_digest, iso):
    """Cache identity for a per-language vector/index cache.

    Length or mtime is not identity: a cache written under another model
    revision, corpus digest or split hash must miss, not silently hit
    (R8-14: "validate caches by ids+revision+digest not length only").

    R10-04 adds the verified artifact digest: two different weight sets that
    both claim the same `model@revision` must not share a cache, so the cache
    is keyed by the bytes that were actually loaded, not by the label.
    """
    return sha256_bytes(("%s|%s|%s|%s"
                         % (model_identity, corpus_digest,
                            panel_split_digest, iso)).encode("utf-8"))[:24]


def cache_key_verified(model_identity, artifact_digest, corpus_digest,
                       panel_split_digest, iso):
    """Cache identity that includes the digest of the verified loaded bytes.

    `artifact_digest` must come from `verify_loaded_artifact`; a caller that
    has not verified the bytes has no digest and therefore no cache entry
    (R10-04: the cache must not preserve vectors under a claimed identity the
    loader never proved).
    """
    # A 64-hex digest, not a 40-hex commit: run it through the same shape
    # check the run header uses, not check_revision.
    if not isinstance(artifact_digest, str) or \
            not _HEX64.match(artifact_digest):
        raise IntegrityError(
            "cache_key_verified needs a 64-hex artifact digest, got %r; a "
            "cache key without the verified bytes cannot separate two "
            "artifacts that claim one revision (R10-04)" % (artifact_digest,))
    return sha256_bytes(("%s|%s|%s|%s|%s"
                         % (model_identity, artifact_digest, corpus_digest,
                            panel_split_digest, iso)).encode("utf-8"))[:24]


# --------------------------------------------------------- loaded artifacts

def resolution_record(records, model, revision):
    """Find the resolution record for `model@revision` (resolve_models output)."""
    ident = model_identity(model, revision)
    for rec in records:
        if rec.get("full_identity") == ident and not rec.get("error"):
            return rec
    return None


def artifact_digest(rec):
    """One digest over a resolution record's per-file digests.

    This is the value a run header and a cache key can carry: it is derived
    from the manifest of bytes the resolution step pinned, so two runs that
    claim the same model@revision but loaded different bytes cannot share it.
    """
    files = rec.get("files") or []
    if not files:
        raise IntegrityError(
            "%s has no file digests; the artifact cannot be verified"
            % rec.get("full_identity"))
    missing = [f["path"] for f in files if not f.get("sha256")]
    if missing:
        raise IntegrityError(
            "%s: %d file(s) have no published digest (e.g. %s); an unhashed "
            "file cannot prove which bytes produced a number"
            % (rec.get("full_identity"), len(missing), missing[:3]))
    entries = sorted([f["path"], f["sha256"]] for f in files)
    return sha256_bytes(canonical_json_bytes(
        {"identity": rec["full_identity"], "files": entries}))


def snapshot_dir(model, revision):
    """Hugging Face hub snapshot directory for `model` at `revision`.

    Mirrors the hub cache layout: models--org--name/snapshots/<commit>. A
    caller with an explicit snapshot root passes it instead of relying on the
    environment.
    """
    org, _, name = model.partition("/")
    if not name:
        raise IntegrityError("%r is not an org/model id" % (model,))
    return os.path.join("models--%s--%s" % (org, name), "snapshots", revision)


def verify_loaded_artifact(model, revision, resolution_path,
                           snapshot_root=None, require_missing_files=True):
    """Prove the bytes at `model@revision` are the bytes the record names.

    `resolution_path` is `resolve_models.py` output: `full_identity` plus a
    per-file LFS sha256. A missing record, a record with an unhashed file, a
    file absent from the snapshot, or a digest mismatch is fatal (R10-04).

    Returns `{"model_identity", "artifact_digest", "n_files", "verified"}`
    where `artifact_digest` is what the run header and the cache key carry.

    This does not load or execute a model. `snapshot_root` is the hub cache
    root; when omitted it is taken from `HF_HOME`/`TRANSFORMERS_CACHE` so the
    check inspects the same bytes the loader would.
    """
    ident = model_identity(model, revision)
    rec = resolution_record(load_json(resolution_path), model, revision)
    if rec is None:
        raise IntegrityError(
            "no resolution record for %s in %s: cannot prove which bytes "
            "produced this run" % (ident, resolution_path))
    if rec.get("revision") != revision:
        raise IntegrityError(
            "resolution record for %s names revision %r, run claims %r"
            % (ident, rec.get("revision"), revision))
    digest = artifact_digest(rec)
    root = snapshot_root or os.environ.get("HF_HOME") or os.environ.get(
        "TRANSFORMERS_CACHE")
    if not root:
        raise IntegrityError(
            "no snapshot root: set HF_HOME or pass --snapshot-root so the "
            "loaded bytes can be checked against %s" % ident)
    local = os.path.join(root, "hub", snapshot_dir(model, revision)) \
        if os.path.isdir(os.path.join(root, "hub")) \
        else os.path.join(root, snapshot_dir(model, revision))
    for entry in rec["files"]:
        blob = os.path.join(local, entry["path"].replace("/", os.sep))
        if not os.path.exists(blob):
            if require_missing_files:
                raise IntegrityError(
                    "%s: %s is not present in the snapshot %s"
                    % (ident, entry["path"], local))
            continue
        got = sha256_file(blob)
        if got != entry["sha256"]:
            raise IntegrityError(
                "%s: %s digest %s does not match the resolution record %s"
                % (ident, entry["path"], got, entry["sha256"]))
    return {"model_identity": ident, "artifact_digest": digest,
            "n_files": len(rec["files"]), "verified": True,
            "snapshot": local}


def precision_passes(violations, n):
    """Frozen precision rule: violation rate <= 2.5%, exact at the boundary."""
    if n <= 0:
        raise ValueError("precision_passes requires n>0")
    return violations * PRECISION_DEN <= PRECISION_NUM * n


# Frozen reranker admission floors (plan v3 "U6"): coverage@32 >= 0.95 for
# paraphrase and >= 0.90 for cross, per language, on the selection split.
COVERAGE_GATE = {"paraphrase": 0.95, "cross": 0.90}


def coverage_passes(worst_coverage, metric):
    """Admission for ONE measured metric (R10-07).

    The metric is required, not defaulted: a caller cannot gate both floors
    from a run that measured one of them.

    The comparison is exact up to float representation. Rounding to
    thousandths was wrong: 0.9499 would round to 0.950 and pass a 0.95 floor,
    i.e. the boundary would be decided by rounding rather than by the measured
    value. `1e-12` only absorbs the binary error in a ratio like 19/20.
    """
    if metric not in COVERAGE_GATE:
        raise IntegrityError("coverage_passes needs a metric in %s"
                             % sorted(COVERAGE_GATE))
    if worst_coverage is None:
        raise IntegrityError(
            "coverage for %r was not measured; a run that skips a metric may "
            "not emit an admission verdict (R10-07)" % metric)
    return float(worst_coverage) + 1e-12 >= COVERAGE_GATE[metric]