#!/usr/bin/env python3
"""Host-only safety and scenario tests for n100_renkumark_suite.sh.

The guest probe is copied to a temporary tree with every guest filesystem
path redirected there. Guest sleep, sync, timeout, and shutdown are mocked;
no device, guest OS, or physical hardware is accessed.
"""

from __future__ import annotations

import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


SUITE = Path(__file__).with_name("n100_renkumark_suite.sh")
# From the RenkuOS base tree; the overlay alone doesn't contain it.
KERNEL_SETTINGS = SUITE.parents[6] / "data/settings/kernel/drivers/kernel"


class RenkuMarkSuiteTest(unittest.TestCase):
    def setUp(self) -> None:
        self.temp = tempfile.TemporaryDirectory(prefix="rm-suite-test-")
        self.root = Path(self.temp.name)
        self.guest = self.root / "guest"
        self.boot = self.guest / "boot"
        self.bin = self.boot / "system" / "bin"
        self.log_dir = self.guest / "var" / "log"
        self.log_dir.mkdir(parents=True)
        self.ram = self.guest / "var/shared_memory"
        self.ram.mkdir()
        self.bin.mkdir(parents=True)
        (self.log_dir / "syslog").write_text("mock guest syslog\n")
        (self.log_dir / "syslog.1").write_text("mock rotated syslog\n")
        (self.boot / "home" / "v73-app").mkdir(parents=True)
        (self.boot / "home" / "v73-app" / "renkumark").write_text(
            "#!/bin/sh\nexit 0\n"
        )
        (self.boot / "home" / "v73-app" / "renkumark").chmod(0o755)
        self.receipts = self.boot / "home" / "v91-session-receipts.sh"
        self.receipts.write_text(self._receipt_stub())
        self.receipts.chmod(0o755)
        (self.boot / "home" / "v91-depth-witness").write_text(
            "#!/bin/sh\nexit 0\n"
        )
        (self.boot / "home" / "v91-depth-witness").chmod(0o755)
        self._install_mocks()
        self.mock_log = self.root / "mock.log"
        self.patched_script = self.root / "suite.sh"
        self._make_runtime_manifest()
        source = SUITE.read_text()
        source = source.replace("/boot", str(self.boot))
        source = source.replace("/var/log", str(self.log_dir))
        source = source.replace("/var/shared_memory", str(self.ram))
        self.assertFalse(
            re.search(r"(?<![A-Za-z0-9_.-])/(?:boot|var/log)(?:/|\b)", source),
            "suite still contains an unredirected guest filesystem path",
        )
        self.patched_script.write_text(source)
        self.patched_script.chmod(0o755)

    def tearDown(self) -> None:
        self.temp.cleanup()

    def _make_runtime_manifest(self) -> None:
        runtime_dir = self.boot / "system" / "runtime-test"
        runtime_dir.mkdir(parents=True)
        lines = []
        for index in range(247):
            relative = f"system/runtime-test/file-{index:03d}.bin"
            payload = f"runtime-entry-{index}\n".encode()
            path = self.boot / relative
            path.write_bytes(payload)
            lines.append(f"{hashlib.sha256(payload).hexdigest()}  {relative}")
        manifest = self.boot / "home" / "v91-runtime.sha256"
        manifest.parent.mkdir(parents=True, exist_ok=True)
        manifest.write_text("\n".join(lines) + "\n")

    @staticmethod
    def _script(path: Path, body: str) -> None:
        path.write_text("#!/bin/sh\n" + body)
        path.chmod(0o755)

    def _install_mocks(self) -> None:
        self._script(self.bin / "vmstat", "echo 'free memory: 123456789'\n")
        self._script(self.bin / "system_time", "echo 123456\n")
        self._script(self.bin / "df", "echo 'File System: bfs'\n")
        self._script(self.bin / "sha256sum",
                     'echo "hash $*" >> "$CODEX_MOCK_LOG"\nexec /bin/sha256sum "$@"\n')
        self._script(
            self.bin / "sleep",
            'printf "sleep %s\\n" "$*" >> "$CODEX_MOCK_LOG"\nexit 0\n',
        )
        self._script(
            self.bin / "sync",
            'printf "sync\\n" >> "$CODEX_MOCK_LOG"\nexit 0\n',
        )
        self._script(
            self.bin / "shutdown",
            'printf "shutdown\\n" >> "$CODEX_MOCK_LOG"\nexit 0\n',
        )
        self._script(
            self.bin / "timeout",
            'printf "timeout %s\\n" "$*" >> "$CODEX_MOCK_LOG"\n'
            'case "$1" in 90|660) ;; *) exit 99 ;; esac\n'
            'shift\nexec "$@"\n',
        )

    @staticmethod
    def _receipt_stub() -> str:
        return """#!/bin/sh
mode=$1
root=$2
label=$3
shift 3
if [ "$mode" = run ]; then
    [ "${RENKUOS_ANV_UPLOAD_CAPTURE_ONLY:-}" = 1 ] || exit 97
    [ "${GRANITE_DEFAULT_CACHE_DIRECTORY:-}" = "$root/granite-cache/$label" ] || exit 96
    [ -d "$GRANITE_DEFAULT_CACHE_DIRECTORY" ] || exit 95
    (set -C; echo "$label" > "$GRANITE_DEFAULT_CACHE_DIRECTORY/test-write") || exit 94
    row="RUN $label"
    for arg in "$@"; do row="$row [$arg]"; done
    printf '%s\\n' "$row" >> "$CODEX_MOCK_LOG"
    if [ "${NO_ARCHIVE_FOR:-}" != "$label" ]; then
        mkdir -p "$MDA_OUTPUT_DIR"
        printf 'mock shader archive for %s\\n' "$label" > \
            "$MDA_OUTPUT_DIR/$MDA_PREFIX.anv-shaders.mda.tar"
    fi
    if [ "$label" = RM001-sustained ]; then
        if [ "$EARLY_EXIT" = 1 ]; then exit 17; fi
        while ! test -f "$TEST_RAM"/renkumark.*/sampled; do /bin/sleep 0.01; done
        echo CHILD_DONE >> "$CODEX_MOCK_LOG"
    fi
elif [ "$mode" = stage ]; then
    [ "$label" = sustained-start ] || exit 88
    case "$root" in "$TEST_RAM"/renkumark.*) ;; *) exit 89;; esac
    echo "STAGE $label" >> "$CODEX_MOCK_LOG"
    mkdir -p "$root/session-lifecycle/$label"
    echo token > "$root/session-lifecycle/$label/capture.token"
    echo logs > "$root/session-lifecycle/$label/syslog"
elif [ "$mode" = capture ]; then
    printf 'CAPTURE %s\\n' "$label" >> "$CODEX_MOCK_LOG"
else
    printf 'UNEXPECTED_RECEIPT_MODE %s\\n' "$mode" >> "$CODEX_MOCK_LOG"
    exit 98
fi
exit 0
"""

    def _run_suite(self, *, corrupt_runtime: bool = False, early_exit: bool = False,
                   missing_archive_for: str | None = None) -> subprocess.CompletedProcess[str]:
        if corrupt_runtime:
            (self.boot / "system/runtime-test/file-000.bin").write_text("corrupt\n")
        env = os.environ.copy()
        env["RENKUMARK_WORKER_PLACEMENT"] = "1"
        env["CODEX_MOCK_LOG"] = str(self.mock_log)
        env["TEST_RAM"] = str(self.ram)
        env["EARLY_EXIT"] = str(int(early_exit))
        if missing_archive_for is not None:
            env["NO_ARCHIVE_FOR"] = missing_archive_for
        else:
            env.pop("NO_ARCHIVE_FOR", None)
        return subprocess.run(
            ["/bin/sh", str(self.patched_script)],
            cwd=self.root,
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=30,
            check=False,
        )

    def _mock_lines(self) -> list[str]:
        return self.mock_log.read_text().splitlines() if self.mock_log.exists() else []

    def test_valid_247_entry_manifest_runs_full_suite_and_mocks_guest_ops(self) -> None:
        result = self._run_suite()
        self.assertEqual(result.returncode, 0, result.stdout)
        lines = self._mock_lines()
        self.assertEqual(sum(line.startswith("RUN ") for line in lines), 16)
        timeout_lines = [line for line in lines if line.startswith("timeout ")]
        self.assertEqual(len(timeout_lines), 16)
        self.assertEqual(sum(line.startswith("timeout 90 ") for line in timeout_lines), 15)
        self.assertEqual(sum(line.startswith("timeout 660 ") for line in timeout_lines), 1)
        self.assertIn("sleep 55", lines)
        self.assertIn("sleep 3", lines)
        self.assertIn("sleep 5", lines)
        self.assertGreater(lines.count("sync"), 1)
        self.assertEqual(lines.count("shutdown"), 1)
        self.assertTrue((self.boot / "home/v91-results/runtime-manifest.sha256").is_file())
        probe = (self.boot / "home/v91-results/probe.log").read_text()
        self.assertIn("WORKLOAD_FAILURES 0", probe)
        self.assertIn("RUN_MODE qualification+sustained", probe)

    def _add_transition(self, fail=False, fail_final_resume=False):
        relative = "home/n100_lifecycle_transition"
        path = self.boot / relative
        self._script(path, 'echo "TRANSITION $1" >> "$CODEX_MOCK_LOG"\n'
                     + ('if [ "$1" = resume ] && grep -q "^CAPTURE after-resume-close$" "$CODEX_MOCK_LOG"; '
                        'then exit 17; fi\n' if fail_final_resume else "")
                     + ("exit 1\n" if fail else "exit 0\n"))
        with (self.boot / "home/v91-runtime.sha256").open("a") as stream:
            stream.write(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {relative}\n")

    def _add_private_settings(self, altered=False):
        if not KERNEL_SETTINGS.is_file():
            self.skipTest("missing reconstructed source fixture data/settings/kernel/drivers/kernel")
        relative = "home/config/settings/kernel/drivers/kernel"
        settings = self.boot / relative
        settings.parent.mkdir(parents=True)
        template = KERNEL_SETTINGS.read_bytes()
        payload = template.replace(b"#serial_debug_output false", b"serial_debug_output false")
        if altered:
            payload += b"syslog_debug_output false\n"
        settings.write_bytes(payload)
        with (self.boot / "home/v91-runtime.sha256").open("a") as stream:
            stream.write(f"{hashlib.sha256(payload).hexdigest()}  {relative}\n")
        return settings

    def _prepare_placement(self):
        self._add_transition()
        self._add_private_settings()
        actual = hashlib.sha256((self.boot / "home/v73-app/renkumark").read_bytes()).hexdigest()
        manifest = self.boot / "home/v91-runtime.sha256"
        lines = manifest.read_text().splitlines()
        lines[1] = f"{actual}  home/v73-app/renkumark"
        manifest.write_text("\n".join(lines) + "\n")
        self.patched_script.write_text(self.patched_script.read_text().replace(
            "49369391f2144bbbc33189bb37870dad5e4a72c5b409222ca4cf05adaed7bab0", actual))
        self.receipts.write_text(self._receipt_stub().replace('row="RUN $label"',
            'echo "PLACEMENT $label ${RENKUMARK_WORKER_PLACEMENT-unset}" >> "$CODEX_MOCK_LOG"\n'
            '    row="RUN $label"'))

    def test_private_worker_placement_is_bound_to_app_and_excludes_witness(self):
        self._prepare_placement()
        self._check_placement()

    def _check_placement(self):
        self.assertEqual(self._run_suite().returncode, 0)
        rows = [line.split() for line in self._mock_lines() if line.startswith("PLACEMENT ")]
        self.assertEqual(len(rows), 17)
        self.assertEqual([r[1] for r in rows if r[2] == 'unset'], ["RM003-witness"])
        self.assertEqual(sum(r[2] == '3' for r in rows), 16)

    def _prepare_accelerant(self):
        self._prepare_placement()
        relative = "system/add-ons/accelerants/intel_extreme.accelerant"
        path = self.boot / relative
        path.parent.mkdir(parents=True)
        self._script(path, "exit 1")
        with (self.boot / "home/v91-runtime.sha256").open("a") as stream:
            stream.write(f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {relative}\n")
        return path

    def test_250_runs_control_after_resume(self):
        self._prepare_accelerant()
        self._check_placement()
        self.assertIn("TRANSITION resume", self._mock_lines())

    def test_250_rejects_corrupt_accelerant(self):
        self._prepare_accelerant().write_bytes(b"wrong")
        self.assertNotEqual(self._run_suite().returncode, 0)
        self.assertFalse(any(r.startswith("RUN ") for r in self._mock_lines()))

    def test_250_rejects_reordered_accelerant(self):
        self._prepare_accelerant()
        manifest = self.boot / "home/v91-runtime.sha256"
        lines = manifest.read_text().splitlines()
        lines[0], lines[-1] = lines[-1], lines[0]
        manifest.write_text("\n".join(lines) + "\n")
        self.assertNotEqual(self._run_suite().returncode, 0)

    def test_phased_wsi_is_limited_to_the_private_non_clone_profile(self):
        self._prepare_placement()
        self.receipts.write_text(self._receipt_stub().replace('row="RUN $label"',
            'test "$RENKUOS_WSI_PHASE" = 1 || exit 79\n    row="RUN $label"'))
        self.assertEqual(self._run_suite().returncode, 0)
        self.assertEqual(sum(l.startswith("RUN ") for l in self._mock_lines()), 17)

    def test_standard_image_clears_inherited_worker_setting(self):
        self._add_transition()
        self._add_private_settings()
        self.receipts.write_text(self._receipt_stub().replace('row="RUN $label"',
            'test -z "${RENKUMARK_WORKER_PLACEMENT+x}${RENKUOS_WSI_PHASE+x}" || exit 79\n    row="RUN $label"'))
        self.assertEqual(self._run_suite().returncode, 0)

    def test_private_249_checks_installed_bytes_and_preserves_transition(self):
        self._add_transition()
        settings = self._add_private_settings()
        self.assertEqual(self._run_suite().returncode, 0)
        probe = (self.boot / "home/v91-results/probe.log").read_text()
        self.assertIn(f"{settings.relative_to(self.boot)}: OK", probe.splitlines())
        lines = self._mock_lines()
        self.assertEqual(sum(line.startswith("RUN ") for line in lines), 17)
        post = [line for line in lines if line.startswith("RUN RM001-post-resume ")]
        self.assertEqual(len(post), 1)
        self.assertIn("[./renkumark] [--test] [RM001] [--capture-frame] [30]", post[0])
        self.assertNotIn("--duration-seconds", post[0])
        self.assertEqual([s for s in lines if s.startswith(("TRANSITION ", "CAPTURE ", "RUN RM001-post-resume "))],
                         ["CAPTURE after-final-close", "TRANSITION quiesce", "TRANSITION resume",
                          "CAPTURE after-quiescence", post[0], "CAPTURE after-resume-close",
                          "TRANSITION quiesce", "TRANSITION resume", "CAPTURE after-resume-quiescence"])
        root = self.boot / "home/v91-results"
        for action in ("quiesce", "resume", "quiesce-final", "resume-final"):
            self.assertTrue((root / (action + ".log")).is_file())
        self.assertEqual((root / "RM001-post-resume.status").read_text().strip(), "0")
        self.assertIn("LIFECYCLE final quiesce+resume succeeded", probe)

    def test_post_resume_requires_successful_first_resume(self):
        self._add_transition(fail=True)
        self._add_private_settings()
        self.assertNotEqual(self._run_suite().returncode, 0)
        self.assertFalse(any(s.startswith("RUN RM001-post-resume ") for s in self._mock_lines()))

    def test_post_resume_blocked_by_missing_before_receipt(self):
        self._add_transition()
        self._add_private_settings()
        self.receipts.write_text(self._receipt_stub().replace(
            'elif [ "$mode" = capture ]; then',
            'elif [ "$mode" = capture ]; then\n    [ "$label" != after-quiescence ] || exit 17'))
        self.assertNotEqual(self._run_suite().returncode, 0)
        self.assertFalse(any(s.startswith("RUN RM001-post-resume ") for s in self._mock_lines()))

    def test_post_resume_failure_keeps_logs_and_blocks_final_transition(self):
        self._add_transition()
        self._add_private_settings()
        self.assertNotEqual(self._run_suite(missing_archive_for="RM001-post-resume").returncode, 0)
        lines = self._mock_lines()
        self.assertEqual(lines.count("TRANSITION quiesce"), 1)
        self.assertIn("CAPTURE after-resume-close", lines)
        self.assertIn("CAPTURE after-resume-quiescence", lines)

    def test_post_resume_close_capture_required_before_final_cycle(self):
        self._add_transition()
        self._add_private_settings()
        self.receipts.write_text(self._receipt_stub().replace(
            'elif [ "$mode" = capture ]; then',
            'elif [ "$mode" = capture ]; then\n    [ "$label" != after-resume-close ] || exit 17'))
        self.assertNotEqual(self._run_suite().returncode, 0)
        self.assertEqual(self._mock_lines().count("TRANSITION quiesce"), 1)
        self.assertIn("CAPTURE after-resume-quiescence", self._mock_lines())

    def test_failed_second_resume_retains_terminal_receipt(self):
        self._add_transition(fail_final_resume=True)
        self._add_private_settings()
        self.assertNotEqual(self._run_suite().returncode, 0)
        self.assertEqual(self._mock_lines().count("TRANSITION resume"), 2)
        self.assertIn("CAPTURE after-resume-quiescence", self._mock_lines())
        self.assertIn("LIFECYCLE final transition failed", (self.boot / "home/v91-results/probe.log").read_text())

    def test_private_249_rejects_altered_setting_with_matching_checksum(self):
        self._add_transition()
        self._add_private_settings(altered=True)
        self.assertEqual(self._run_suite().returncode, 1)
        self.assertFalse(any(line.startswith("RUN ") for line in self._mock_lines()))

    def test_private_249_rejects_corrupted_installed_setting(self):
        self._add_transition()
        settings = self._add_private_settings()
        settings.write_bytes(b"serial_debug_output true\n")
        self.assertEqual(self._run_suite().returncode, 1)
        self.assertFalse(any(line.startswith("RUN ") for line in self._mock_lines()))
        probe = (self.boot / "home/v91-results/probe.log").read_text()
        self.assertIn(f"{settings.relative_to(self.boot)}: FAILED", probe.splitlines())

    def test_reset_only_between_final_receipts(self):
        self._add_transition()
        self.assertEqual(self._run_suite().returncode, 0)
        events = [line for line in self._mock_lines()
                  if line.startswith(("CAPTURE ", "TRANSITION ", "STAGE "))]
        self.assertEqual(events, ["STAGE sustained-start", "CAPTURE after-final-close", "TRANSITION quiesce",
                                  "TRANSITION resume", "CAPTURE after-quiescence"])

    def test_failed_start_capture_preserves_child_status_and_blocks_transition(self):
        self._add_transition()
        self.receipts.write_text(self._receipt_stub().replace(
            'elif [ "$mode" = stage ]; then',
            'elif [ "$mode" = stage ]; then\n    exit 17'))
        self.assertEqual(self._run_suite().returncode, 1)
        self.assertEqual((self.boot / "home/v91-results/RM001-sustained.status").read_text(), "0\n")
        self.assertFalse(any(line.startswith("TRANSITION ") for line in self._mock_lines()))

    def test_early_exit_does_not_wait_for_sampler_or_reset(self):
        self._add_transition()
        self.assertNotEqual(self._run_suite(early_exit=True).returncode, 0)
        self.assertEqual((self.boot / "home/v91-results/RM001-sustained.status").read_text(), "17\n")
        self.assertFalse(any(line.startswith("TRANSITION ") for line in self._mock_lines()))

    def test_staged_receipt_is_hashed_after_child_and_memory_samples_saved(self):
        self.assertEqual(self._run_suite().returncode, 0)
        lines = self._mock_lines()
        start = lines.index("STAGE sustained-start")
        stop = lines.index("CHILD_DONE")
        self.assertLess(start, stop)
        self.assertFalse(any(s.startswith(("hash ", "sync")) for s in lines[start:stop]))
        self.assertIn("hash -c archive.sha256", lines[stop:])
        root = self.boot / "home/v91-results"
        self.assertIn("START_RECEIPT begin_us=123456 end_us=123456", (root / "probe.log").read_text())
        self.assertEqual(list(self.ram.iterdir()), [])
        samples = [s.split()[1] for s in (root / "memory.log").read_text().splitlines()
                   if s.startswith("SAMPLE ")]
        self.assertEqual(samples, ["before-" + s.split()[1] for s in lines if s.startswith("RUN ")]
                         + [f"minute-{i}" for i in range(1, 10)]
                         + ["after-final-close", "after-quiescence"])

    def test_failed_quiesce_still_preserves_evidence(self):
        self._add_transition(fail=True)
        self.assertEqual(self._run_suite().returncode, 1)
        self.assertIn("TRANSITION quiesce", self._mock_lines())
        self.assertNotIn("TRANSITION resume", self._mock_lines())
        self.assertIn("CAPTURE after-quiescence", self._mock_lines())

    def test_failure_skips_transition(self):
        self._add_transition()
        self.assertNotEqual(self._run_suite(missing_archive_for="RM006-frame0").returncode, 0)
        self.assertFalse(any(line.startswith("TRANSITION ") for line in self._mock_lines()))

    def test_unlisted_transition_rejected_before_launch(self):
        self._script(self.boot / "home/n100_lifecycle_transition", "exit 0\n")
        self.assertEqual(self._run_suite().returncode, 1)
        self.assertFalse(any(line.startswith("RUN ") for line in self._mock_lines()))

    def test_bad_checksum_stops_before_any_workload_launch(self) -> None:
        result = self._run_suite(corrupt_runtime=True)
        self.assertEqual(result.returncode, 1, result.stdout)
        lines = self._mock_lines()
        self.assertFalse(any(line.startswith("RUN ") for line in lines), lines)
        self.assertEqual(lines.count("shutdown"), 1)
        probe = (self.boot / "home/v91-results/probe.log").read_text()
        self.assertIn("FAILED", probe)

    def test_missing_shader_archive_still_runs_later_control_and_final_receipts(self) -> None:
        result = self._run_suite(missing_archive_for="RM006-frame0")
        self.assertEqual(result.returncode, 1, result.stdout)
        lines = self._mock_lines()
        run_labels = [line[4:].split(" ", 1)[0] for line in lines if line.startswith("RUN ")]
        self.assertIn("RM006-frame0", run_labels)
        self.assertIn("RM001-after-light", run_labels)
        self.assertIn("CAPTURE after-final-close", lines)
        self.assertIn("CAPTURE after-quiescence", lines)
        self.assertFalse(any(line.startswith("RUN RM001-sustained ") for line in lines))
        self.assertEqual(lines.count("shutdown"), 1)
        probe = (self.boot / "home/v91-results/probe.log").read_text()
        self.assertIn("MISSING_SHADER_ARCHIVE RM006-frame0", probe)
        self.assertIn("WORKLOAD_FAILURES 1", probe)
        self.assertIn("RUN_MODE qualification-only sustained=skipped failures=1", probe)

    def test_rm002_rm006_frame_selection_and_rm006_restart_are_distinct_launches(self) -> None:
        result = self._run_suite()
        self.assertEqual(result.returncode, 0, result.stdout)
        run_lines = [line for line in self._mock_lines() if line.startswith("RUN ")]
        by_label = {line[4:].split(" ", 1)[0]: line for line in run_lines}
        expected = {
            "RM003-depth": ("RM003", "30"),
            "RM003-witness": ("RM003-v2-far-first", "30"),
            "RM002-frame0": ("RM002", "0"),
            "RM002-frame30": ("RM002", "30"),
            "RM006-frame0": ("RM006", "0"),
            "RM006-frame30": ("RM006", "30"),
            "RM006-restart": ("RM006", "30"),
            "RM006-restart2": ("RM006", "30"),
            "RM006-restart3": ("RM006", "30"),
        }
        for label, (test_id, frame) in expected.items():
            with self.subTest(label=label):
                self.assertIn(label, by_label)
                self.assertIn(f"[--test] [{test_id}]", by_label[label])
                self.assertIn(f"[--capture-frame] [{frame}]", by_label[label])
        self.assertNotEqual(by_label["RM006-frame0"], by_label["RM006-frame30"])
        self.assertNotEqual(by_label["RM006-frame30"], by_label["RM006-restart"])
        self.assertEqual(list(by_label)[-6:], [
            "RM006-frame30", "RM006-restart", "RM006-restart2", "RM006-restart3",
            "RM001-after-light", "RM001-sustained"])

    def test_sustained_launch_follows_all_successful_controls_and_cleanup(self) -> None:
        result = self._run_suite()
        self.assertEqual(result.returncode, 0, result.stdout)
        lines = self._mock_lines()
        run_lines = [line for line in lines if line.startswith("RUN ")]
        self.assertEqual(len(run_lines), 16)
        sustained = next(line for line in run_lines if line.startswith("RUN RM001-sustained "))
        self.assertIn("[--test] [RM001]", sustained)
        self.assertIn("[--capture-frame] [30]", sustained)
        self.assertIn("[--duration-seconds] [600]", sustained)
        timeout_lines = [line for line in lines if line.startswith("timeout ")]
        self.assertEqual(sum(line.startswith("timeout 90 ") for line in timeout_lines), 15)
        self.assertEqual(sum(line.startswith("timeout 660 ") for line in timeout_lines), 1)
        probe = (self.boot / "home/v91-results/probe.log").read_text()
        self.assertIn("RUN_MODE qualification+sustained", probe)
        self.assertIn("BEGIN RM001-sustained", probe)
        self.assertIn("END RM001-sustained 0", probe)
        self.assertIn("CAPTURE after-final-close", lines)
        self.assertIn("CAPTURE after-quiescence", lines)
        self.assertEqual(lines.count("shutdown"), 1)


if __name__ == "__main__":
    unittest.main()
