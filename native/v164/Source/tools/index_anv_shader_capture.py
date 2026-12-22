#!/usr/bin/env python3
"""Index exact Intel ANV shader-heap upload bytes from one labeled run.

The caller runs RenkuMark with Mesa's ANV_DEBUG=shader-dump and a fresh
MDA_OUTPUT_DIR, then uses this tool on the copied MDA archives. Each hash is
over a raw post-relocation upload member, not a disassembly or reconstructed
fixture. This records what ANV passed to its shader-heap upload API; it does
not claim that the owner later read identical bytes from the client mapping.
"""

import argparse
import hashlib
import json
import os
import re
import sys
import tarfile
import tempfile
from pathlib import Path


MAX_ARCHIVES = 256
MAX_MEMBERS = 4096
MAX_ARCHIVE_BYTES = 256 * 1024 * 1024
MAX_UNCOMPRESSED_MEMBER_BYTES = 32 * 1024 * 1024
MAX_UNCOMPRESSED_TOTAL_BYTES = 256 * 1024 * 1024
MAX_SHADER_BYTES = 4 * 1024 * 1024
MAX_SHADER_UPLOADS_PER_DEVICE = 64
MAX_SHADER_UPLOAD_BYTES_PER_DEVICE = 32 * 1024 * 1024
UPLOAD_MEMBER = re.compile(
    r"(?:^|/)(0x[0-9a-f]{16})-(vs|tcs|tes|gs|fs|cs|task|mesh)-"
    r"u([0-9a-f]{16})-n(\d+)\.bin$", re.I)
PATCH_MARKER_MEMBER = "ANV_SHADER_CAPTURE_0064.marker"
PATCH_MARKER = b"RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD"
SAFE_LABEL = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,127}\Z")
SHA256 = re.compile(r"[0-9a-f]{64}\Z")
MAX_MANIFEST_BYTES = 64 * 1024 * 1024
MAX_APPLICATION_LOG_BYTES = 64 * 1024 * 1024
UPLOAD_ONLY_RUNTIME_MARKER = b"RENKUOS_ANV_PATCH_0068_UPLOAD_ONLY_CAPTURE"
UPLOAD_SUMMARY_MEMBER = "ANV_SHADER_CAPTURE_0068.summary"
UPLOAD_SUMMARY_MARKER = b"RENKUOS_ANV_UPLOAD_CAPTURE_SUMMARY_0068"
PROJECT_ROOT = Path(__file__).resolve().parents[1]
CAPTURE_PATCH = PROJECT_ROOT / "3rdparty/mesa/patches/mesa-26.3.0/0064-anv-renkuos-capture-uploaded-shader-code.patch"
TAR_ERROR_PATCH = PROJECT_ROOT / "3rdparty/mesa/patches/mesa-26.3.0/0065-anv-mda-propagate-tar-write-errors.patch"
PATCH_SERIES_DIR = PROJECT_ROOT / "3rdparty/mesa/patches/mesa-26.3.0"
CAPTURE_PROCEDURE = PROJECT_ROOT / "docs/rm006-shader-identity-capture.md"
BUILD_NOTE_SCHEMA = "renkuos.mesa_anv_build_note.v1"


def file_sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def checked_label(name, value):
    if not SAFE_LABEL.fullmatch(value):
        raise ValueError(f"invalid {name}: use 1-128 safe label characters")
    return value


def read_runtime_manifest(path):
    if path.stat().st_size > MAX_MANIFEST_BYTES:
        raise ValueError("runtime manifest exceeds the 64 MiB limit")
    entries = {}
    with open(path, "rt", encoding="utf-8", errors="strict") as stream:
        for line_number, line in enumerate(stream, 1):
            line = line.rstrip("\r\n")
            if not line:
                continue
            match = re.fullmatch(r"([0-9a-fA-F]{64})[ \t]+\*?(.+)", line)
            if not match:
                raise ValueError(
                    f"runtime manifest line {line_number} is not a sha256sum entry")
            digest, relative_path = match.groups()
            relative_path = relative_path.strip()
            if not relative_path or relative_path in entries:
                raise ValueError(
                    f"runtime manifest line {line_number} has an empty or duplicate path")
            entries[relative_path] = digest.lower()
    return entries


def verify_manifest_entry(entries, manifest_path, entry_path, expected_sha, label):
    if not entry_path:
        raise ValueError(f"{label} manifest entry path is required")
    actual_sha = entries.get(entry_path)
    if actual_sha != expected_sha:
        raise ValueError(
            f"{label} SHA-256 does not match exact runtime manifest entry {entry_path!r}")
    # When the runtime artifact is preserved beside the manifest, verify its
    # bytes too. The manifest itself remains the identity record when only the
    # target image's relative path is available on the host.
    artifact = Path(entry_path)
    if not artifact.is_absolute():
        artifact = manifest_path.parent / artifact
    if artifact.is_file() and file_sha256(artifact) != expected_sha:
        raise ValueError(f"{label} artifact bytes disagree with runtime manifest")


def current_patch_series():
    patches = sorted(PATCH_SERIES_DIR.glob("[0-9][0-9][0-9][0-9]-*.patch"))
    records = [{"name": path.name, "sha256": file_sha256(path)} for path in patches]
    digest = hashlib.sha256()
    for record in records:
        digest.update(record["name"].encode("utf-8") + b"\0")
        digest.update(bytes.fromhex(record["sha256"]))
    return records, digest.hexdigest()


def verify_anv_build_note(path, expected_anv_sha):
    path = Path(path).resolve(strict=True)
    if not path.is_file() or path.stat().st_size > 4 * 1024 * 1024:
        raise ValueError("ANV reproducibility build note must be a regular file under 4 MiB")
    with open(path, "rt", encoding="utf-8", errors="strict") as stream:
        try:
            note = json.load(stream)
        except RecursionError as error:
            raise ValueError("ANV reproducibility build note nesting exceeds parser limit") from error
    if not isinstance(note, dict):
        raise ValueError("ANV reproducibility build note must be a JSON object")
    if note.get("schema") != BUILD_NOTE_SCHEMA:
        raise ValueError("ANV reproducibility build note has an unknown schema")
    if note.get("anv_library_sha256") != expected_anv_sha:
        raise ValueError("ANV build note library SHA-256 does not match runtime manifest identity")
    package = note.get("package")
    if (not isinstance(package, dict)
            or not isinstance(package.get("sha256"), str)
            or not SHA256.fullmatch(package["sha256"])):
        raise ValueError("ANV build note does not bind a package SHA-256")
    if package.get("anv_library_sha256") != expected_anv_sha:
        raise ValueError("ANV build note package DSO identity differs from runtime manifest")
    if note.get("package_stage_matches_validated_library") is not True:
        raise ValueError("ANV build note does not record verified package staging")
    records, series_sha = current_patch_series()
    if note.get("patch_series") != records or note.get("patch_series_sha256") != series_sha:
        raise ValueError("ANV build note patch payload hashes differ from the current Mesa series")
    markers = note.get("required_binary_markers")
    expected_markers = (
        "RENKUOS_ANV_PATCH_0032_BIND_RETRY",
        "RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD",
        "RENKUOS_ANV_PATCH_0065_MDA_WRITE_ERRORS",
        "RENKUOS_ANV_PATCH_0066_PRIVATE_RCS_GATE",
        "RENKUOS_ANV_PATCH_0067_EXPLICIT_MDA_DIR",
        "RENKUOS_ANV_PATCH_0068_UPLOAD_ONLY_CAPTURE",
        "RENKUOS_ANV_PATCH_0069_PRIVATE_TRANSPORT",
        "RENKUOS_ANV_PATCH_0070_INTERNAL_FS_UPLOAD",
        "RENKUOS_ANV_PATCH_0071_PRESENT_TIMING",
        "RENKUOS_ANV_PATCH_0072_RETRACE_PUBLICATION",
    )
    expected_records = [
        {"value": value, "sha256": hashlib.sha256(value.encode()).hexdigest()}
        for value in expected_markers
    ]
    if markers != expected_records:
        raise ValueError("ANV build note required marker payload hashes are incorrect")
    if note.get("capture_runtime_default") != (
            "disabled; ANV_DEBUG=shader-dump is required; "
            "RENKUOS_ANV_UPLOAD_CAPTURE_ONLY=1 suppresses assembly dumps"):
        raise ValueError("ANV build note does not preserve opt-in shader capture behavior")
    return note


def verify_tar_termination(path, size):
    # Mesa MDA writes a plain tar archive. Reject compressed streams instead of
    # allowing tarfile's auto-detection to expand untrusted compressed input.
    with open(path, "rb") as stream:
        if stream.read(2) == b"\x1f\x8b":
            raise ValueError(f"compressed MDA archives are not supported: {path.name}")
    # Require standard zero-filled tail blocks; Python tarfile accepts some
    # missing/truncated trailers and the indexer must reject those cases.
    if size < 1024 or size % 512 != 0:
        raise ValueError(f"MDA archive has a truncated or unaligned tar extent: {path.name}")
    with open(path, "rb") as stream:
        stream.seek(-1024, os.SEEK_END)
        if stream.read(1024) != bytes(1024):
            raise ValueError(f"MDA archive lacks complete zero tar end blocks: {path.name}")


def parse_upload_summary(data, expected_count, expected_bytes, archive_name):
    if len(data) > 512 or not data.endswith(b"\n"):
        raise ValueError(f"invalid 0068 upload summary size/termination: {archive_name}")
    try:
        lines = data.decode("ascii").splitlines()
    except UnicodeDecodeError as error:
        raise ValueError(f"0068 upload summary is not ASCII: {archive_name}") from error
    if not lines or lines[0] != UPLOAD_SUMMARY_MARKER.decode("ascii"):
        raise ValueError(f"invalid 0068 upload summary marker: {archive_name}")
    values = {}
    for line in lines[1:]:
        match = re.fullmatch(r"(attempted|captured|bytes|skipped|write_errors|complete)=([0-9]+)", line)
        if not match or match.group(1) in values:
            raise ValueError(f"invalid 0068 upload summary field: {archive_name}")
        values[match.group(1)] = int(match.group(2))
    if set(values) != {"attempted", "captured", "bytes", "skipped", "write_errors", "complete"}:
        raise ValueError(f"incomplete 0068 upload summary: {archive_name}")
    if (values["complete"] != 1 or values["attempted"] != expected_count
            or values["captured"] != expected_count or values["bytes"] != expected_bytes
            or values["skipped"] != 0 or values["write_errors"] != 0):
        raise ValueError(f"0068 summary reports skipped/incomplete shader uploads: {archive_name}")
    return values


def collect(capture_dir, mda_prefix):
    root = Path(capture_dir).resolve(strict=True)
    checked_label("mda_prefix", mda_prefix)
    if mda_prefix == "timestamp" or ".tar" in mda_prefix:
        raise ValueError("MDA_PREFIX cannot be 'timestamp' or contain '.tar'")
    archives = sorted(root.glob("*.mda.tar"))
    if not archives:
        raise ValueError("capture directory contains no ANV *.mda.tar archives")
    if len(archives) > MAX_ARCHIVES:
        raise ValueError("archive count exceeds the diagnostic bound")

    total_archive_bytes = 0
    total_members = 0
    total_uncompressed_bytes = 0
    total_upload_bytes = 0
    total_uploads = 0
    uploads = []
    archive_records = []
    marker_found = False
    for archive in archives:
        if archive.is_symlink() or not archive.is_file():
            raise ValueError(f"archive is not a regular file: {archive.name}")
        expected_archive_name = f"{mda_prefix}.anv-shaders.mda.tar"
        if archive.name != expected_archive_name:
            raise ValueError(f"MDA archive filename does not exactly match expected prefix/name: {archive.name}")
        archive_size = archive.stat().st_size
        total_archive_bytes += archive_size
        if total_archive_bytes > MAX_ARCHIVE_BYTES:
            raise ValueError("aggregate archive size exceeds 256 MiB")
        verify_tar_termination(archive, archive_size)

        archive_records.append({
            "name": archive.name,
            "size": archive_size,
            "sha256": file_sha256(archive),
        })
        metadata_found = False
        archive_marker_found = False
        archive_summary = None
        archive_uploads = 0
        archive_upload_bytes = 0
        member_prefix = archive.name[:-len(".tar")]
        with tarfile.open(archive, mode="r:") as tar:
            for member in tar:
                total_members += 1
                if total_members > MAX_MEMBERS:
                    raise ValueError("archive member count exceeds the diagnostic bound")
                if member.size < 0:
                    raise ValueError(f"MDA member has a negative declared size: {member.name}")
                if member.size > MAX_UNCOMPRESSED_MEMBER_BYTES:
                    raise ValueError(f"MDA member exceeds the 32 MiB expanded-member limit: {member.name}")
                total_uncompressed_bytes += member.size
                if total_uncompressed_bytes > MAX_UNCOMPRESSED_TOTAL_BYTES:
                    raise ValueError("MDA expanded member data exceeds the 256 MiB total limit")
                if not member.isfile() and member.size != 0:
                    raise ValueError(f"nonregular MDA member declares content bytes: {member.name}")
                if not member.isfile():
                    continue
                if member.name == f"{member_prefix}/mesa.txt":
                    if metadata_found:
                        raise ValueError("duplicate MDA root mesa.txt metadata member")
                    if member.size <= 0 or member.size > 64 * 1024:
                        raise ValueError("invalid MDA mesa.txt metadata member")
                    metadata = tar.extractfile(member)
                    if metadata is None or not metadata.read(64 * 1024 + 1).strip():
                        raise ValueError("empty or unreadable MDA mesa.txt metadata")
                    metadata_found = True
                    continue
                if member.name == f"{member_prefix}/{PATCH_MARKER_MEMBER}":
                    if archive_marker_found:
                        raise ValueError("duplicate 0064 marker archive member")
                    marker_file = tar.extractfile(member)
                    if member.size != len(PATCH_MARKER) or marker_file is None:
                        raise ValueError("invalid 0064 marker archive member")
                    if marker_file.read(len(PATCH_MARKER) + 1) != PATCH_MARKER:
                        raise ValueError("0064 marker contents do not match")
                    marker_found = True
                    archive_marker_found = True
                    continue
                if member.name == f"{member_prefix}/{UPLOAD_SUMMARY_MEMBER}":
                    if archive_summary is not None:
                        raise ValueError("duplicate 0068 upload summary archive member")
                    if member.size == 0 or member.size > 512:
                        raise ValueError("invalid 0068 upload summary member size")
                    summary_file = tar.extractfile(member)
                    if summary_file is None:
                        raise ValueError("cannot read 0068 upload summary member")
                    archive_summary = summary_file.read(513)
                    if len(archive_summary) != member.size:
                        raise ValueError("truncated 0068 upload summary member")
                    continue
                match = UPLOAD_MEMBER.search(member.name)
                if not match:
                    continue
                member_root = member_prefix + "/"
                if not member.name.startswith(member_root):
                    raise ValueError("shader upload member is outside the expected MDA internal directory")
                relative_name = member.name[len(member_root):]
                if "/" in relative_name:
                    raise ValueError("shader upload member must be a direct child of the MDA internal directory")
                if member.size == 0 or member.size > MAX_SHADER_BYTES:
                    raise ValueError(f"invalid shader binary size: {member.name}")
                if member.size != int(match.group(4)):
                    raise ValueError(f"shader binary size disagrees with filename: {member.name}")
                extracted = tar.extractfile(member)
                if extracted is None:
                    raise ValueError(f"cannot read shader binary member: {member.name}")
                payload = extracted.read(MAX_SHADER_BYTES + 1)
                if len(payload) != member.size:
                    raise ValueError(f"truncated shader binary member: {member.name}")
                total_uploads += 1
                total_upload_bytes += len(payload)
                archive_uploads += 1
                archive_upload_bytes += len(payload)
                if total_uploads > MAX_SHADER_UPLOADS_PER_DEVICE:
                    raise ValueError("shader upload count exceeds the 0070 per-device cap")
                if total_upload_bytes > MAX_SHADER_UPLOAD_BYTES_PER_DEVICE:
                    raise ValueError("shader upload bytes exceed the 0064 per-device cap")
                uploads.append({
                    "archive": archive.name,
                    "member": member.name,
                    "evidence_class": "anv_post_relocation_shader_heap_upload_input",
                    "source_hash": match.group(1)[2:].lower(),
                    "stage": match.group(2).lower(),
                    "shader_heap_gpu_va": "0x" + match.group(3).lower(),
                    "declared_byte_size": int(match.group(4)),
                    "byte_size": len(payload),
                    "sha256": hashlib.sha256(payload).hexdigest(),
                })
        if not metadata_found:
            raise ValueError(f"MDA archive lacks expected internal mesa.txt metadata: {archive.name}")
        if archive_uploads and not archive_marker_found:
            raise ValueError(f"MDA archive with shader uploads lacks the 0064 patch marker: {archive.name}")
        if archive_uploads:
            if archive_summary is None:
                raise ValueError(f"MDA archive with uploads lacks the 0068 completion summary: {archive.name}")
            parse_upload_summary(archive_summary, archive_uploads,
                                 archive_upload_bytes, archive.name)
    if not uploads:
        raise ValueError("ANV archive has no raw 0064-marked post-relocation upload members")
    if not marker_found:
        raise ValueError("ANV archive lacks the 0064 patch marker member")
    return archive_records, uploads


def build_record(args):
    checked_label("candidate_id", args.candidate_id)
    checked_label("run_id", args.run_id)
    checked_label("workload", args.workload)
    checked_label("frame_label", args.frame_label)
    for name in ("owner_sha256", "anv_sha256"):
        if not SHA256.fullmatch(getattr(args, name)):
            raise ValueError(f"{name} must be a lowercase SHA-256 digest")
    manifest_path = Path(args.runtime_manifest).resolve(strict=True)
    app_log_path = Path(args.application_log).resolve(strict=True)
    if not manifest_path.is_file() or not app_log_path.is_file():
        raise ValueError("runtime manifest and application log must be regular files")
    if app_log_path.stat().st_size > MAX_APPLICATION_LOG_BYTES:
        raise ValueError("application log exceeds the 64 MiB limit")
    if UPLOAD_ONLY_RUNTIME_MARKER not in app_log_path.read_bytes():
        raise ValueError("application log does not prove 0068 upload-only capture was enabled")
    manifest_entries = read_runtime_manifest(manifest_path)
    verify_manifest_entry(manifest_entries, manifest_path, args.owner_manifest_entry,
                          args.owner_sha256, "owner")
    verify_manifest_entry(manifest_entries, manifest_path, args.anv_manifest_entry,
                          args.anv_sha256, "ANV")
    build_note = verify_anv_build_note(args.anv_build_note, args.anv_sha256)
    if not CAPTURE_PATCH.is_file() or not CAPTURE_PROCEDURE.is_file():
        raise ValueError("capture patch or procedure document is missing from this source tree")

    checked_label("mda_prefix", args.mda_prefix)
    archives, uploads = collect(args.capture_dir, args.mda_prefix)
    return {
        "schema": "renkuos.anv_shader_capture.v1",
        "evidence_class": "indexed ANV post-relocation shader-heap upload input members",
        "candidate_id": args.candidate_id,
        "run_id": args.run_id,
        "workload": args.workload,
        "frame_label": args.frame_label,
        "mda_prefix": args.mda_prefix,
        "owner_runtime_sha256": args.owner_sha256,
        "anv_runtime_sha256": args.anv_sha256,
        "owner_manifest_entry": args.owner_manifest_entry,
        "anv_manifest_entry": args.anv_manifest_entry,
        "runtime_manifest_sha256": file_sha256(manifest_path),
        "application_log_sha256": file_sha256(app_log_path),
        "capture_indexer_sha256": file_sha256(Path(__file__).resolve()),
        "capture_procedure_sha256": file_sha256(CAPTURE_PROCEDURE),
        "anv_capture_patch_sha256": file_sha256(CAPTURE_PATCH),
        "anv_tar_error_patch_sha256": file_sha256(TAR_ERROR_PATCH),
        "anv_build_note_sha256": file_sha256(Path(args.anv_build_note).resolve()),
        "anv_package_sha256": build_note["package"]["sha256"],
        "mesa_patch_series_sha256": build_note["patch_series_sha256"],
        "anv_capture_marker_present": True,
        "upload_capture_summary_present": True,
        "upload_capture_complete": True,
        "archives": archives,
        "shader_uploads": uploads,
        "note": "These bytes are the sequence passed to ANV shader-heap upload. Candidate/run/workload/frame labels and MDA prefix are operator-supplied; owner-read equivalence, execution, and displayed pixels require separate correlation.",
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--capture-dir", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--candidate-id", required=True)
    parser.add_argument("--run-id", required=True)
    parser.add_argument("--workload", required=True)
    parser.add_argument("--frame-label", required=True)
    parser.add_argument("--mda-prefix", required=True,
                        help="operator-supplied MDA_PREFIX; all archive names must begin with it")
    parser.add_argument("--owner-sha256", required=True)
    parser.add_argument("--anv-sha256", required=True)
    parser.add_argument("--owner-manifest-entry", required=True,
                        help="exact path field for the owner SHA-256 entry")
    parser.add_argument("--anv-manifest-entry", required=True,
                        help="exact path field for the ANV SHA-256 entry (normally system/lib/libvulkan_intel.so)")
    parser.add_argument("--runtime-manifest", required=True)
    parser.add_argument("--anv-build-note", required=True)
    parser.add_argument("--application-log", required=True)
    args = parser.parse_args()
    try:
        record = build_record(args)
        output = Path(args.output)
        output.parent.mkdir(parents=True, exist_ok=True)
        encoded = (json.dumps(record, indent=2, sort_keys=True) + "\n").encode()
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
    except (OSError, tarfile.TarError, ValueError) as error:
        print(f"capture index failed: {error}", file=sys.stderr)
        return 1
    print(f"indexed {len(record['shader_uploads'])} ANV shader uploads: {output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
