#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Guard the production two-pass plan/build dispatch in NativeBufferObjects."""

from pathlib import Path
import re
import sys


def function_body(source: str, name: str) -> str:
    match = re.search(r"\b" + re.escape(name) + r"\s*\([^;]*?\)\s*\n\{", source)
    if match is None:
        raise AssertionError(f"function {name} not found")
    start = source.find("{", match.start())
    depth = 0
    for index in range(start, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[start + 1 : index]
    raise AssertionError(f"function {name} has unbalanced braces")


def main() -> int:
    source_path = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(
        "src/add-ons/kernel/bus_managers/intel_memory_owner/NativeBufferObjects.inc"
    )
    source = source_path.read_text(encoding="utf-8")
    body = function_body(source, "RenderQueuePrepareStagedImage")

    planner = re.search(r"const\s+auto\s+planned\s*=\s*(.*?);", body, re.S)
    if planner is None or "preflight.staged.twoPass" not in planner[1]:
        raise AssertionError("staged planner lacks explicit two-pass dispatch")
    if "PlanStagedTwoPassDraw" not in planner[1]:
        raise AssertionError("two-pass planner branch does not call PlanStagedTwoPassDraw")
    if "PlanStagedDraw" not in planner[1]:
        raise AssertionError("single-pass planner branch no longer calls PlanStagedDraw")

    builder = re.search(r"const\s+auto\s+built\s*=\s*(.*?);", body, re.S)
    if builder is None or "preflight.staged.twoPass" not in builder[1]:
        raise AssertionError("owner-image builder lacks explicit two-pass dispatch")
    if "BuildStagedTwoPassDraw" not in builder[1]:
        raise AssertionError("two-pass builder branch does not call BuildStagedTwoPassDraw")
    if "BuildStagedDraw" not in builder[1]:
        raise AssertionError("single-pass builder branch no longer calls BuildStagedDraw")

    snapshot_guards = list(re.finditer(
        r"if\s*\((?P<condition>[^;{}]*GetSnapshot\([^;{}]*\)[^;{}]*)\)\s*return\s+false\s*;",
        body,
        re.S,
    ))
    if len(snapshot_guards) != 1:
        raise AssertionError("expected one fail-closed GetSnapshot guard")
    snapshot_guard = snapshot_guards[0]
    condition = snapshot_guard["condition"]
    if "frozenBytes != commandBytes" not in condition:
        raise AssertionError("GetSnapshot guard does not require an exact command byte count")
    if snapshot_guard.start() >= builder.start():
        raise AssertionError("snapshot failure can reach a staged image builder")
    if "BuildStagedTwoPassDraw((const uint32*)frozen" not in body:
        raise AssertionError("two-pass builder is not sourced from the frozen snapshot")
    if "BuildStagedDraw((const uint32*)frozen" not in body:
        raise AssertionError("single-pass builder is not sourced from the frozen snapshot")

    print("two-pass production planner, snapshot guard and builder dispatch verified")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, OSError) as error:
        print(f"two-pass production wiring check failed: {error}", file=sys.stderr)
        raise SystemExit(1)
