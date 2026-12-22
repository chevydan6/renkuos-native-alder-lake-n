#!/usr/bin/env python3
"""Hash required graphics runtimes from a pristine candidate filesystem root.

This establishes artifact identity. It does not establish which modules a
running kernel or process actually loaded.
"""

import argparse
import hashlib
import json
import os
import re
import stat
import sys
import tempfile
from pathlib import Path


OWNER_PATH = "system/add-ons/kernel/bus_managers/intel_memory_owner"
ANV_PATH = "system/lib/libvulkan_intel.so"
SCHEMA = "renkuos.candidate_runtime_identity.v1"
SAFE_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9_.+-]{0,127}\Z")


def _check_id(name, value):
    if not SAFE_ID.fullmatch(value):
        raise ValueError(f"{name} must be a 1-128 character safe identifier")


def _inside(path, root):
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def _hash_regular_file(path, label, reject_symlink_components=False):
    path = Path(path)
    if reject_symlink_components:
        for component in (path, *path.parents):
            try:
                mode = component.lstat().st_mode
            except OSError as error:
                raise ValueError(f"{label} is not a regular non-symlink file: {error}") from error
            if stat.S_ISLNK(mode):
                raise ValueError(f"{label} is not a regular non-symlink file")
    try:
        before = path.lstat()
        if not stat.S_ISREG(before.st_mode):
            raise ValueError(f"{label} is not a regular non-symlink file")
        flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0)
        descriptor = os.open(path, flags)
        with os.fdopen(descriptor, "rb") as stream:
            opened = os.fstat(stream.fileno())
            if not stat.S_ISREG(opened.st_mode) or (opened.st_dev, opened.st_ino) != (
                    before.st_dev, before.st_ino):
                raise ValueError(f"{label} changed while opening")
            digest = hashlib.sha256()
            size = 0
            for block in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(block)
                size += len(block)
            after = os.fstat(stream.fileno())
            if (opened.st_dev, opened.st_ino, opened.st_size, opened.st_mtime_ns,
                    opened.st_ctime_ns) != (after.st_dev, after.st_ino, after.st_size,
                    after.st_mtime_ns, after.st_ctime_ns) or size != after.st_size:
                raise ValueError(f"{label} changed while hashing")
            return digest.hexdigest(), size
    except OSError as error:
        raise ValueError(f"{label} is not a regular non-symlink file: {error}") from error


def _atomic_write(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=path.name + ".", dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


def _stage_output(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    descriptor, temporary = tempfile.mkstemp(prefix=path.name + ".", dir=path.parent)
    try:
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
    except Exception:
        if os.path.exists(temporary):
            os.unlink(temporary)
        raise
    return temporary


def _snapshot_output(path):
    path = Path(path)
    try:
        metadata = path.lstat()
    except FileNotFoundError:
        return None
    if not stat.S_ISREG(metadata.st_mode):
        raise ValueError(f"output is not a regular non-symlink file: {path}")
    return path.read_bytes(), stat.S_IMODE(metadata.st_mode)


def _restore_output(path, snapshot):
    path = Path(path)
    if snapshot is None:
        try:
            path.unlink()
        except FileNotFoundError:
            pass
        return
    data, mode = snapshot
    _atomic_write(path, data)
    os.chmod(path, mode)


def _publish_output_pair(manifest_path, manifest_data, record_path, record_data):
    paths = (Path(manifest_path), Path(record_path))
    snapshots = tuple(_snapshot_output(path) for path in paths)
    staged = []
    try:
        staged.append(_stage_output(paths[0], manifest_data))
        staged.append(_stage_output(paths[1], record_data))
        os.replace(staged[0], paths[0])
        os.replace(staged[1], paths[1])
    except Exception as error:
        rollback_errors = []
        for path, snapshot in reversed(tuple(zip(paths, snapshots))):
            try:
                _restore_output(path, snapshot)
            except OSError as rollback_error:
                rollback_errors.append(str(rollback_error))
        if rollback_errors:
            raise RuntimeError(
                "output publication failed and rollback was incomplete: "
                + "; ".join(rollback_errors)) from error
        raise
    finally:
        for temporary in staged:
            if os.path.exists(temporary):
                os.unlink(temporary)


def create_manifest(candidate_root, manifest_output, record_output,
                    candidate_id, source_revision, build_id,
                    verify_owner_file=None, verify_anv_file=None):
    for label, value in (("candidate_id", candidate_id),
                         ("source_revision", source_revision),
                         ("build_id", build_id)):
        _check_id(label, value)

    root = Path(candidate_root).resolve(strict=True)
    if not root.is_dir():
        raise ValueError("candidate root must be a directory")
    manifest_path = Path(manifest_output).resolve()
    record_path = Path(record_output).resolve()
    if manifest_path == record_path:
        raise ValueError("manifest and identity record outputs must be distinct")
    if _inside(manifest_path, root) or _inside(record_path, root):
        raise ValueError("manifest outputs must be outside the candidate root")

    artifacts = []
    for relative_path in sorted((OWNER_PATH, ANV_PATH)):
        file_path = root / relative_path
        digest, size = _hash_regular_file(file_path, relative_path,
                                          reject_symlink_components=True)
        artifacts.append({"path": relative_path, "sha256": digest, "size": size})

    artifact_by_path = {artifact["path"]: artifact for artifact in artifacts}
    readbacks = {}
    for key, path, relative_path, label in (
            ("owner_module", verify_owner_file, OWNER_PATH, "owner package readback"),
            ("anv_library", verify_anv_file, ANV_PATH, "ANV package readback")):
        if path is None:
            readbacks[key] = {"checked": False, "matches": False}
            continue
        digest, size = _hash_regular_file(path, label,
                                          reject_symlink_components=True)
        artifact = artifact_by_path[relative_path]
        if digest != artifact["sha256"] or size != artifact["size"]:
            raise ValueError(f"{label} hash mismatch")
        readbacks[key] = {"checked": True, "matches": True, "sha256": digest,
                          "size": size}

    manifest_data = "".join(
        f"{artifact['sha256']}  {artifact['path']}\n" for artifact in artifacts
    ).encode("ascii")
    manifest_digest = hashlib.sha256(manifest_data).hexdigest()
    record = {
        "schema": SCHEMA,
        "evidence_class": "candidate filesystem artifact identity",
        "candidate_id": candidate_id,
        "source_revision": source_revision,
        "build_id": build_id,
        "runtime_manifest_sha256": manifest_digest,
        "artifacts": artifacts,
        "package_readbacks": readbacks,
        "identity_labels_operator_supplied": True,
        "runtime_load_verified": False,
        "note": "Candidate/source/build labels are caller supplied. Artifact hashes do not prove that the kernel or process loaded these bytes.",
    }
    record_data = (json.dumps(record, indent=2, sort_keys=True) + "\n").encode("utf-8")

    _publish_output_pair(manifest_path, manifest_data, record_path, record_data)
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--candidate-root", required=True)
    parser.add_argument("--manifest-output", required=True)
    parser.add_argument("--record-output", required=True)
    parser.add_argument("--candidate-id", required=True)
    parser.add_argument("--source-revision", required=True)
    parser.add_argument("--build-id", required=True)
    parser.add_argument("--verify-owner-file",
                        help="optional owner module extracted from package/image")
    parser.add_argument("--verify-anv-file",
                        help="optional libvulkan_intel.so extracted from package/image")
    args = parser.parse_args()
    try:
        record = create_manifest(
            args.candidate_root, args.manifest_output, args.record_output,
            args.candidate_id, args.source_revision, args.build_id,
            args.verify_owner_file, args.verify_anv_file)
    except (OSError, RuntimeError, ValueError) as error:
        print(f"candidate runtime manifest failed: {error}", file=sys.stderr)
        return 1
    print(f"wrote {len(record['artifacts'])} runtime artifact identities")
    return 0


if __name__ == "__main__":
    sys.exit(main())
