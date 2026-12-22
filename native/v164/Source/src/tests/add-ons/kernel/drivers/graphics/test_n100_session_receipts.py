#!/usr/bin/env python3
"""Exercise guest capture/host audit against a rotating synthetic syslog."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from verify_n100_final_session import audit

HERE = Path(__file__).resolve().parent
HELPER = HERE / 'n100_session_receipts.sh'


class ReceiptTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.logs = self.root / 'logs'
        self.logs.mkdir()
        self.log = self.logs / 'syslog'
        self.log.touch()
        logger = self.root / 'logger'
        logger.write_text('#!/bin/sh\nprintf "%s\\n" "$3" >> "$ACTIVE_LOG"\n')
        logger.chmod(0o755)
        self.env = dict(os.environ, PATH=f'{self.root}:{os.environ["PATH"]}', ACTIVE_LOG=str(self.log))
        self.workload = 'RM001-sustained'
        (self.root / 'probe.log').write_text(
            f'BEGIN {self.workload} time\nEND {self.workload} 0 time\n'
            'RUN_MODE qualification+sustained\nWORKLOAD_FAILURES 0\n')
        pid = subprocess.check_output([HELPER, 'run', self.root, self.workload, 'sh', '-c', 'echo $$'],
                                      text=True, env=self.env).strip()
        self.assertEqual(pid, (self.root / f'{self.workload}.team').read_text().strip())
        self.assertEqual((self.root / f'{self.workload}.argv').read_text().splitlines(),
                         ['sh', '-c', 'echo $$'])
        self.close = f'KERN: intel_memory_owner: device-used buffer session close requested id=16 team={pid}'
        self.reclaim = 'KERN: intel_memory_owner: device-used buffer session reclaimed id=16'
        self.detailed = (f'KERN: intel_memory_owner: buffer session reclaimed id=16 team={pid} '
                         'device_used=1 last_admitted_queue=4 last_admitted_sequence=133 '
                         'queue_handles=0 queue_instances=0 outstanding_tickets=0 root_leases=0 '
                         'bindings=0 vm_pins=0 table_pages=0 objects=0')

    def append(self, row):
        with self.log.open('a') as fp:
            print(row, file=fp)

    def snapshot(self, phase):
        subprocess.run([HELPER, 'capture', self.root, phase, self.logs], check=True, env=self.env)

    def test_resume_captures_remain_distinct_and_immutable(self):
        for label in ("after-resume-close", "after-resume-quiescence"):
            self.snapshot(label)
            path = self.root / "session-lifecycle" / label
            self.assertTrue((path / "capture.token").read_text().startswith(label + "-"))
            with self.assertRaises(subprocess.CalledProcessError):
                self.snapshot(label)
            subprocess.run(["sha256sum", "--quiet", "-c", "archive.sha256"], cwd=path, check=True)
        with self.assertRaises(subprocess.CalledProcessError):
            self.snapshot("arbitrary-phase")

    def test_early_capture_retains_start_after_rotation(self):
        self.snapshot('sustained-start')
        self.log.write_text('rotated away\n')
        token = (self.root / 'RM001-sustained.launch').read_text().strip()
        early = self.root / 'session-lifecycle/sustained-start'
        self.assertIn('renkumark workload start token=' + token,
                      (early / 'syslog').read_text())
        subprocess.run(['sha256sum', '--quiet', '-c', 'archive.sha256'],
                       cwd=early, check=True)

    def test_volatile_capture_keeps_rotated_start_without_hash_or_flush(self):
        for name in ('sha256sum', 'sync'):
            command = self.root / name
            command.write_text('#!/bin/sh\nexit 19\n')
            command.chmod(0o755)
        team = (self.root / 'RM001-sustained.team').read_text().strip()
        (self.root / 'RM001-after-light.team').write_text('777\n')
        self.append(f'KERN: intel_memory_owner: lifecycle event=queue_create time_us=30 session=16 team={team} queue=4')
        self.log.rename(self.logs / 'syslog.1')
        self.append('KERN: intel_memory_owner: buffer session reclaimed id=14 team=777 device_used=1 last_admitted_queue=3')
        subprocess.run([HELPER, 'stage', self.root, 'sustained-start', self.root, self.logs],
                       check=True, env=self.env)
        early = self.root / 'session-lifecycle/sustained-start'
        self.assertFalse((early / 'archive.sha256').exists())
        self.assertIn('renkumark workload start', (early / 'syslog.1').read_text())
        self.assertIn((early / 'capture.token').read_text().strip(), (early / 'syslog').read_text())
        result = subprocess.run([HELPER, 'stage', self.root, 'after-final-close', self.logs],
                                env=self.env)
        self.assertEqual(result.returncode, 2)

    def test_confirmed_reset_reclaims_exact_final_team_after_rotation(self):
        self.append(self.close)
        self.snapshot('after-final-close')
        self.log.rename(self.logs / 'syslog.1')
        self.append('KERN: intel_memory_owner: private RCS reset and TLB invalidation confirmed')
        self.append(self.reclaim)
        self.snapshot('after-quiescence')
        self.assertEqual(audit(self.root)['sessions'], [dict(id=16, reclamation_phase='after-quiescence',
                         reset_confirmed_between_close_and_reclaim=True)])
        with self.assertRaises(subprocess.CalledProcessError):
            self.snapshot('after-final-close')
        log = self.root / 'session-lifecycle/after-quiescence/syslog.1'
        log.write_text(log.read_text() + 'edited\n')
        with self.assertRaisesRegex(ValueError, 'checksum mismatch'):
            audit(self.root)

    def test_wrong_id_and_stale_reclaim_do_not_release_final_session(self):
        self.append(self.reclaim)
        self.append(self.close)
        self.snapshot('after-final-close')
        self.append(self.reclaim.replace('id=16', 'id=18'))
        self.snapshot('after-quiescence')
        with self.assertRaisesRegex(ValueError, 'missing reclaim'):
            audit(self.root)

    def check_detailed(self, record):
        self.append(self.close)
        self.snapshot('after-final-close')
        self.append(record)
        self.snapshot('after-quiescence')
        return audit(self.root)

    def test_detailed_kernel_reclaim(self):
        self.assertEqual(self.check_detailed(self.detailed)['sessions'][0]['id'], 16)

    def test_detailed_reclaim_rejects_retained_pin(self):
        with self.assertRaisesRegex(ValueError, 'retained resources'):
            self.check_detailed(self.detailed.replace('vm_pins=0', 'vm_pins=1'))

    def test_detailed_reclaim_rejects_wrong_team(self):
        with self.assertRaisesRegex(ValueError, 'wrong team'):
            self.check_detailed(self.detailed.replace('team=', 'team=1'))

    def test_run_rejects_newline_argument_before_exec(self):
        result = subprocess.run([HELPER, 'run', self.root, 'RM001-newline', 'sh',
                                 '-c', 'printf ok\nno'], env=self.env)
        self.assertEqual(result.returncode, 2)
        self.assertFalse((self.root / 'RM001-newline.argv').exists())

    def test_prior_boot_and_unrelated_close_do_not_identify_final_team(self):
        self.log.write_text(self.close + '\n' + self.reclaim + '\n' + self.log.read_text())
        self.append(self.close.split('team=')[0] + 'team=0')
        self.snapshot('after-final-close')
        self.snapshot('after-quiescence')
        with self.assertRaisesRegex(ValueError, 'no owner close'):
            audit(self.root)


if __name__ == '__main__':
    unittest.main()
