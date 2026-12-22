# SPDX-License-Identifier: MIT
"""Host-only two-launch archive controls. All identities and times are synthetic."""
import hashlib
from pathlib import Path
import tempfile
import unittest

import test_n100_game_lifecycle as sample
from verify_n100_followup_reclaim import BEGIN, BUSY, records, review


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text + '\n')


def capture(root, rows, suffix, phase='after-final-close'):
    directory = root / 'session-lifecycle' / phase
    token = phase + '-20260101T000001Z-' + str(suffix)
    lines = rows + ['renkumark session capture token=' + token]
    write(directory / 'syslog', '\n'.join(lines))
    write(directory / 'capture.token', token)
    write(directory / 'archive.sha256', '\n'.join(
        hashlib.sha256((directory / name).read_bytes()).hexdigest() + '  ' + name
        for name in ('syslog', 'capture.token')))
    return lines


class Followup(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.control = self.root / 'control'
        for root, label, team, status in [(self.root, 'GAME', '346', '1'),
                                          (self.control, 'RM001', '347', '0')]:
            write(root / (label + '.team'), team)
            write(root / (label + '.launch'), label + '-20260101T000001Z-' + team)
            write(root / (label + '.status'), status)
        write(self.root / 'probe.log', 'GAME_START name=GAME policy=controlled-either us=10\n'
              'GAME_EXIT code=1 us=25\nTRANSITION_SKIPPED reason=idle-count')
        write(self.root / 'GAME.argv', './launch-first-level.sh')
        write(self.root / 'transition.policy', 'controlled-either')
        write(self.control / 'RM001.argv', './renkumark\n--test\nRM001\n--capture-frame\n30\n'
              '--output\n/boot/home/q2-results/control/RM001')
        write(self.control / 'probe.log', 'CONTROL_COMPLETE')
        for path, state, n in [('before-game', 0, 0), ('after-game', 1, 1),
                               ('control/before-control', 1, 1), ('control/after-control', 1, 2)]:
            write(self.root / (path + '.log'),
                  f'status state={state} generation=1 clients=1 sequence={state} '
                  f'completed={n} failed=0 last_status=0')
        write(self.root / 'engine.log', 'QVk first Vulkan error: VkResult=-4 (VK_ERROR_DEVICE_LOST)')
        for name, value in [('begin', 30), ('end', 65), ('transition', 70), ('resumed', 80)]:
            write(self.control / (name + '.us'), str(value))
        for name, start, end, gen in [('quiesce', 1, 4, 1), ('resume', 4, 1, 2)]:
            status = ' clients=1 sequence=1 completed=2 failed=0 last_status=0'
            write(self.control / (name + '.log'),
                  f'before state={start} generation=1{status}\naction={name} ioctl_return=0\n'
                  f'after state={end} generation={gen}{status}')
        rows = sample.HEAD + [BEGIN + 'queue=1 sequence=1 image_built=1 image_bound=1',
                             sample.LAST, BUSY]
        rows += [sample.OWNER + 'lifecycle event=' + e for e in sample.CHAIN] + sample.END
        close = capture(self.root, rows, 1)
        self.early = capture(self.root / 'passive-late', close, 2)

        def later(line):
            line = line.replace('GAME-', 'RM001-').replace('346', '347')
            for key in ['session', 'id']:
                line = line.replace(key + '=1', key + '=3').replace(key + '=2', key + '=4')
            if 'lifecycle event=' in line or 'device_used=1' in line:
                line = line.replace('queue=1', 'queue=2')
            if 'last_admitted_sequence' not in line:
                line = line.replace('sequence=1', 'sequence=2')
            for t in range(12, 36):
                line = line.replace('time_us=' + str(t), 'time_us=' + str(t + 40))
            return line
        self.later = [later(row) for row in rows]
        self.later.insert(self.later.index(BUSY), sample.RECLAIM.replace('time_us=35', 'time_us=60'))
        self.tail = [sample.RESET, later(sample.RECLAIM)]

    def check(self):
        closed = capture(self.control, self.early + self.later, 3)
        capture(self.control, closed + self.tail, 4, 'after-quiescence')
        return review(self.root, 'GAME', 'RM001')

    def test_inconsistent_history(self):
        self.check()
        rows = self.early + self.later + ['renkumark session capture token=after-final-close-20260101T000001Z-3']
        rows = [s.replace('last_admitted_sequence=1 queue_handles=0',
                          'last_admitted_sequence=1 queue_handles=1') if 'id=2 ' in s else s
                for s in rows]
        capture(self.control, rows + self.tail, 4, 'after-quiescence')
        with self.assertRaisesRegex(ValueError, 'inconsistent launch history'):
            review(self.root, 'GAME', 'RM001')

    def test_inconsistent_launch(self):
        for name, key, replacement in [('probe.log', 'code=1', 'code=0'),
                                       ('control/probe.log', 'COMPLETE', 'ABORTED'),
                                       ('control/after-control.log', 'completed=2', 'completed=3'),
                                       ('GAME.argv', 'first-level', 'other')]:
            path = self.root / name
            with self.subTest(name=name):
                original = path.read_text()
                path.write_text(original.replace(key, replacement))
                with self.assertRaises(ValueError):
                    self.check()
                path.write_text(original)

    def test_preserve_failure(self):
        result = self.check()
        self.assertFalse(result['clean_exit_and_reclamation'])
        self.assertEqual(result['game_exit'], 1)
        self.assertIsNone(result['idle'])
        self.assertIsNone(result['game_idle_succeeded'])
        self.assertEqual(result['game_reclamation_method'], 'successor-assisted')
        self.assertEqual(result['control_reclamation_method'], 'reset-assisted')
        self.assertEqual(result['process_exit_us'], 25)
        self.assertEqual(result['close_to_reclaim_us'], 39)
        self.assertEqual(result['process_exit_to_reclaim_us'], 35)
        self.assertEqual(result['game_reclaim']['session'], 2)
        self.assertEqual(result['control_reclaim']['session'], 4)

    def test_reject_changes(self):
        for rows, key, replacement in [
                (self.early, 'status=0', 'status=1'), (self.later, 'team=346', 'team=347'),
                (self.later, 'outstanding_tickets=0', 'outstanding_tickets=1'),
                (self.later, 'last_admitted_sequence=1', 'last_admitted_sequence=2'),
                (self.later, 'sequence=2 ok=1', 'sequence=3 ok=1'),
                (self.later, 'root_released=1', 'root_released=0'),
                (self.later, 'event=ticket_release', 'event=unknown'),
                (self.later, BUSY, '<DROP>'), (self.tail, sample.RESET, ''),
                (self.tail, 'time_us=75', 'time_us=85'), (self.tail, 'id=4', 'id=2')]:
            with self.subTest(key=key):
                idx = next(i for i, line in enumerate(rows) if key in line)
                original = rows[idx]
                rows[idx] = original.replace(key, replacement)
                with self.assertRaises(ValueError):
                    self.check()
                rows[idx] = original

    def test_reclaim_timestamp_before_only_retirement(self):
        # Queue creation is at 54. The sole transaction retires at 59.
        i = self.later.index(BUSY) - 1
        original = self.later[i]
        for time in (55, 58):
            with self.subTest(time=time):
                self.later[i] = original.replace('time_us=60', f'time_us={time}')
                with self.assertRaises(ValueError):
                    self.check()

    def test_multiple_transactions_only_report_last_timing(self):
        first = records(self.early, 346, 0)
        rows = self.later.copy()
        i = rows.index(BUSY)
        second = [row.replace('queue=1 sequence=2', 'queue=2 sequence=3')
                  for row in rows[i-3:i-1]]
        rows[i:] = second + [row.replace('transaction=1', 'transaction=2')
                             .replace('sequence=2', 'sequence=3') for row in rows[i:]]
        # The first transaction can release the previous session before
        # the last transaction starts at 56. Its own timing is absent.
        rows[i-1] = rows[i-1].replace('time_us=60', 'time_us=55')
        self.assertEqual(records(rows, 347, 1, first)['sequence'], 3)
        rows[i-1] = rows[i-1].replace('time_us=55', 'time_us=57')
        with self.assertRaises(ValueError):
            records(rows, 347, 1, first)

    def test_game_probe_after_exit(self):
        # Keep both overlapping archives identical so only the timing fails.
        for directory in (self.root, self.root / 'passive-late'):
            folder = directory / 'session-lifecycle/after-final-close'
            rows = (folder / 'syslog').read_text().splitlines()[:-1]
            result = capture(directory, [r.replace('time_us=22', 'time_us=26')
                                         for r in rows], 1 if directory == self.root else 2)
        self.early = result
        with self.assertRaisesRegex(ValueError, 'inconsistent game timing'):
            self.check()

    def test_no_reclaim_before_switch(self):
        self.later.insert(4, self.later.pop(6))
        with self.assertRaises(ValueError):
            self.check()

    def test_idle_cannot_be_inferred(self):
        write(self.root / 'engine.log', 'Vulkan teardown device idle wait: VkResult=-4')
        with self.assertRaises(ValueError):
            self.check()


if __name__ == '__main__':
    unittest.main()
