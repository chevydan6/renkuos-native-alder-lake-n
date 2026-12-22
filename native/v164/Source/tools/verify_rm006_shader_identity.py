#!/usr/bin/env python3
"""Join ANV's candidate shader-upload index to owner-copied shader hashes.

This checks that two supplied evidence records agree on one exact shader
range. It does not prove how either record was collected or that the program
executed; that still requires candidate runtime and physical evidence.
"""

import argparse
import hashlib
import json
import os
import re
import sys
import tempfile
from pathlib import Path


ANV_SCHEMA = "renkuos.anv_shader_capture.v1"
OWNER_SCHEMA = "renkuos.owner_shader_copy.v1"
JOIN_SCHEMA = "renkuos.shader_identity_join.v1"
ANV_EVIDENCE = "anv_post_relocation_shader_heap_upload_input"
OWNER_EVIDENCE = "owner_copied_shader_image_span"
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
GPU_VA = re.compile(r"0x[0-9a-f]{16}\Z")
SAFE_LABEL = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z")
IDENTITY_FIELDS = (
    "candidate_id",
    "run_id",
    "workload",
    "frame_label",
    "owner_runtime_sha256",
    "anv_runtime_sha256",
    "runtime_manifest_sha256",
    "application_log_sha256",
)
STAGE_ALIASES = {
    "vs": "vs",
    "vertex": "vs",
    "vertex_shader": "vs",
    "fs": "fs",
    "fragment": "fs",
    "fragment_shader": "fs",
    "tcs": "tcs",
    "tes": "tes",
    "gs": "gs",
    "cs": "cs",
    "task": "task",
    "mesh": "mesh",
}


def _fail(message):
    raise ValueError(message)


def _read_json(path, label):
    try:
        with open(path, "r", encoding="utf-8") as stream:
            value = json.load(stream)
    except (OSError, json.JSONDecodeError) as error:
        _fail(f"cannot read {label}: {error}")
    if not isinstance(value, dict):
        _fail(f"{label} must be a JSON object")
    return value


def _safe_label(record, key, label):
    value = record.get(key)
    if not isinstance(value, str) or not SAFE_LABEL.fullmatch(value):
        _fail(f"{label}.{key} is missing or invalid")
    return value


def _sha(record, key, label):
    value = record.get(key)
    if not isinstance(value, str) or not SHA256.fullmatch(value):
        _fail(f"{label}.{key} must be a lowercase SHA-256 digest")
    return value


def _identity(record, label):
    result = {}
    for key in IDENTITY_FIELDS:
        if key in ("candidate_id", "run_id", "workload", "frame_label"):
            result[key] = _safe_label(record, key, label)
        else:
            result[key] = _sha(record, key, label)
    return result


def _stage(value, label):
    if not isinstance(value, str):
        _fail(f"{label} stage must be a string")
    normalized = STAGE_ALIASES.get(value.lower())
    if normalized is None:
        _fail(f"{label} stage is unsupported: {value!r}")
    return normalized


def _gpu_va(value, label):
    if not isinstance(value, str) or not GPU_VA.fullmatch(value):
        _fail(f"{label} GPU VA must be a lowercase 64-bit hex string")
    return value


def _positive_size(value, label):
    if isinstance(value, bool) or not isinstance(value, int) or value <= 0:
        _fail(f"{label} byte size must be a positive integer")
    return value


def _validate_archives(record):
    archives = record.get("archives")
    if not isinstance(archives, list) or not archives:
        _fail("ANV record must contain nonempty archives")
    names = set()
    for index, archive in enumerate(archives):
        label = f"anv.archives[{index}]"
        if not isinstance(archive, dict):
            _fail(f"{label} must be an object")
        name = archive.get("name")
        if not isinstance(name, str) or not name or name in names:
            _fail(f"{label}.name is missing, invalid, or duplicated")
        names.add(name)
        _positive_size(archive.get("size"), f"{label}.size")
        _sha(archive, "sha256", label)
    return names


def _validate_anv(record):
    if record.get("schema") != ANV_SCHEMA:
        _fail(f"ANV record schema must be {ANV_SCHEMA}")
    if record.get("evidence_class") != "candidate-run ANV post-relocation shader-heap upload inputs":
        _fail("ANV record has an unexpected evidence class")
    identity = _identity(record, "anv")
    archive_names = _validate_archives(record)
    uploads = record.get("shader_uploads")
    if not isinstance(uploads, list) or not uploads:
        _fail("ANV record must contain nonempty shader_uploads")
    validated = []
    for index, upload in enumerate(uploads):
        label = f"anv.shader_uploads[{index}]"
        if not isinstance(upload, dict):
            _fail(f"{label} must be an object")
        if upload.get("evidence_class") != ANV_EVIDENCE:
            _fail(f"{label} has an unexpected evidence class")
        stage = _stage(upload.get("stage"), label)
        va = _gpu_va(upload.get("shader_heap_gpu_va"), label)
        byte_size = _positive_size(upload.get("byte_size"), label)
        declared = _positive_size(upload.get("declared_byte_size"), label)
        if declared != byte_size:
            _fail(f"{label} declared_byte_size disagrees with byte_size")
        digest = _sha(upload, "sha256", label)
        archive = upload.get("archive")
        member = upload.get("member")
        if not isinstance(archive, str) or not archive or not isinstance(member, str) or not member:
            _fail(f"{label} must identify its archive and member")
        if archive not in archive_names:
            _fail(f"{label} references an archive absent from archives")
        source_hash = upload.get("source_hash")
        if not isinstance(source_hash, str) or not re.fullmatch(r"[0-9a-f]{16}", source_hash):
            _fail(f"{label}.source_hash must be a 16-character lowercase hex identifier")
        validated.append({
            "evidence_class": upload["evidence_class"],
            "source_hash": upload.get("source_hash"),
            "stage": stage,
            "shader_gpu_va": va,
            "shader_byte_size": byte_size,
            "sha256": digest,
            "archive": archive,
            "member": member,
        })
    return identity, validated


def _validate_owner(record):
    if record.get("schema") != OWNER_SCHEMA:
        _fail(f"owner record schema must be {OWNER_SCHEMA}")
    if record.get("evidence_class") != "candidate-run owner-copied shader image spans":
        _fail("owner record has an unexpected evidence class")
    identity = _identity(record, "owner")
    copies = record.get("shader_copies")
    if not isinstance(copies, list) or not copies:
        _fail("owner record must contain nonempty shader_copies")
    validated = []
    seen_spans = set()
    image_digests = set()
    for index, copy in enumerate(copies):
        label = f"owner.shader_copies[{index}]"
        if not isinstance(copy, dict):
            _fail(f"{label} must be an object")
        if copy.get("evidence_class") != OWNER_EVIDENCE:
            _fail(f"{label} has an unexpected evidence class")
        stage = _stage(copy.get("shader_stage"), label)
        va = _gpu_va(copy.get("shader_gpu_va"), label)
        byte_size = _positive_size(copy.get("shader_byte_size"), label)
        digest = _sha(copy, "owner_copy_sha256", label)
        owner_image_digest = _sha(copy, "owner_image_sha256", label)
        operation_index = copy.get("operation_index")
        span_index = copy.get("owner_span_index")
        for name, value in (("operation_index", operation_index),
                ("owner_span_index", span_index)):
            if isinstance(value, bool) or not isinstance(value, int) or value < 0:
                _fail(f"{label}.{name} must be a nonnegative integer")
        span_identity = (operation_index, span_index)
        if span_identity in seen_spans:
            _fail(f"{label} duplicates an operation_index/owner_span_index pair")
        seen_spans.add(span_identity)
        image_digests.add(owner_image_digest)
        validated.append({
            "evidence_class": copy["evidence_class"],
            "stage": stage,
            "shader_gpu_va": va,
            "shader_byte_size": byte_size,
            "owner_copy_sha256": digest,
            "operation_index": operation_index,
            "owner_span_index": span_index,
            "owner_image_sha256": owner_image_digest,
        })
    if len(image_digests) != 1:
        _fail("owner shader copies do not identify one immutable owner image")
    return identity, validated


def join_records(anv_record, owner_record):
    anv_identity, uploads = _validate_anv(anv_record)
    owner_identity, copies = _validate_owner(owner_record)
    for key in IDENTITY_FIELDS:
        if anv_identity[key] != owner_identity[key]:
            _fail(f"candidate/run identity mismatch in {key}")

    matches = []
    for copy_index, owner_copy in enumerate(copies):
        candidates = [
            (index, upload) for index, upload in enumerate(uploads)
            if upload["stage"] == owner_copy["stage"]
            and upload["shader_gpu_va"] == owner_copy["shader_gpu_va"]
            and upload["shader_byte_size"] == owner_copy["shader_byte_size"]
        ]
        if not candidates:
            _fail(f"owner shader copy {copy_index} has no exact ANV stage/VA/size entry")
        if len(candidates) != 1:
            _fail(f"owner shader copy {copy_index} has ambiguous ANV upload entries")
        upload_index, upload = candidates[0]
        if upload["sha256"] != owner_copy["owner_copy_sha256"]:
            _fail(f"owner shader copy {copy_index} bytes do not match ANV upload SHA-256")
        matches.append({
            "candidate_id": anv_identity["candidate_id"],
            "run_id": anv_identity["run_id"],
            "workload": anv_identity["workload"],
            "frame_label": anv_identity["frame_label"],
            "operation_index": owner_copy["operation_index"],
            "owner_span_index": owner_copy["owner_span_index"],
            "stage": owner_copy["stage"],
            "shader_gpu_va": owner_copy["shader_gpu_va"],
            "shader_byte_size": owner_copy["shader_byte_size"],
            "owner_copy_sha256": owner_copy["owner_copy_sha256"],
            "anv_upload_index": upload_index,
            "anv_source_hash": upload["source_hash"],
            "anv_archive": upload["archive"],
            "anv_member": upload["member"],
            "owner_image_sha256": owner_copy["owner_image_sha256"],
        })

    return {
        "schema": JOIN_SCHEMA,
        "evidence_class": "host join of ANV upload index and owner-copy hash record",
        **anv_identity,
        # Preserve all entries. In particular, variants with a repeated
        # source_hash are not collapsed; repeated stage/VA/size entries make
        # a join ambiguous and are rejected above.
        "anv_uploads": uploads,
        "owner_copies": owner_record["shader_copies"],
        "matches": matches,
        "note": "This proves record consistency only. It does not verify evidence collection, GPU execution, completion, or displayed pixels.",
    }


def _write_atomic(path, data):
    output = Path(path)
    output.parent.mkdir(parents=True, exist_ok=True)
    encoded = (json.dumps(data, indent=2, sort_keys=True) + "\n").encode("utf-8")
    fd, temporary = tempfile.mkstemp(prefix=output.name + ".", dir=output.parent)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, output)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--anv-index", required=True)
    parser.add_argument("--owner-record", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        anv_record = _read_json(args.anv_index, "ANV index")
        owner_record = _read_json(args.owner_record, "owner copy record")
        joined = join_records(anv_record, owner_record)
        _write_atomic(args.output, joined)
    except (OSError, ValueError) as error:
        print(f"shader identity join failed: {error}", file=sys.stderr)
        return 1
    print(f"verified {len(joined['matches'])} exact shader range joins: {args.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
