#!/usr/bin/env python3
"""Run production shader policy over every upload in an indexed MDA capture.

This is host analysis of indexed ANV upload input bytes. It does not establish
owner-copy equivalence, hardware execution, or displayed pixels.
"""

import argparse
import hashlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path


SCHEMA = "renkuos.anv_shader_capture.v1"
EVIDENCE = "indexed ANV post-relocation shader-heap upload input members"
RESULT_SCHEMA = "renkuos.shader_policy_capture_analysis.v1"
MAX_INDEX_BYTES = 64 * 1024 * 1024
MAX_ARCHIVE_BYTES = 256 * 1024 * 1024
MAX_MEMBERS = 4096
MAX_MEMBER_BYTES = 32 * 1024 * 1024
MAX_SHADER_BYTES = 4 * 1024 * 1024
MAX_UPLOADS = 64
MAX_UPLOAD_BYTES = 32 * 1024 * 1024
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
SOURCE_HASH = re.compile(r"[0-9a-f]{16}\Z")
GPU_VA = re.compile(r"0x[0-9a-f]{16}\Z")
UPLOAD_NAME = re.compile(
	r"(0x[0-9a-f]{16})-(vs|fs)-u([0-9a-f]{16})-n([0-9]+)\.bin\Z",
	re.IGNORECASE)
CAPTURE_UPLOAD_NAME = re.compile(
	r"(?:^|/)(0x[0-9a-f]{16})-(vs|tcs|tes|gs|fs|cs|task|mesh)-"
	r"u([0-9a-f]{16})-n([0-9]+)\.bin\Z", re.IGNORECASE)
SAFE_LABEL = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z")
MDA_MARKER_NAME = "ANV_SHADER_CAPTURE_0064.marker"
MDA_MARKER = b"RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD"
MDA_UPLOAD_SUMMARY_NAME = "ANV_SHADER_CAPTURE_0068.summary"
MDA_UPLOAD_SUMMARY_MARKER = b"RENKUOS_ANV_UPLOAD_CAPTURE_SUMMARY_0068"
ROOT = Path(__file__).resolve().parents[1]
CLI_SOURCE = ROOT / "tools/rm006_shader_policy_cli.cpp"
POLICY_DIR = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner"


def fail(message):
    raise ValueError(message)


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read_index(path):
    path = Path(path)
    if path.is_symlink():
        fail("capture index must not be a symlink")
    if path.stat().st_size > MAX_INDEX_BYTES:
        fail("capture index exceeds the 64 MiB limit")
    try:
        raw = path.read_bytes()
        record = json.loads(raw.decode("utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        fail(f"cannot read capture index: {error}")
    if not isinstance(record, dict) or record.get("schema") != SCHEMA:
        fail(f"capture index schema must be {SCHEMA}")
    if record.get("evidence_class") != EVIDENCE:
        fail("capture index evidence_class does not match the indexer schema")
    for key in ("candidate_id", "run_id", "workload", "frame_label"):
        value = record.get(key)
        if not isinstance(value, str) or not value:
            fail(f"capture index has missing {key}")
    for key in ("owner_runtime_sha256", "anv_runtime_sha256",
                "runtime_manifest_sha256", "application_log_sha256",
                "capture_indexer_sha256", "capture_procedure_sha256",
                "anv_capture_patch_sha256"):
        value = record.get(key)
        if not isinstance(value, str) or not SHA256.fullmatch(value):
            fail(f"capture index has invalid {key}")
    if record.get("anv_capture_marker_present") is not True:
        fail("capture index does not attest the 0064 marker")
    return record, raw


def _parse_upload_summary(data, archive_name, upload_count, upload_bytes):
    """Verify Mesa 0068's final attempted-versus-captured archive summary."""
    if len(data) == 0 or len(data) > 512 or not data.endswith(b"\n"):
        fail(f"invalid 0068 upload summary size/termination: {archive_name}")
    try:
        lines = data.decode("ascii").splitlines()
    except UnicodeDecodeError as error:
        fail(f"0068 upload summary is not ASCII: {archive_name}")
    if not lines or lines[0] != MDA_UPLOAD_SUMMARY_MARKER.decode("ascii"):
        fail(f"invalid 0068 upload summary marker: {archive_name}")
    values = {}
    for line in lines[1:]:
        match = re.fullmatch(
            r"(attempted|captured|bytes|skipped|write_errors|complete)=([0-9]+)",
            line)
        if match is None or match.group(1) in values:
            fail(f"invalid 0068 upload summary field: {archive_name}")
        values[match.group(1)] = int(match.group(2))
    expected_fields = {
        "attempted", "captured", "bytes", "skipped", "write_errors", "complete"}
    if set(values) != expected_fields:
        fail(f"incomplete 0068 upload summary: {archive_name}")
    if (values["complete"] != 1 or values["attempted"] != upload_count
            or values["captured"] != upload_count or values["bytes"] != upload_bytes
            or values["skipped"] != 0 or values["write_errors"] != 0):
        fail(f"0068 summary reports skipped/incomplete shader uploads: {archive_name}")
    return values


def _archive_entries(record, capture_dir):
    entries = record.get("archives")
    if not isinstance(entries, list) or not entries:
        fail("capture index has no archive entries")
    result = {}
    root = Path(capture_dir)
    if not root.is_dir() or root.is_symlink():
        fail("capture directory must be an existing non-symlink directory")
    mda_prefix = record.get("mda_prefix")
    if not isinstance(mda_prefix, str) or not SAFE_LABEL.fullmatch(mda_prefix):
        fail("capture index has invalid mda_prefix")
    if mda_prefix == "timestamp" or ".tar" in mda_prefix:
        fail("capture index uses a nondeterministic or invalid MDA prefix")
    expected_archive_name = f"{mda_prefix}.anv-shaders.mda.tar"
    total_archive_bytes = 0
    total_members = 0
    total_upload_bytes = 0
    shader_members = set()
    archive_summaries = []
    for i, entry in enumerate(entries):
        if not isinstance(entry, dict):
            fail(f"archives[{i}] is not an object")
        name, size, digest = entry.get("name"), entry.get("size"), entry.get("sha256")
        if (not isinstance(name, str) or not name or Path(name).name != name
                or name != expected_archive_name or name in result):
            fail(f"archives[{i}] has unsafe or duplicate name")
        if isinstance(size, bool) or not isinstance(size, int) or size <= 0:
            fail(f"archives[{i}] has invalid size")
        if size > MAX_ARCHIVE_BYTES or not isinstance(digest, str) or not SHA256.fullmatch(digest):
            fail(f"archives[{i}] exceeds bounds or has invalid SHA-256")
        path = root / name
        if path.is_symlink() or not path.is_file():
            fail(f"indexed archive is missing or not a regular file: {name}")
        data = path.read_bytes()
        total_archive_bytes += len(data)
        if total_archive_bytes > MAX_ARCHIVE_BYTES:
            fail("aggregate archive size exceeds 256 MiB")
        if len(data) != size or sha256(data) != digest:
            fail(f"archive bytes disagree with capture index: {name}")
        if len(data) < 1024 or len(data) % 512 != 0 or data[-1024:] != bytes(1024):
            fail(f"archive has truncated or missing tar end blocks: {name}")
        if data[:2] == b"\x1f\x8b":
            fail("compressed MDA archives are unsupported")
        try:
            with tarfile.open(fileobj=io.BytesIO(data), mode="r:") as archive:
                internal_prefix = name[:-4]
                metadata_name = f"{internal_prefix}/mesa.txt"
                marker_name = f"{internal_prefix}/{MDA_MARKER_NAME}"
                members = []
                metadata_members = []
                marker_members = []
                upload_summary_members = []
                archive_upload_count = 0
                archive_upload_bytes = 0
                for member in archive:
                    total_members += 1
                    if total_members > MAX_MEMBERS:
                        fail("archive member count exceeds 4096")
                    members.append(member)
                    if member.name == metadata_name:
                        metadata_members.append(member)
                    if member.name == marker_name:
                        marker_members.append(member)
                    if member.name == f"{internal_prefix}/{MDA_UPLOAD_SUMMARY_NAME}":
                        upload_summary_members.append(member)
                    if CAPTURE_UPLOAD_NAME.search(member.name):
                        upload_parts = member.name.split("/")
                        if (len(upload_parts) != 2 or upload_parts[0] != internal_prefix
                                or not member.isfile()):
                            fail("shader upload member is nonregular or outside the MDA root")
                        match = CAPTURE_UPLOAD_NAME.search(member.name)
                        if (member.size <= 0 or member.size > MAX_SHADER_BYTES
                                or member.size != int(match.group(4))):
                            fail("shader upload member size disagrees with its filename or bounds")
                        total_upload_bytes += member.size
                        archive_upload_count += 1
                        archive_upload_bytes += member.size
                        if total_upload_bytes > MAX_UPLOAD_BYTES:
                            fail("aggregate shader upload bytes exceed the 0064 32 MiB cap")
                        reference = (name, member.name)
                        if reference in shader_members:
                            fail("MDA archive repeats a shader upload member")
                        shader_members.add(reference)
                if not members:
                    fail("MDA archive has no members")
                if len(metadata_members) != 1 or len(marker_members) != 1:
                    fail("MDA archive must contain one mesa.txt and one capture marker")
                if len(upload_summary_members) > 1:
                    fail("MDA archive contains duplicate 0068 upload summaries")
                total_uncompressed = 0
                for member in members:
                    if member.size < 0 or member.size > MAX_MEMBER_BYTES:
                        fail("MDA member size is outside the 32 MiB bound")
                    total_uncompressed += member.size
                    if total_uncompressed > MAX_ARCHIVE_BYTES:
                        fail("aggregate expanded MDA member sizes exceed 256 MiB")
                    if not member.isfile() and member.size != 0:
                        fail("nonregular MDA member declares content bytes")
                metadata = metadata_members[0]
                marker = marker_members[0]
                if (not metadata.isfile() or metadata.size == 0 or metadata.size > 64 * 1024
                        or not marker.isfile() or marker.size != len(MDA_MARKER)):
                    fail("MDA metadata or 0064 marker member is invalid")
                meta_stream = archive.extractfile(metadata)
                marker_stream = archive.extractfile(marker)
                if (meta_stream is None or not meta_stream.read(64 * 1024 + 1).strip()
                        or marker_stream is None
                        or marker_stream.read(len(MDA_MARKER) + 1) != MDA_MARKER):
                    fail("MDA metadata or 0064 marker bytes are invalid")
                # Pre-0068 archives remain analyzable but cannot claim that
                # every attempted upload was retained. If a summary exists,
                # it must be a valid direct regular member and match this
                # archive's independently enumerated upload members exactly.
                summary_verified = False
                summary_values = None
                if upload_summary_members:
                    summary = upload_summary_members[0]
                    if (not summary.isfile() or summary.size == 0 or summary.size > 512):
                        fail("MDA 0068 upload summary member is invalid")
                    summary_stream = archive.extractfile(summary)
                    if summary_stream is None:
                        fail("cannot read MDA 0068 upload summary member")
                    summary_data = summary_stream.read(513)
                    if len(summary_data) != summary.size:
                        fail("truncated MDA 0068 upload summary member")
                    summary_values = _parse_upload_summary(summary_data, name,
                        archive_upload_count, archive_upload_bytes)
                    summary_verified = True
                archive_summaries.append({
                    "archive": name,
                    "summary_member": (f"{internal_prefix}/{MDA_UPLOAD_SUMMARY_NAME}"
                        if summary_verified else None),
                    "summary_marker": (MDA_UPLOAD_SUMMARY_MARKER.decode("ascii")
                        if summary_verified else None),
                    "verified": summary_verified,
                    "upload_count": archive_upload_count,
                    "upload_bytes": archive_upload_bytes,
                    "summary": summary_values,
                })
        except tarfile.TarError as error:
            fail(f"invalid MDA tar archive {name}: {error}")
        result[name] = data
    return result, shader_members, archive_summaries


def _read_upload(index, archives, archive_name, member_name):
    matches = [item for item in index["shader_uploads"]
        if item.get("archive") == archive_name and item.get("member") == member_name]
    if len(matches) != 1:
        fail("upload reference is absent or ambiguous")
    item = matches[0]
    if item.get("evidence_class") != "anv_post_relocation_shader_heap_upload_input":
        fail("upload evidence_class is not the indexed ANV upload input")
    stage = item.get("stage")
    va = item.get("shader_heap_gpu_va")
    size = item.get("byte_size")
    declared = item.get("declared_byte_size")
    source_hash = item.get("source_hash")
    digest = item.get("sha256")
    if stage not in ("vs", "fs"):
        fail(f"unsupported captured shader stage: {stage!r}")
    if not isinstance(va, str) or not GPU_VA.fullmatch(va):
        fail("upload has invalid shader_heap_gpu_va")
    if any(isinstance(value, bool) or not isinstance(value, int) or value <= 0
            for value in (size, declared)) or size != declared or size > MAX_SHADER_BYTES:
        fail("upload declared size, byte size, or bound is invalid")
    if not isinstance(source_hash, str) or not SOURCE_HASH.fullmatch(source_hash):
        fail("upload source_hash is invalid")
    if not isinstance(digest, str) or not SHA256.fullmatch(digest):
        fail("upload SHA-256 is invalid")
    if int(va, 16) + size > 1 << 64:
        fail("shader GPU virtual address plus upload size overflows 64 bits")
    parts = member_name.split("/")
    archive_prefix = archive_name[:-4] if archive_name.endswith(".tar") else ""
    match = UPLOAD_NAME.fullmatch(parts[-1]) if len(parts) == 2 else None
    if match is None or parts[0] != archive_prefix:
        fail("upload member must be a direct child with an indexed shader filename")
    if (match.group(1)[2:].lower() != source_hash
            or match.group(2).lower() != stage
            or match.group(3).lower() != va[2:].lower()
            or int(match.group(4)) != size):
        fail("shader ID, stage, GPU VA, or size disagrees with indexed member name")

    archive_data = archives[archive_name]
    try:
        with tarfile.open(fileobj=io.BytesIO(archive_data), mode="r:") as archive:
            members = [member for member in archive.getmembers() if member.name == member_name]
            if len(members) != 1 or not members[0].isfile() or members[0].size != size:
                fail("indexed upload member is absent, duplicated, nonregular, or wrong-sized")
            extracted = archive.extractfile(members[0])
            if extracted is None:
                fail("cannot read indexed upload member")
            payload = extracted.read(MAX_SHADER_BYTES + 1)
    except (tarfile.TarError, OSError) as error:
        fail(f"cannot inspect indexed archive member: {error}")
    if len(payload) != size or sha256(payload) != digest:
        fail("upload member content disagrees with indexed size or SHA-256")
    return item, payload


def compile_analyzer(output_path, compiler=None):
    compiler = compiler or os.environ.get("CXX") or shutil.which("c++")
    if not compiler:
        fail("no host C++ compiler found; set CXX")
    command = [compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
        "-I", str(POLICY_DIR), str(CLI_SOURCE), "-o", str(output_path)]
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        text=True, check=False)
    if result.returncode != 0:
        fail(f"production shader analyzer compile failed: {result.stderr.strip()}")


def analyze_upload(analyzer, stage, payload):
    result = subprocess.run([str(analyzer), stage], input=payload,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
    if result.returncode != 0:
        detail = result.stderr.decode("ascii", errors="replace").strip()
        fail(f"production shader analyzer rejected {stage} upload "
            f"(status {result.returncode}): {detail}")
    try:
        value = json.loads(result.stdout.decode("ascii"))
    except (UnicodeError, json.JSONDecodeError) as error:
        fail(f"production shader analyzer returned invalid output: {error}")
    if not isinstance(value, dict):
        fail("analyzer did not return a program report")
    programs = value.get("programs")
    program_bytes = value.get("program_bytes")
    padding_bytes = value.get("alignment_padding_bytes")
    program_count = value.get("program_count")
    if (value.get("stage") != stage or value.get("uploaded_bytes") != len(payload)
            or value.get("fully_classified") is not True
            or isinstance(program_bytes, bool) or not isinstance(program_bytes, int)
            or isinstance(padding_bytes, bool) or not isinstance(padding_bytes, int)
            or program_bytes <= 0 or padding_bytes < 0
            or program_bytes + padding_bytes != len(payload)
            or isinstance(program_count, bool) or not isinstance(program_count, int)
            or not 1 <= program_count <= (1 if stage == "vs" else 3)
            or not isinstance(programs, list)
            or len(programs) != program_count):
        fail("analyzer output failed the complete contiguous-program boundary check")
    previous_end = 0
    code_size = 0
    for number, program in enumerate(programs):
        if not isinstance(program, dict):
            fail(f"analyzer program[{number}] is invalid")
        offset, length = program.get("offset"), program.get("program_bytes")
        if (isinstance(offset, bool) or not isinstance(offset, int)
                or isinstance(length, bool) or not isinstance(length, int)
                or length <= 0 or offset != ((previous_end + 63) & ~63)
                or offset + length > len(payload) or any(payload[previous_end:offset])):
            fail(f"analyzer program[{number}] has invalid range or nonzero padding")
        instructions = program.get("instruction_count")
        if type(instructions) is not int or instructions <= 0:
            fail(f"analyzer program[{number}] has invalid instruction count")
        previous_end = offset + length
        code_size += length
    if previous_end != len(payload) or code_size != program_bytes:
        fail("analyzer program ranges do not account for the complete upload")
    return value


def analyze_index(index_path, capture_dir, analyzer):
    index_path = Path(index_path)
    index, index_bytes = read_index(index_path)
    archives, found_shader_members, archive_summaries = _archive_entries(index, capture_dir)
    uploads = index.get("shader_uploads")
    if not isinstance(uploads, list) or not uploads:
        fail("capture index contains no shader uploads")
    if len(uploads) > MAX_UPLOADS:
        fail("capture upload count exceeds the ANV diagnostic cap")
    indexed_shader_members = set()
    for number, upload in enumerate(uploads):
        if not isinstance(upload, dict):
            fail(f"shader_uploads[{number}] is not an object")
        archive_name, member_name = upload.get("archive"), upload.get("member")
        if not isinstance(archive_name, str) or not isinstance(member_name, str):
            fail(f"shader_uploads[{number}] has invalid archive/member reference")
        reference = (archive_name, member_name)
        if reference in indexed_shader_members:
            fail("capture index duplicates a shader upload reference")
        indexed_shader_members.add(reference)
    if indexed_shader_members != found_shader_members:
        missing = len(found_shader_members - indexed_shader_members)
        absent = len(indexed_shader_members - found_shader_members)
        fail(f"capture index/archive shader upload set disagrees (unindexed={missing}, absent={absent})")
    analyzed = []
    for index_number, upload in enumerate(uploads):
        archive_name, member_name = upload.get("archive"), upload.get("member")
        if (not isinstance(archive_name, str) or archive_name not in archives
                or not isinstance(member_name, str)):
            fail(f"shader_uploads[{index_number}] references missing archive/member")
        item, payload = _read_upload(index, archives, archive_name, member_name)
        analysis = analyze_upload(analyzer, item["stage"], payload)
        analyzed.append({
            "upload_index": index_number,
            "candidate_id": index["candidate_id"],
            "run_id": index["run_id"],
            "workload": index["workload"],
            "frame_label": index["frame_label"],
            "stage": item["stage"],
            "source_hash": item["source_hash"],
            "shader_heap_gpu_va": item["shader_heap_gpu_va"],
            "byte_size": item["byte_size"],
            "program_count": analysis["program_count"],
            "sha256": item["sha256"],
            "archive": archive_name,
            "member": member_name,
            "full_program_boundary": True,
            "analysis": analysis,
        })
    capture_completeness_verified = bool(archive_summaries) and all(
        summary["verified"] for summary in archive_summaries)
    return {
        "schema": RESULT_SCHEMA,
        "evidence_class": "host production-policy analysis of indexed ANV upload bytes",
        "candidate_id": index["candidate_id"],
        "run_id": index["run_id"],
        "workload": index["workload"],
        "frame_label": index["frame_label"],
        "owner_runtime_sha256": index["owner_runtime_sha256"],
        "anv_runtime_sha256": index["anv_runtime_sha256"],
        "runtime_manifest_sha256": index["runtime_manifest_sha256"],
        "application_log_sha256": index["application_log_sha256"],
        "recorded_capture_indexer_sha256": index["capture_indexer_sha256"],
        "recorded_capture_procedure_sha256": index["capture_procedure_sha256"],
        "recorded_anv_capture_patch_sha256": index["anv_capture_patch_sha256"],
        "anv_capture_marker_present": True,
        "capture_index_sha256": sha256(index_bytes),
        "analyzer_binary_sha256": sha256(Path(analyzer).read_bytes()),
        "analyzer_source_sha256": sha256(CLI_SOURCE.read_bytes()),
        "production_policy_sha256": sha256((POLICY_DIR / "IntelN100Gen12ShaderEffectPolicy.h").read_bytes()),
        "physical_claim": False,
        "analyzed_program_count": sum(entry["program_count"] for entry in analyzed),
        "analyzed_upload_count": len(analyzed),
        "capture_completeness_verified": capture_completeness_verified,
        "archive_capture_summaries": archive_summaries,
        "programs": analyzed,
        "note": ("Host analysis only. It verifies each indexed archive member and its complete recognized program ranges under the production policy. 0068 archive completeness is verified only when every indexed archive has a valid final attempted-versus-captured summary matching its enumerated upload members; older archives remain explicitly incomplete. This does not establish owner-copy equivalence, GPU execution, or displayed output."),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--index", required=True, help="Luna5 renkuos.anv_shader_capture.v1 JSON")
    parser.add_argument("--capture-dir", required=True, help="directory holding the indexed MDA archives")
    parser.add_argument("--output", required=True)
    args = parser.parse_args()
    try:
        with tempfile.TemporaryDirectory(prefix="rm006-shader-policy-") as temporary:
            analyzer = Path(temporary) / "shader-policy-cli"
            compile_analyzer(analyzer)
            report = analyze_index(args.index, args.capture_dir, analyzer)
        output = Path(args.output)
        encoded = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode("utf-8")
        output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(prefix=output.name + ".", dir=output.parent,
                delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(encoded)
            stream.flush()
            os.fsync(stream.fileno())
        try:
            os.replace(temporary, output)
        except OSError:
            temporary.unlink(missing_ok=True)
            raise
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        print(f"shader capture analysis failed: {error}", file=sys.stderr)
        return 1
    print(f"analyzed {report['analyzed_program_count']} complete programs in "
        f"{report['analyzed_upload_count']} indexed uploads")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
