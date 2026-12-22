# SPDX-License-Identifier: MIT
"""Two synthetic game exits in one operator archive. No device access."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

from test_n100_game_lifecycle import CHAIN, END, HEAD, LAST, OWNER, RECLAIM, RESET
from verify_n100_game_lifecycle import BEGIN
from verify_n100_game_relaunch import verify


CANDIDATE = 'a' * 64


def capture(folder, lines, token):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'syslog').write_text('\n'.join(lines) + '\n')
    (folder / 'capture.token').write_text(token + '\n')
    (folder / 'archive.sha256').write_text(''.join(
        hashlib.sha256((folder / name).read_bytes()).hexdigest() + '  ' + name + '\n'
        for name in ('syslog', 'capture.token')))


class Relaunch(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.folder = Path(td.name)
        self.first = self.folder / 'results'
        self.second = self.first / 'relaunch'
        self.second.mkdir(parents=True)
        for filename, text in {
            'detached-image.sha256': CANDIDATE + '  /data/example.img',
            'on-read.txt': '2026-01-01T00:00:00+00:00 True confirmed persistent-session readback',
            'operator-result.txt': f'bfs_exit=0\nimage_sha_before_boot={CANDIDATE}\nphysical_run_error=None',
            'after-run.img': 'sample',
            'after-run.sha256': hashlib.sha256(b'sample\n').hexdigest() + '  after-run.img'
        }.items():
            (self.folder / filename).write_text(text + '\n')
        self.logs = []
        for i, (path, label) in enumerate([(self.first, 'GAME'), (self.second, 'AGAIN')]):
            team = str(346 + i)
            launch = f'{label}-20260101T00000{i + 1}Z-{team}'
            for name, text in {
                label + '.team': team, label + '.launch': launch, label + '.status': '0',
                label + '.argv': './launch-first-level.sh', 'transition.policy': 'collect',
                'probe.log': f'GAME_START name={label} policy=collect us={10 + i*30}\n'
                             f'GAME_EXIT code=0 us={25 + i*30}\nSTART_CAPTURE status=1\nCOLLECT_ONLY',
                'teams-after.log': 'Team Id #Threads Gid Uid\nkernel_team 1 1 0 0',
                'engine.log': 'Vulkan teardown device idle wait: VkResult=0'
            }.items():
                (path / name).write_text(text + '\n')
            token = f'after-final-close-20260101T00000{i + 1}Z-{team}'
            rows = HEAD + [BEGIN + 'queue=1 sequence=1 image_built=1 image_bound=1 root_lease=1',
                           LAST.replace('output_written=0', 'output_written=1')]
            rows += [OWNER + 'lifecycle event=' + e for e in CHAIN] + END
            rows.append(RECLAIM.replace('time_us=35', 'time_us=23'))
            text = '\n'.join(rows).replace(HEAD[0].split('token=')[1], launch)
            if i:
                # Result queue is local. Lifecycle queue is the device handle.
                text = '\n'.join(row.replace('queue=1', 'queue=2') if row.startswith(OWNER)
                                 else row for row in text.splitlines())
                text = re.sub(r'(?<!admitted_)sequence=1\b', 'sequence=2', text)
                text = text.replace('team=346', 'team=347')
                text = re.sub(r'(session=| id=)([12])', lambda m: m[1] + str(int(m[2])+2), text)
                text = re.sub(r'time_us=(\d+)', lambda m: 'time_us=' + str(int(m[1])+30), text)
            self.logs.append((path / 'session-lifecycle/after-final-close',
                              text.splitlines() + ['USER renkumark session capture token=' + token],
                              token))
        self.save()

    def save(self, gap=()):
        a, b = self.logs
        capture(*a)
        capture(b[0], a[1] + list(gap) + b[1], b[2])

    def check(self):
        return verify(self.folder, 'GAME', 'AGAIN', CANDIDATE)

    def test_repeat(self):
        result = self.check()
        self.assertEqual(result['exit_to_relaunch_us'], 15)
        self.assertEqual([r['reclaim']['session'] for r in result['runs']], [2, 4])
        self.assertTrue(result['unassisted_relaunch'])
        self.assertIn('results/relaunch/engine.log', result['files'])

    def test_frame_counters_per_launch(self):
        for folder, counts in [(self.first, (81, 81, 81)), (self.second, (7, 6, 5))]:
            with (folder / 'engine.log').open('a') as f:
                f.write('Vulkan frame diagnostics: submit=%d completion=%d present=%d\n' % counts)
        first, second = self.check()['runs']
        self.assertEqual(first['renderer_frames'],
                         dict(status='balanced', submit=81, completion=81, present=81))
        self.assertEqual(second['renderer_frames'],
                         dict(status='unbalanced', submit=7, completion=6, present=5))
        self.assertTrue(second['unassisted_exit_and_reclamation'])

    def test_frame_evidence_distinct_from_cleanup(self):
        path = self.first / 'engine.log'
        idle = path.read_text()
        line = 'Vulkan frame diagnostics: submit=1 completion=1 present=1\n'
        for log, status in [(idle, 'missing'), (line + idle, 'invalid'),
                            (idle + line * 2, 'invalid'), (idle + line[:-4], 'invalid'),
                            (idle + line.replace('=1', '=0'), 'invalid'),
                            (idle + line.replace('present=1', 'present=2'), 'invalid'),
                            (idle + line.replace('completion=1', 'completion=2'), 'invalid'),
                            (idle + line.replace('submit=1', 'submit=18446744073709551616'),
                             'invalid')]:
            with self.subTest(log=log):
                path.write_text(log)
                result = self.check()
                self.assertEqual(result['runs'][0]['renderer_frames'], dict(status=status))
                self.assertTrue(result['unassisted_relaunch'])

    def test_cli(self):
        command = [sys.executable, '-B', Path(__file__).with_name('verify_n100_game_relaunch.py'),
                   self.folder, 'GAME', 'AGAIN', CANDIDATE]
        for digest, expected in [(CANDIDATE, 0), ('b' * 64, 2)]:
            run = subprocess.run(command[:-1] + [digest], capture_output=True, text=True)
            self.assertEqual(run.returncode, expected, run.stderr)
            self.assertEqual(json.loads(run.stdout)['unassisted_relaunch'], expected == 0)

    def test_gap(self):
        for row in [RESET, '<DROP>', 'KERN: acpi_init: found ACPI RSDP', 'renkumark workload start token=OTHER',
                    OWNER + 'lifecycle event=session_open', LAST, RECLAIM]:
            with self.subTest(row=row):
                self.save([row])
                with self.assertRaises(ValueError):
                    self.check()

    def test_mismatched_history(self):
        a, b = self.logs
        for prefix in [[], a[1][1:], a[1][:-1], a[1] + a[1],
                       [line.replace('time_us=23', 'time_us=24') for line in a[1]]]:
            with self.subTest(length=len(prefix)):
                capture(b[0], prefix + b[1], b[2])
                with self.assertRaises(ValueError):
                    self.check()

    def test_missing_or_retained(self):
        for _, lines, _ in self.logs:
            original = lines[-2]
            for changed in ['', original.replace('bindings=0', 'bindings=1')]:
                lines[-2] = changed
                self.save()
                with self.assertRaises(ValueError):
                    self.check()
            lines[-2] = original

    def test_early_start(self):
        probe = self.second / 'probe.log'
        probe.write_text(probe.read_text().replace('us=40', 'us=25'))
        with self.assertRaises(ValueError):
            self.check()

    def test_reused_sessions(self):
        lines = self.logs[1][1]
        lines[:] = [re.sub(r'(session=| id=)([34])', lambda m: m[1]+str(int(m[2])-2), row)
                    for row in lines]
        self.save()
        with self.assertRaises(ValueError):
            self.check()

    def test_relaunch_numbering(self):
        lines = self.logs[1][1]
        saved = lines.copy()
        for old, new in [('queue=2', 'queue=1'),
                         ('image_bound=1 root_lease=1', 'image_bound=1 root_lease=2'), ('sequence=2', 'sequence=1'),
                         ('last_admitted_sequence=1', 'last_admitted_sequence=2'),
                         ('cookie_sequence=2', 'cookie_sequence=1'),
                         ('sequence=2 image_built', 'sequence=1 image_built')]:
            with self.subTest(old=old):
                lines[:] = [row.replace(old, new) for row in saved]
                self.assertNotEqual(lines, saved)
                self.save()
                with self.assertRaises(ValueError):
                    self.check()

    def test_incomplete_transactions(self):
        for _, lines, _ in self.logs:
            pos = next(i for i, row in enumerate(lines) if row.startswith(BEGIN))
            begin = lines.pop(pos)
            for replacement in [[], [begin, begin], [begin.replace('image_bound=1', 'image_bound=0')]]:
                with self.subTest(replacement=replacement):
                    lines[pos:pos] = replacement
                    self.save()
                    with self.assertRaises(ValueError):
                        self.check()
                    del lines[pos:pos + len(replacement)]
            lines.insert(pos, begin)

    def test_opening_overlap(self):
        root = self.second
        probe = root / 'probe.log'
        probe.write_text(probe.read_text().replace('CAPTURE status=1', 'CAPTURE status=0'))
        with self.assertRaisesRegex(ValueError, 'opening capture status'):
            self.check()
        token = 'sustained-start-20260101T000002Z-400'
        lines = self.logs[1][1]
        lines.insert(4, 'USER renkumark session capture token=' + token)
        self.save()
        folder = root / 'session-lifecycle/sustained-start'
        capture(folder, self.logs[0][1] + lines[:5], token)
        self.assertTrue(self.check()['unassisted_relaunch'])
        capture(folder, lines[:4] + ['extra', lines[4]], token)
        with self.assertRaisesRegex(ValueError, 'opening history'):
            self.check()

    def test_rotation(self):
        folder = self.logs[1][0]
        for generation in (1, 2):
            name = 'syslog.' + str(generation)
            old = folder / name
            active = folder / 'syslog'
            archive = folder / 'archive.sha256'
            old.write_text('\n'.join(self.logs[0][1]) + '\n')
            active.write_text('\n'.join(self.logs[1][1]) + '\n')
            archive.write_text(''.join(hashlib.sha256((folder / n).read_bytes()).hexdigest()
                                       + '  ' + n + '\n' for n in ('capture.token', name, 'syslog')))
            if generation == 1:
                self.assertTrue(self.check()['unassisted_relaunch'])
            else:
                with self.assertRaisesRegex(ValueError, 'missing syslog generation'):
                    self.check()
            old.unlink()

    def test_multiple_transactions(self):
        rows = self.logs[0][1]
        pos = next(i for i, line in enumerate(rows) if line.startswith(BEGIN))
        tail = [line.replace('queue=1 sequence=1', 'queue=2 sequence=2')
                .replace('transaction=1', 'transaction=2')
                .replace('sequence=1', 'sequence=2') for line in rows[pos:]]
        rows[pos + 2:] = tail
        later = self.logs[1][1]
        later[:] = [row.replace('sequence=2', 'sequence=3') for row in later]
        self.save()
        first, second = self.check()['runs']
        self.assertEqual(first['last_transaction']['sequence'], 2)
        self.assertEqual(second['last_transaction']['sequence'], 3)
        self.assertEqual(second['reclaim']['sequence'], 1)
        del rows[pos:pos + 2]
        self.save()
        with self.assertRaises(ValueError):
            self.check()

    def test_skipped_session(self):
        lines = self.logs[1][1]
        lines[:] = [line.replace('session=4', 'session=5').replace(' id=4 ', ' id=5 ')
                    for line in lines]
        self.save()
        with self.assertRaises(ValueError):
            self.check()

    def test_failed_idle(self):
        (self.second / 'engine.log').write_text('Vulkan teardown device idle wait: VkResult=-4\n')
        with self.assertRaises(ValueError):
            self.check()


if __name__ == '__main__':
    unittest.main()
