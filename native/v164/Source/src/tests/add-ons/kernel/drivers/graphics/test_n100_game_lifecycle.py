# SPDX-License-Identifier: MIT
"""Host-only receipts and runner. No game, device, shutdown or privileged calls."""
import hashlib
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from verify_n100_game_lifecycle import review, operator_review

HERE = Path(__file__).resolve().parent
OWNER = 'KERN: intel_memory_owner: '
ZERO = ('queue_handles=0 queue_instances=0 outstanding_tickets=0 root_leases=0 '
        'bindings=0 vm_pins=0 table_pages=0 objects=0')
LAST = ('KERN: private RCS transaction result queue=1 sequence=1 ok=1 stage=8 error=0 '
        'outcome=1 published=1 activated=1 switched_away=1 cookie=1 idle_error_clear=1 '
        'output_written=0 tlb_invalidated=1 root_retired=1 root_released=1 resources_retained=0')
REJECTION = [
    'private RCS draw preflight trace queue=1 bytes=1136 status=-2147483632 reason=12',
    'private RCS submit failed status=-2147483632 stage=preflight diagnostic=36 setup=0 '
    'image_built=0 image_bound=0 owner_faulted=0 retire_active=1']
CHAIN = [
    'transaction_submit time_us=16 session=2 team=346 queue=1 transaction=1 root_lease=1 sequence=1 ticket=1',
    'gpu_complete time_us=17 session=2 team=346 queue=1 transaction=1 root_lease=1 cookie=3 '
    'cookie_complement=4294967292 cookie_sequence=1 cookie_match=1 idle_clear=1 tlb_invalidated=1',
    'root_release time_us=18 session=2 team=346 queue=1 transaction=1 root_lease=1',
    'transaction_retire time_us=19 session=2 team=346 queue=1 transaction=1 cookie=3 ticket=1',
    'ticket_release time_us=20 session=2 team=346 queue=1 transaction=1 ticket=1']
HEAD = ["USER 'user': renkumark workload start token=GAME-20260101T000001Z-346",
        OWNER + 'lifecycle event=session_open time_us=12 session=1 team=346',
        OWNER + 'lifecycle event=session_open time_us=13 session=2 team=346',
        OWNER + 'lifecycle event=queue_create time_us=14 session=2 team=346 queue=1']
END = [OWNER + 'device-used buffer session close requested id=2 team=346 status=0 time_us=21',
       OWNER + 'buffer session reclaimed id=1 team=346 device_used=0 last_admitted_queue=0 '
       'last_admitted_sequence=0 ' + ZERO + ' time_us=22']
RESET = OWNER + 'private RCS reset and TLB invalidation confirmed'
RECLAIM = (OWNER + 'buffer session reclaimed id=2 team=346 device_used=1 '
           'last_admitted_queue=1 last_admitted_sequence=1 ' + ZERO + ' time_us=35')


class Game(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.base = Path(td.name)
        self.g = self.base / 'results'
        self.g.mkdir()

    def run_guest(self, reject=False, policy='controlled-either', mutate=None,
                  live=False, transition_fail=False):
        # Stub the game and administrative helper. Use the actual receipt
        # collector for log capture, with a synthetic logger and no sync.
        def tool(name, body):
            p = self.base / name
            p.write_text('#!/bin/sh\n' + body + '\n')
            p.chmod(0o700)

        if reject:
            events = HEAD + [LAST] + [OWNER + row for row in REJECTION] + END
        else:
            events = HEAD + [LAST.replace('output_written=0', 'output_written=1')]
            events += [OWNER + 'lifecycle event=' + e for e in CHAIN] + END
        log = '\n'.join(events) + '\n'
        if mutate:
            log = log.replace(*mutate)
        (self.base / 'syslog').write_text(log)
        (self.base / 'syslog.1').write_text('')
        (self.base / 'times').write_text('10\n25\n30\n40\n')
        (self.base / 'receipt').write_text(
            'if [ "$1" = run ]; then\n'
            '  echo 346 >"$2/$3.team"\n'
            '  echo "$3-20260101T000001Z-346" >"$2/$3.launch"\n'
            '  echo "$4" >"$2/$3.argv"\n'
            '  exec "$4"\nfi\n' + (HERE / 'n100_session_receipts.sh').read_text())
        tool('system_time', 'head -n 1 times; sed -i 1d times')
        tool('sync', ':')
        tool('sleep', '/bin/sleep 0.05')
        tool('logger', 'echo "USER user: $3" >>syslog')
        tool('ps', 'echo "Team Id #Threads Gid Uid"; echo "kernel_team 1 1 0 0"' +
             ('; echo "./quake2 346 1 0 0"' if live else ''))
        tool('launch-first-level.sh', 'echo "Vulkan teardown device idle wait' +
             (' (partial init): VkResult=-4"\nexit 1' if reject else ': VkResult=0"'))
        tool('transition', 'echo "$1" >>called\n' + ('exit 1' if transition_fail else '''
p="clients=1 sequence=1 completed=1 failed=0 last_status=0"
if [ "$1" = quiesce ]; then
 echo "before state=1 generation=1 $p"
 echo "action=quiesce ioctl_return=0"
 echo "after state=4 generation=1 $p"
else
 echo "before state=4 generation=1 $p"
 echo "action=resume ioctl_return=0"
 echo "after state=1 generation=2 $p"
 echo "''' + RESET + '''" >>syslog
 echo "''' + RECLAIM + '''" >>syslog
fi'''))
        runner = (HERE / 'n100_game_lifecycle.sh').read_text()
        runner = runner.replace('receipt=/boot/home/v91-session-receipts.sh', 'receipt=./receipt')
        runner = runner.replace('transition=/boot/home/n100_lifecycle_transition',
                                'transition=./transition').replace('logs=/var/log', 'logs=.')
        self.assertNotIn('/boot/', runner)
        self.assertNotIn('/var/log', runner)
        p = subprocess.run(['sh', '-c', runner, 'sh', self.g, 'GAME', policy], cwd=self.base,
                           env=dict(os.environ, PATH=str(self.base) + ':/usr/bin:/bin'),
                           text=True, capture_output=True, timeout=8)
        (self.g / 'probe.log').write_text(p.stdout)
        return p.returncode

    def mutate(self, phase, old, new):
        folder = self.g / 'session-lifecycle' / phase
        f = folder / 'syslog'
        text = f.read_text()
        self.assertIn(old, text)
        f.write_text(text.replace(old, new))
        with (folder / 'archive.sha256').open('wb') as out:
            subprocess.run(['sha256sum', 'syslog', 'syslog.1', 'capture.token'], cwd=folder,
                           stdout=out, check=True)

    def test_success(self):
        self.assertEqual(self.run_guest(), 0)
        self.assertEqual((self.base / 'called').read_text(), 'quiesce\nresume\n')
        r = review(self.g, 'GAME')
        self.assertTrue(r['clean_exit_and_reclamation'])
        self.assertTrue(r['game_idle_succeeded'])
        self.assertEqual(r['process_exit_us'], 25)
        self.assertEqual(r['reclamation_method'], 'reset-assisted')
        self.assertFalse(r['unassisted_exit_and_reclamation'])
        self.assertEqual(r['close_to_reclaim_us'], 14)
        self.assertEqual(r['process_exit_to_reclaim_us'], 10)

    def test_normal_exit_without_used_receipt(self):
        self.assertEqual(self.run_guest(policy='collect'), 0)
        self.assertFalse((self.base / 'called').exists())
        r = review(self.g, 'GAME')
        self.assertEqual(r['game_exit'], 0)
        self.assertTrue(r['game_idle_succeeded'])
        self.assertEqual(r['process_exit_us'], 25)
        self.assertEqual(r['unused']['device_used'], 0)
        self.assertEqual(r['reclamation_method'], 'unresolved')
        self.assertFalse(r['unassisted_exit_and_reclamation'])
        self.assertFalse(r['reclaimed'])
        self.assertFalse(r['clean_exit_and_reclamation'])
        self.assertNotIn('close_to_reclaim_us', r)
        self.assertNotIn('process_exit_to_reclaim_us', r)

    def test_collect_used_receipt_during_exit(self):
        self.assertEqual(self.run_guest(policy='collect'), 0)
        self.assertFalse((self.base / 'called').exists())
        phase = 'after-final-close'
        for us, first in [(21, True), (22, True), (22, False), (25, False)]:
            with self.subTest(time=us, first=first):
                used = RECLAIM.replace('time_us=35', f'time_us={us}')
                pair = '\n'.join([used, END[1]] if first else [END[1], used])
                self.mutate(phase, END[1], pair)
                try:
                    result = review(self.g, 'GAME')
                    self.assertTrue(result['clean_exit_and_reclamation'])
                    self.assertTrue(result['unassisted_exit_and_reclamation'])
                    self.assertEqual(result['reclamation_method'], 'unassisted')
                    self.assertEqual(result['reclaim']['session'], 2)
                    self.assertEqual(result['unused']['session'], 1)
                    self.assertEqual(result['close_to_reclaim_us'], us - 21)
                    self.assertEqual(result['process_exit_to_reclaim_us'], us - 25)
                finally:
                    self.mutate(phase, pair, END[1])

    def test_collect_used_receipt_conflicts(self):
        self.assertEqual(self.run_guest(policy='collect'), 0)
        phase = 'after-final-close'
        used = RECLAIM.replace('time_us=35', 'time_us=23')
        pair = END[1] + '\n' + used
        for changed in [used, pair + '\n' + used, used + '\n' + END[1],
                        pair.replace('us=23', 'us=26'), pair.replace('us=23', 'us=20'),
                        pair.replace('team=346', 'team=347'),
                        pair.replace('id=2', 'id=3'), pair.replace('vm_pins=0', 'vm_pins=1'),
                        pair.replace('last_admitted_queue=1', 'last_admitted_queue=2'),
                        pair.replace('last_admitted_sequence=1', 'last_admitted_sequence=2'),
                        pair.replace('device_used=1', 'device_used=0'),
                        RESET + '\n' + pair, pair + '\n' + LAST,
                        'KERN: private RCS client submit begin queue=2\n' + pair]:
            with self.subTest(changed=changed):
                self.mutate(phase, END[1], changed)
                try:
                    with self.assertRaises(ValueError):
                        review(self.g, 'GAME')
                finally:
                    self.mutate(phase, changed, END[1])
        self.mutate(phase, END[1], pair)
        (self.g / 'quiesce.log').write_text('unexpected transition')
        with self.assertRaises(ValueError):
            review(self.g, 'GAME')

    def test_collect_rotated_opening_reset(self):
        self.assertEqual(self.run_guest(policy='collect'), 0)
        phase = 'after-final-close'
        self.mutate(phase, '\n'.join(HEAD) + '\n', '')
        used = RECLAIM.replace('time_us=35', 'time_us=23')
        self.mutate(phase, END[1], END[1] + '\n' + used)
        self.assertTrue(review(self.g, 'GAME')['unassisted_exit_and_reclamation'])
        self.mutate('sustained-start', HEAD[-1], HEAD[-1] + '\n' + RESET)
        with self.assertRaisesRegex(ValueError, 'reset in opening capture'):
            review(self.g, 'GAME')

    def test_collect_rejection_cannot_be_success(self):
        self.assertEqual(self.run_guest(True, 'collect'), 1)
        used = RECLAIM.replace('time_us=35', 'time_us=23')
        self.mutate('after-final-close', END[1], END[1] + '\n' + used)
        result = review(self.g, 'GAME')
        self.assertTrue(result['reclaimed'])
        self.assertEqual(result['reclamation_method'], 'unassisted')
        self.assertFalse(result['game_idle_succeeded'])
        self.assertFalse(result['clean_exit_and_reclamation'])
        self.assertFalse(result['unassisted_exit_and_reclamation'])

    def test_collect_used_before_close(self):
        self.assertEqual(self.run_guest(policy='collect'), 0)
        used = RECLAIM.replace('time_us=35', 'time_us=21')
        self.mutate('after-final-close', END[0], used + '\n' + END[0])
        with self.assertRaisesRegex(ValueError, 'receipt precedes device close'):
            review(self.g, 'GAME')

    def test_collect_conflicting_transition(self):
        self.assertEqual(self.run_guest(policy='collect'), 0)
        used = RECLAIM.replace('time_us=35', 'time_us=23')
        self.mutate('after-final-close', END[1], END[1] + '\n' + used)
        log = self.g / 'probe.log'
        original = log.read_text()
        for altered in ['', 'TRANSITION mode=success\nCOLLECT_ONLY', 'COLLECT_ONLY\nCOLLECT_ONLY']:
            log.write_text(original.replace('COLLECT_ONLY', altered))
            with self.assertRaisesRegex(ValueError, 'collect-only evidence'):
                review(self.g, 'GAME')

    def test_unused_reclaim_time(self):
        self.assertEqual(self.run_guest(policy='collect'), 0)
        phase = 'after-final-close'
        for us in (11, 20, 21, 25, 26):
            with self.subTest(us=us):
                changed = END[1].replace('time_us=22', f'time_us={us}')
                self.mutate(phase, END[1], changed)
                try:
                    if us in (21, 25):  # Equal close or exit timestamps are valid.
                        self.assertEqual(review(self.g, 'GAME')['unused']['time_us'], us)
                    else:
                        with self.assertRaisesRegex(ValueError, 'wrong unused session time'):
                            review(self.g, 'GAME')
                finally:
                    self.mutate(phase, changed, END[1])

    def test_unused_reclaim_order_after_rotation(self):
        self.assertEqual(self.run_guest(), 0)
        for phase in ('after-final-close', 'after-quiescence'):
            self.mutate(phase, '\n'.join(HEAD) + '\n', '')
            self.mutate(phase, '\n'.join(END), '\n'.join(reversed(END)))
        with self.assertRaisesRegex(ValueError, 'unused session reclaim before close'):
            review(self.g, 'GAME')

    def test_rejection_stays_failed(self):
        self.assertEqual(self.run_guest(True), 1)
        r = review(self.g, 'GAME')
        self.assertTrue(r['reclaimed'])
        self.assertFalse(r['game_idle_succeeded'])
        self.assertEqual(r['game_exit'], 1)
        self.assertEqual(r['reclamation_method'], 'reset-assisted')
        self.assertFalse(r['unassisted_exit_and_reclamation'])
        self.assertFalse(r['clean_exit_and_reclamation'])

    def test_partial_init_cannot_report_balanced_frames(self):
        self.assertEqual(self.run_guest(True), 1)
        self.assertEqual(review(self.g, 'GAME')['renderer_frames'], dict(status='missing'))
        with (self.g / 'engine.log').open('a') as log:
            log.write('Vulkan frame diagnostics: submit=1 completion=1 present=1\n')
        result = review(self.g, 'GAME')
        self.assertEqual(result['renderer_frames'], dict(status='invalid'))
        self.assertEqual(result['reclamation_method'], 'reset-assisted')

    def test_collect_only(self):
        self.assertEqual(self.run_guest(True, 'collect'), 1)
        self.assertFalse((self.base / 'called').exists())
        self.assertFalse(review(self.g, 'GAME')['reclaimed'])

    def test_wrong_policy(self):
        self.assertNotEqual(self.run_guest(True, 'controlled-success'), 0)
        self.assertFalse((self.base / 'called').exists())

    def test_wrong_session(self):
        self.assertNotEqual(self.run_guest(True, mutate=('time_us=13 session=2',
                                                        'time_us=13 session=3')), 0)
        self.assertFalse((self.base / 'called').exists())

    def test_repeated_rejection(self):
        self.assertNotEqual(self.run_guest(True, mutate=(REJECTION[0], REJECTION[0] + '\n' +
                                                        OWNER + REJECTION[0])), 0)
        self.assertFalse((self.base / 'called').exists())

    def test_live_team(self):
        self.assertNotEqual(self.run_guest(live=True), 0)
        self.assertFalse((self.base / 'called').exists())

    def test_fault(self):
        self.assertNotEqual(self.run_guest(True, mutate=('owner_faulted=0', 'owner_faulted=1')), 0)
        self.assertFalse((self.base / 'called').exists())

    def test_failed_quiesce(self):
        self.assertNotEqual(self.run_guest(transition_fail=True), 0)
        self.assertEqual((self.base / 'called').read_text(), 'quiesce\n')
        with self.assertRaises(ValueError):
            review(self.g, 'GAME')

    def test_corrupt_receipts(self):
        self.assertEqual(self.run_guest(), 0)
        for phase, old, new in [
                ('after-final-close', 'cookie_match=1', 'cookie_match=0'),
                ('after-final-close', 'ticket=1', 'ticket=0'),
                ('after-final-close', 'root_lease=1', 'root_lease=0'),
                ('after-final-close', 'team=346', 'team=345'),
                ('after-final-close', 'status=0 time_us=21', 'status=0 time_us=8'),
                ('after-quiescence', RESET, 'no reset'),
                ('after-quiescence', RESET, 'renkumark workload start token=NEXT\n' + RESET),
                ('after-quiescence', RESET, LAST + '\n' + RESET),
                ('after-quiescence', RESET, RESET + '\n' + RESET),
                ('after-quiescence', RECLAIM, RECLAIM.replace('id=2', 'id=1')),
                ('after-quiescence', RECLAIM, RECLAIM.replace('sequence=1', 'sequence=2')),
                ('after-quiescence', RECLAIM, RECLAIM.replace('bindings=0', 'bindings=1')),
                ('after-quiescence', RECLAIM, '<DROP>\n' + RECLAIM)]:
            with self.subTest(phase=phase, change=new):
                self.mutate(phase, old, new)
                with self.assertRaises(ValueError):
                    review(self.g, 'GAME')
                self.mutate(phase, new, old)
        self.assertTrue(review(self.g, 'GAME')['reclaimed'])

    def test_unmatched_submit_after_close(self):
        self.assertEqual(self.run_guest(), 0)
        begin = 'KERN: private RCS client submit begin queue=2 sequence=2 image_built=1 image_bound=1'
        self.mutate('after-quiescence', RESET, begin + '\n' + RESET)
        with self.assertRaisesRegex(ValueError, 'intervening work'):
            review(self.g, 'GAME')
        self.mutate('after-final-close', END[0], END[0] + '\n' + begin)
        with self.assertRaisesRegex(ValueError, 'work after owner close'):
            review(self.g, 'GAME')

    def test_missing_ticket(self):
        self.assertNotEqual(self.run_guest(mutate=('event=ticket_release', 'event=other')), 0)
        self.assertFalse((self.base / 'called').exists())

    def test_wrong_exit_or_idle(self):
        self.assertEqual(self.run_guest(), 0)
        (self.g / 'engine.log').write_text('Vulkan teardown device idle wait: VkResult=-4\n')
        with self.assertRaises(ValueError):
            review(self.g, 'GAME')

    def test_rotation_and_tampering(self):
        self.assertEqual(self.run_guest(), 0)
        # A successful launch can outlive its opening marker. The closing and
        # post-transition snapshots must still bind to the same final receipt.
        for phase in ['after-final-close', 'after-quiescence']:
            self.mutate(phase, '\n'.join(HEAD) + '\n', '')
        self.assertTrue(review(self.g, 'GAME')['reclaimed'])
        (self.g / 'session-lifecycle/after-final-close/syslog').write_text('tampered')
        with self.assertRaises(ValueError):
            review(self.g, 'GAME')

    def test_changed_close_time(self):
        self.assertEqual(self.run_guest(), 0)
        self.mutate('after-quiescence', 'status=0 time_us=21', 'status=0 time_us=20')
        with self.assertRaises(ValueError):
            review(self.g, 'GAME')

    def test_operator_identity(self):
        self.assertEqual(self.run_guest(), 0)
        h = 'a' * 64
        (self.base / 'detached-image.sha256').write_text(h + '  /data/example.img\n')
        (self.base / 'on-read.txt').write_text(
            '2026-01-01T00:00:00+00:00 True confirmed persistent-session readback\n')
        (self.base / 'operator-result.txt').write_text(
            f'bfs_exit=0\nimage_sha_before_boot={h}\nphysical_run_error=None\n')
        (self.base / 'after-run.img').write_bytes(b'host control')
        (self.base / 'after-run.sha256').write_text(
            hashlib.sha256(b'host control').hexdigest() + '  after-run.img\n')
        self.assertTrue(operator_review(self.base, 'GAME', h)['reclaimed'])
        with self.assertRaises(ValueError):
            operator_review(self.base, 'GAME', 'b' * 64)
        (self.base / 'after-run.img').write_bytes(b'mutation')
        with self.assertRaises(ValueError):
            operator_review(self.base, 'GAME', h)


if __name__ == '__main__':
    unittest.main()
