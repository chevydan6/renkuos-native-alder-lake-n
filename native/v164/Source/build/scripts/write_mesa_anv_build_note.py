#!/usr/bin/env python3
# SPDX-License-Identifier: MIT

"""Write deterministic Mesa ANV package provenance metadata."""

import argparse
import ast
import hashlib
import json
import os
import subprocess
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
PATCH_DIR = ROOT / "3rdparty/mesa/patches/mesa-26.3.0"
MESA_SOURCE_SHA256 = "91d729aa68bb89e4ec857841300bbe922bcb3e52b1f97566ca83930d3b28343a"
REQUIRED_MARKERS = (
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
    "RENKUOS_ANV_PATCH_0073_BATCH_COUNT",
    "RENKUOS_ANV_PATCH_0074_LINEAR_PRIMARY",
    "RENKUOS_ANV_PATCH_0075_TRANSFER_TRACE",
    "RENKUOS_ANV_PATCH_0076_FRAME_STATE",
    "RENKUOS_ANV_PATCH_0077_MESH_STATE",
    "RENKUOS_ANV_PATCH_0080_SUBMISSION_DIAGNOSTICS",
    "RENKUOS_ANV_PATCH_0081_BOUNDED_PRIMARY",
    "RENKUOS_ANV_PATCH_0082_VERTEX_CONSTANT_SELECT",
    "RENKUOS_ANV_PATCH_0083_DWORD_PAIRS",
    "RENKUOS_ANV_PATCH_0084_BOUNDED_FRAME_EXTENTS",
    "RENKUOS_ANV_PATCH_0085_FRAME_ATTACHMENT_TILING",
)
# Debug and trace patches that a shipping series may leave out. Their markers
# are required only while the patch file is in PATCH_DIR.
OPTIONAL_PATCHES = {
    "RENKUOS_ANV_PATCH_0064_SHADER_UPLOAD": "0064-anv-renkuos-capture-uploaded-shader-code.patch",
    "RENKUOS_ANV_PATCH_0065_MDA_WRITE_ERRORS": "0065-anv-mda-propagate-tar-write-errors.patch",
    "RENKUOS_ANV_PATCH_0067_EXPLICIT_MDA_DIR": "0067-mda-fail-closed-explicit-output-dir.patch",
    "RENKUOS_ANV_PATCH_0068_UPLOAD_ONLY_CAPTURE": "0068-anv-opt-in-raw-upload-only-capture.patch",
    "RENKUOS_ANV_PATCH_0070_INTERNAL_FS_UPLOAD": "0070-anv-capture-blorp-internal-shader-uploads.patch",
    "RENKUOS_ANV_PATCH_0073_BATCH_COUNT": "0073-anv-trace-rejected-batch-count.patch",
    "RENKUOS_ANV_PATCH_0075_TRANSFER_TRACE": "0075-anv-transfer-trace.patch",
    "RENKUOS_ANV_PATCH_0076_FRAME_STATE": "0076-anv-frame-state.patch",
    "RENKUOS_ANV_PATCH_0077_MESH_STATE": "0077-anv-mesh-state.patch",
    "RENKUOS_ANV_PATCH_0080_SUBMISSION_DIAGNOSTICS": "0080-anv-submission-diagnostics.patch",
}


def required_markers():
    return tuple(marker for marker in REQUIRED_MARKERS
                 if marker not in OPTIONAL_PATCHES
                 or (PATCH_DIR / OPTIONAL_PATCHES[marker]).is_file())


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def missing_markers(path):
    markers = required_markers()
    wanted = {marker: marker.encode() for marker in markers}
    found = set()
    suffix = b""
    overlap = max(len(marker) for marker in wanted.values()) - 1
    with open(path, "rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            data = suffix + block
            found.update(marker for marker, encoded in wanted.items() if encoded in data)
            suffix = data[-overlap:] if overlap else b""
    return [marker for marker in markers if marker not in found]


def patch_records():
    patches = sorted(PATCH_DIR.glob("[0-9][0-9][0-9][0-9]-*.patch"))
    by_name = {path.name: path for path in patches}
    required = (
        "0032-anv-renkuos-preserve-vma-on-bind-failure.patch",
        "0064-anv-renkuos-capture-uploaded-shader-code.patch",
        "0065-anv-mda-propagate-tar-write-errors.patch",
        "0066-anv-renkuos-private-rcs-gating.patch",
        "0067-mda-fail-closed-explicit-output-dir.patch",
        "0068-anv-opt-in-raw-upload-only-capture.patch",
        "0069-anv-restore-private-render-transport.patch",
        "0070-anv-capture-blorp-internal-shader-uploads.patch",
        "0071-renkuos-bounded-present-timing.patch",
        "0072-renkuos-retrace-publication.patch",
        "0073-anv-trace-rejected-batch-count.patch",
        "0074-anv-linear-primary.patch",
        "0075-anv-transfer-trace.patch",
        "0076-anv-frame-state.patch",
        "0077-anv-mesh-state.patch",
        "0080-anv-submission-diagnostics.patch",
        "0081-anv-bounded-primary.patch",
        "0082-anv-vertex-constant-select.patch",
        "0083-anv-dword-pairs.patch",
        "0084-wsi-bounded-frame-extents.patch",
        "0085-anv-frame-attachment-tiling.patch",
    )
    optional = set(OPTIONAL_PATCHES.values())
    missing = [name for name in required if name not in by_name and name not in optional]
    if missing:
        raise ValueError("required Mesa ANV patches are missing: " + ", ".join(missing))
    records = [{"name": path.name, "sha256": sha256_file(path)} for path in patches]
    digest = hashlib.sha256()
    for record in records:
        digest.update(record["name"].encode("utf-8") + b"\0")
        digest.update(bytes.fromhex(record["sha256"]))
    return records, digest.hexdigest()


def build_directory_for_library(library):
    for parent in Path(library).resolve().parents:
        if (parent / "build.ninja").is_file():
            return parent
    return None


def build_provenance(build_dir, library):
    build_dir = Path(build_dir).resolve(strict=True)
    library = Path(library).resolve(strict=True)
    required = (
        "build.ninja",
        "compile_commands.json",
        "meson-info/intro-compilers.json",
        "meson-info/intro-buildoptions.json",
        "meson-private/cmd_line.txt",
    )
    file_records = {}
    for name in required:
        path = build_dir / name
        if not path.is_file():
            raise ValueError(f"Meson build provenance is incomplete: missing {name}")
        file_records[name] = {"sha256": sha256_file(path), "size": path.stat().st_size}

    compilers_path = build_dir / "meson-info/intro-compilers.json"
    compilers = json.loads(compilers_path.read_text(encoding="utf-8"))
    host_compilers = compilers.get("host", {})
    toolchain = {}
    for language in ("c", "cpp"):
        compiler = host_compilers.get(language)
        if not isinstance(compiler, dict):
            raise ValueError(f"Meson build provenance lacks host {language} compiler")
        executable = compiler.get("exelist")
        if not isinstance(executable, list) or not executable:
            raise ValueError(f"Meson host {language} compiler has no executable")
        executable_path = Path(executable[0]).resolve(strict=True)
        toolchain[language] = {
            "id": compiler.get("id"),
            "version": compiler.get("full_version", compiler.get("version")),
            "executable": str(executable_path),
            "executable_sha256": sha256_file(executable_path),
        }

    cmd_line = (build_dir / "meson-private/cmd_line.txt").read_text(encoding="utf-8")
    cross_line = next((line for line in cmd_line.splitlines()
                       if line.startswith("cross_file = ")), None)
    cross_file_record = None
    if cross_line is not None:
        try:
            cross_files = ast.literal_eval(cross_line.split("=", 1)[1].strip())
        except (SyntaxError, ValueError) as error:
            raise ValueError("Meson cross_file setting is malformed") from error
        if not isinstance(cross_files, list) or len(cross_files) != 1:
            raise ValueError("Meson build provenance requires zero or one cross file")
        cross_file = Path(cross_files[0]).resolve(strict=True)
        cross_file_record = {
            "path": str(cross_file),
            "sha256": sha256_file(cross_file),
            "size": cross_file.stat().st_size,
        }

    compile_commands = json.loads(
        (build_dir / "compile_commands.json").read_text(encoding="utf-8"))
    anv_compile_commands = []
    for command in compile_commands:
        output = command.get("output", "")
        if "libvulkan_intel.so.p/" in output:
            anv_compile_commands.append({
                "directory": command["directory"],
                "file": command["file"],
                "output": output,
                "command": command["command"],
            })
    if not anv_compile_commands:
        raise ValueError("Meson compile database has no libvulkan_intel.so compile commands")

    ninja_lines = (build_dir / "build.ninja").read_text(encoding="utf-8").splitlines()
    link_rule = []
    target_prefix = "build src/intel/vulkan/libvulkan_intel.so: "
    for index, line in enumerate(ninja_lines):
        if line.startswith(target_prefix):
            link_rule = [line]
            for following in ninja_lines[index + 1:]:
                if not following or following.startswith("build "):
                    break
                link_rule.append(following)
            break
    if not link_rule or not any(line.startswith(" LINK_ARGS = ") for line in link_rule):
        raise ValueError("Meson Ninja file lacks the ANV DSO linker argument rule")

    built_library = build_dir / "src/intel/vulkan/libvulkan_intel.so"
    if not built_library.is_file():
        raise ValueError("Meson build directory does not contain the ANV target DSO")
    built_library_sha = sha256_file(built_library)
    supplied_library_sha = sha256_file(library)
    if built_library_sha != supplied_library_sha:
        raise ValueError("specified ANV library differs from the DSO in the Meson build directory")

    return {
        "build_directory": str(build_dir),
        "build_system": "meson+ninja",
        "files": file_records,
        "host_toolchain": toolchain,
        "cross_file": cross_file_record,
        "anv_compile_commands": anv_compile_commands,
        "anv_link_rule": link_rule,
        "meson_target_library_sha256": built_library_sha,
    }


def build_note(library, package=None, source_archive=None, package_tool="package",
               build_dir=None):
    library = Path(library).resolve(strict=True)
    if not library.is_file():
        raise ValueError("ANV library must be a regular file")
    library_sha = sha256_file(library)
    missing = missing_markers(library)
    if missing:
        raise ValueError("ANV library lacks required markers: " + ", ".join(missing))

    package_record = None
    package_library_sha = None
    if package is not None:
        package = Path(package).resolve(strict=True)
        if not package.is_file():
            raise ValueError("package must be a regular file")
        with tempfile.TemporaryDirectory(prefix="mesa-anv-note-extract-") as extract_dir:
            try:
                subprocess.run([
                    package_tool, "extract", "-C", extract_dir, str(package),
                    "lib/libvulkan_intel.so",
                ], check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            except subprocess.CalledProcessError as error:
                raise ValueError("could not extract ANV library from package") from error
            extracted_library = Path(extract_dir) / "lib/libvulkan_intel.so"
            if not extracted_library.is_file():
                raise ValueError("package does not contain lib/libvulkan_intel.so")
            package_library_sha = sha256_file(extracted_library)
        if package_library_sha != library_sha:
            raise ValueError("ANV library extracted from package differs from validated input")
        package_record = {
            "sha256": sha256_file(package),
            "size": package.stat().st_size,
            "anv_library_sha256": package_library_sha,
        }

    observed_source_sha = None
    if source_archive is not None:
        source_archive = Path(source_archive).resolve(strict=True)
        observed_source_sha = sha256_file(source_archive)
        if observed_source_sha != MESA_SOURCE_SHA256:
            raise ValueError("Mesa source archive SHA-256 differs from the pinned 26.3.0 source")

    if build_dir is None:
        build_dir = build_directory_for_library(library)
    build_record = build_provenance(build_dir, library) if build_dir is not None else None

    patches, patch_series_sha = patch_records()
    return {
        "schema": "renkuos.mesa_anv_build_note.v1",
        "mesa_version": "26.3.0",
        "mesa_source_archive_sha256_expected": MESA_SOURCE_SHA256,
        "mesa_source_archive_sha256_observed": observed_source_sha,
        "mesa_source_archive_observed": observed_source_sha is not None,
        "build_provenance": build_record,
        "patch_series": patches,
        "patch_series_sha256": patch_series_sha,
        "required_binary_markers": [
            {"value": marker, "sha256": hashlib.sha256(marker.encode()).hexdigest()}
            for marker in required_markers()
        ],
        "capture_runtime_default": "disabled; ANV_DEBUG=shader-dump is required; RENKUOS_ANV_UPLOAD_CAPTURE_ONLY=1 suppresses assembly dumps",
        "anv_library_sha256": library_sha,
        "anv_library_size": library.stat().st_size,
        "package": package_record,
        "package_staged_library_sha256": package_library_sha,
        "package_stage_matches_validated_library": package_library_sha == library_sha,
        "source_date_epoch": int(os.environ.get("SOURCE_DATE_EPOCH", "1794652072")),
    }


def write_note(record, output):
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    data = (json.dumps(record, indent=2, sort_keys=True) + "\n").encode("utf-8")
    fd, temporary = tempfile.mkstemp(prefix=output.name + ".", dir=output.parent)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, output)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--library", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--package")
    parser.add_argument("--package-tool", default=os.environ.get("HAIKU_PACKAGE_TOOL", "package"))
    parser.add_argument("--source-archive")
    parser.add_argument("--build-dir", help="Meson build directory containing the library")
    args = parser.parse_args()
    try:
        record = build_note(args.library, args.package, args.source_archive,
                            args.package_tool, args.build_dir)
        write_note(record, args.output)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    print(f"wrote Mesa ANV build note: {args.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
