#!/usr/bin/env python3
"""Join bounded owner shader-copy log records to complete indexed ANV kernels.

This is a host evidence join. The owner log's candidate/run association is
operator supplied; the tool does not prove when or from which runtime the
kernel log was collected. It does verify that each logged owner span hash
matches exactly one complete kernel boundary inside an indexed ANV upload.
"""

import argparse
import hashlib
import importlib.util
import json
import os
import re
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CAPTURE_TOOL = ROOT / "tools/analyze_anv_shader_capture.py"
CAPTURE_SPEC = importlib.util.spec_from_file_location("rm006_capture", CAPTURE_TOOL)
CAPTURE = importlib.util.module_from_spec(CAPTURE_SPEC)
sys.modules[CAPTURE_SPEC.name] = CAPTURE
CAPTURE_SPEC.loader.exec_module(CAPTURE)

RESULT_SCHEMA = "renkuos.rm006_shader_copy_join.v1"
COPY_RE = re.compile(
    r"intel_memory_owner: rm006_shader_copy_v1 ticket=(\d+) root_lease=(\d+) "
    r"op=(\d+) stage=(VS|FS) source_ksp=([0-9a-f]{16}) bytes=(\d+) "
    r"owner_image_gpu=([0-9a-f]{16}) owner_shader_gpu=([0-9a-f]{16}) "
    r"owner_span=(\d+) owner_copy_sha256=([0-9a-f]{64})\Z")
COMPLETE_RE = re.compile(
    r"intel_memory_owner: rm006_shader_copy_v1 ticket=(\d+) root_lease=(\d+) "
    r"status=complete record_count=(\d+) owner_image_gpu=([0-9a-f]{16})\Z")
INCOMPLETE_RE = re.compile(
    r"intel_memory_owner: rm006_shader_copy_v1 ticket=(\d+) root_lease=(\d+) "
    r"status=incomplete\Z")
SAFE_LABEL = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z")
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
MAX_OWNER_LOG_BYTES = 1024 * 1024
MAX_RM006_SHADER_RECORDS = 14


def _fail(message):
    raise ValueError(message)


def parse_owner_log(contents):
    copies = []
    complete = []
    for line_number, line in enumerate(contents.splitlines(), 1):
        if "rm006_shader_copy_v1" not in line:
            continue
        line = line.removeprefix("KERN: ")
        if complete:
            _fail("owner shader diagnostics follow the final summary")
        if INCOMPLETE_RE.fullmatch(line):
            _fail(f"owner shader diagnostics report incomplete evidence at line {line_number}")
        match = COPY_RE.fullmatch(line)
        if match:
            ticket, lease, operation, stage, source_ksp, size, image_gpu, shader_gpu, span, digest = match.groups()
            values = (int(ticket), int(lease), int(operation), int(size),
                      int(image_gpu, 16), int(shader_gpu, 16), int(span))
            source_address = int(source_ksp, 16)
            if (values[0] == 0 or values[1] == 0 or values[2] > 6
                    or values[3] == 0 or values[4] == 0 or values[5] == 0
                    or values[6] == 0 or source_address + values[3] > 1 << 64
                    or values[5] + values[3] > 1 << 64):
                _fail(f"owner shader diagnostics contain a zero identity or size at line {line_number}")
            copies.append({
                "ticket": values[0], "root_lease": values[1],
                "operation_index": values[2],
                "shader_stage": "vs" if stage == "VS" else "fs",
                "shader_gpu_va": "0x" + source_ksp,
                "shader_byte_size": values[3],
                "owner_image_gpu": "0x" + image_gpu,
                "owner_shader_gpu": "0x" + shader_gpu,
                "owner_span_index": values[6],
                "owner_copy_sha256": digest,
            })
            if len(copies) > MAX_RM006_SHADER_RECORDS:
                _fail("owner shader diagnostic records exceed the seven-operation bound")
            continue
        match = COMPLETE_RE.fullmatch(line)
        if match:
            ticket, lease, count, image_gpu = match.groups()
            complete.append({"ticket": int(ticket), "root_lease": int(lease),
                "record_count": int(count), "owner_image_gpu": "0x" + image_gpu})
            continue
        _fail(f"unrecognized or malformed RM006 shader diagnostic at line {line_number}")
    if len(complete) != 1:
        _fail("owner log must contain exactly one complete RM006 shader diagnostic summary")
    summary = complete[0]
    if not copies or summary["record_count"] != len(copies):
        _fail("owner shader diagnostic count does not match the complete summary")
    identities = {(copy["ticket"], copy["root_lease"], copy["owner_image_gpu"])
        for copy in copies}
    if identities != {(summary["ticket"], summary["root_lease"], summary["owner_image_gpu"])}:
        _fail("owner shader records do not refer to one ticket, lease, and immutable image base")
    spans = set()
    for copy in copies:
        identity = (copy["operation_index"], copy["owner_span_index"])
        if identity in spans:
            _fail("owner shader log duplicates an operation/span pair")
        spans.add(identity)
    return summary, copies


def _load_capture(index_path, capture_dir, compiler=None):
    """Validate indexed bytes and classify each complete upload kernel."""
    with tempfile.TemporaryDirectory(prefix="rm006-owner-shader-join-") as temporary:
        analyzer = Path(temporary) / "shader-policy-cli"
        CAPTURE.compile_analyzer(analyzer, compiler)
        report = CAPTURE.analyze_index(index_path, capture_dir, analyzer)

    index, raw_index = CAPTURE.read_index(index_path)
    archives, _members, summaries = CAPTURE._archive_entries(index, capture_dir)
    if summaries != report["archive_capture_summaries"]:
        _fail("archive summary changed between analysis and join")
    if hashlib.sha256(raw_index).hexdigest() != report["capture_index_sha256"]:
        _fail("capture index changed between analysis and join")
    uploads = []
    for number, upload in enumerate(index["shader_uploads"]):
        item, payload = CAPTURE._read_upload(index, archives,
            upload.get("archive"), upload.get("member"))
        analyzed_upload = report["programs"][number]
        if (analyzed_upload["upload_index"] != number
                or analyzed_upload["sha256"] != item["sha256"]
                or analyzed_upload["stage"] != item["stage"]):
            _fail("production analyzer upload order or identity changed")
        programs = analyzed_upload["analysis"].get("programs")
        if not isinstance(programs, list) or not programs:
            _fail(f"indexed upload {number} lacks complete program boundaries")
        program_ranges = []
        previous_end = 0
        for program_number, program in enumerate(programs):
            offset, size = program.get("offset"), program.get("program_bytes")
            if (isinstance(offset, bool) or not isinstance(offset, int)
                    or isinstance(size, bool) or not isinstance(size, int)
                    or offset != ((previous_end + 63) & ~63)
                    or size <= 0 or offset + size > len(payload)
                    or any(payload[previous_end:offset])):
                _fail(f"indexed upload {number} has an invalid complete-kernel range")
            if program.get("instruction_count", 0) <= 0:
                _fail(f"indexed upload {number} has an unanalyzed kernel boundary")
            program_ranges.append({
                "program_index": program_number,
                "offset": offset,
                "byte_size": size,
                "sha256": hashlib.sha256(payload[offset:offset + size]).hexdigest(),
                "instruction_count": program["instruction_count"],
            })
            previous_end = offset + size
        if previous_end != len(payload):
            _fail(f"indexed upload {number} has trailing unclassified bytes")
        uploads.append({
            "upload_index": number,
            "stage": item["stage"],
            "shader_heap_gpu_va": item["shader_heap_gpu_va"],
            "byte_size": item["byte_size"],
            "sha256": item["sha256"],
            "source_hash": item["source_hash"],
            "archive": item["archive"],
            "member": item["member"],
            "programs": program_ranges,
        })
    return index, report, uploads


def join_owner_log(index, report, uploads, owner_log,
                   expected_candidate, expected_run):
    for name, value in (("expected_candidate", expected_candidate),
                        ("expected_run", expected_run)):
        if not isinstance(value, str) or not SAFE_LABEL.fullmatch(value):
            _fail(f"{name} must be a safe nonempty label")
    if index["candidate_id"] != expected_candidate:
        _fail("operator-supplied candidate label disagrees with capture index")
    if index["run_id"] != expected_run:
        _fail("operator-supplied run label disagrees with capture index")
    summary, copies = parse_owner_log(owner_log)
    matches = []
    for copy_index, owner_copy in enumerate(copies):
        source_ksp = int(owner_copy["shader_gpu_va"], 16)
        candidates = []
        for upload in uploads:
            if upload["stage"] != owner_copy["shader_stage"]:
                continue
            upload_base = int(upload["shader_heap_gpu_va"], 16)
            if source_ksp < upload_base:
                continue
            for program in upload["programs"]:
                if (upload_base + program["offset"] == source_ksp
                        and program["byte_size"] == owner_copy["shader_byte_size"]):
                    candidates.append((upload, program))
        if not candidates:
            _fail(f"owner shader span {copy_index} has no exact complete ANV kernel boundary")
        if len(candidates) != 1:
            _fail(f"owner shader span {copy_index} has an ambiguous ANV kernel boundary")
        upload, program = candidates[0]
        if program["sha256"] != owner_copy["owner_copy_sha256"]:
            _fail(f"owner shader span {copy_index} bytes differ from the captured ANV kernel slice")
        matches.append({
            "operation_index": owner_copy["operation_index"],
            "owner_span_index": owner_copy["owner_span_index"],
            "stage": owner_copy["shader_stage"],
            "shader_gpu_va": owner_copy["shader_gpu_va"],
            "shader_byte_size": owner_copy["shader_byte_size"],
            "owner_copy_sha256": owner_copy["owner_copy_sha256"],
            "owner_image_gpu": owner_copy["owner_image_gpu"],
            "owner_shader_gpu": owner_copy["owner_shader_gpu"],
            "owner_ticket": owner_copy["ticket"],
            "owner_root_lease": owner_copy["root_lease"],
            "anv_upload_index": upload["upload_index"],
            "anv_source_hash": upload["source_hash"],
            "anv_archive": upload["archive"],
            "anv_member": upload["member"],
            "anv_program_index": program["program_index"],
            "anv_program_offset": program["offset"],
            "anv_program_sha256": program["sha256"],
        })
    return {
        "schema": RESULT_SCHEMA,
        "evidence_class": "host join of indexed ANV complete-kernel bytes and owner copied shader spans",
        "candidate_id": index["candidate_id"],
        "run_id": index["run_id"],
        "workload": index["workload"],
        "frame_label": index["frame_label"],
        "owner_runtime_sha256": index["owner_runtime_sha256"],
        "anv_runtime_sha256": index["anv_runtime_sha256"],
        "runtime_manifest_sha256": index["runtime_manifest_sha256"],
        "application_log_sha256": index["application_log_sha256"],
        "capture_index_sha256": report["capture_index_sha256"],
        "analyzer_source_sha256": report["analyzer_source_sha256"],
        "production_policy_sha256": report["production_policy_sha256"],
        "capture_completeness_verified": report["capture_completeness_verified"],
        "owner_log_association": "operator-supplied candidate/run labels; not cryptographically bound by kernel log",
        "owner_ticket": summary["ticket"],
        "owner_root_lease": summary["root_lease"],
        "owner_image_gpu": summary["owner_image_gpu"],
        "owner_record_count": summary["record_count"],
        "physical_claim": False,
        "matches": matches,
        "note": "Range hashes match complete ANV analyzer kernel boundaries, including verified zero alignment gaps. This does not prove capture completeness, kernel-log collection provenance, GPU execution, or displayed output.",
    }


def _write_atomic(path, record):
    output = Path(path)
    output.parent.mkdir(parents=True, exist_ok=True)
    encoded = (json.dumps(record, indent=2, sort_keys=True) + "\n").encode("utf-8")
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


def _read_owner_log(path):
    owner_path = Path(path)
    if owner_path.is_symlink() or not owner_path.is_file():
        _fail("owner log must be a regular non-symlink file")
    if owner_path.stat().st_size > MAX_OWNER_LOG_BYTES:
        _fail("owner log exceeds the 1 MiB evidence bound")
    return owner_path.read_text(encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--index", required=True)
    parser.add_argument("--capture-dir", required=True)
    parser.add_argument("--owner-log", required=True)
    parser.add_argument("--candidate-id", required=True,
                        help="operator-supplied label used to associate the owner log")
    parser.add_argument("--run-id", required=True,
                        help="operator-supplied label used to associate the owner log")
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        index, report, uploads = _load_capture(args.index, args.capture_dir)
        owner_log = _read_owner_log(args.owner_log)
        result = join_owner_log(index, report, uploads, owner_log,
                                args.candidate_id, args.run_id)
        _write_atomic(args.output, result)
    except (OSError, UnicodeError, ValueError, KeyError, IndexError) as error:
        print(f"RM006 shader owner join failed: {error}", file=sys.stderr)
        return 1
    print(f"joined {len(result['matches'])} RM006 owner shader spans")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
