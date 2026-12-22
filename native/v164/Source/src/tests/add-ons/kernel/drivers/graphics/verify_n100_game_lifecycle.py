#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Correlate a single game launch and its owner's final reclamation receipts.

Run on a verified operator extraction. Exit 0 proves successful exit, idle
and reclamation. Check reclamation_method for reset assistance. A rejected
game remains a failure even when cleanup succeeds. This does not evaluate rendering, player input or level content.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

from validate_n100_lifecycle_receipt import parse_kernel_reclaim_line
from verify_n100_final_session import read_capture, require, RESET


OWNER = 'KERN: intel_memory_owner: '
RECLAIM = OWNER + 'buffer session reclaimed '
CLOSE = OWNER + 'device-used buffer session close requested '
BEGIN = 'KERN: private RCS client submit begin '
RESULT = 'KERN: private RCS transaction result '
ERROR = OWNER + 'private RCS submit failed '
TRACE = OWNER + 'private RCS draw preflight trace '
EVENT = OWNER + 'lifecycle event='
ORDER = ['transaction_submit', 'gpu_complete', 'root_release',
         'transaction_retire', 'ticket_release']
POLICIES = ('collect', 'controlled-reject', 'controlled-success', 'controlled-either')
IDLE = 'Vulkan teardown device idle wait'


def renderer_frames(lines, idle):
    """Read Q2-050's single teardown report independently of owner receipts."""
    prefix = 'Vulkan frame diagnostics'
    reports = [(i, line) for i, line in enumerate(lines) if prefix in line]
    if not reports:
        return dict(status='missing')
    if idle != IDLE + ': VkResult=0' or len(reports) != 1 or reports[0][0] <= lines.index(idle):
        return dict(status='invalid')
    match = re.fullmatch(prefix + r': submit=([0-9]{1,20}) completion=([0-9]{1,20}) '
                         r'present=([0-9]{1,20})', reports[0][1])
    if not match:
        return dict(status='invalid')
    submit, completion, present = map(int, match.groups())
    if not 0 < submit < 2**64 or max(completion, present) > submit:
        return dict(status='invalid')
    return dict(status='balanced' if submit == completion == present else 'unbalanced',
                submit=submit, completion=completion, present=present)


def digest(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def single(items, description):
    values = list(items)
    require(len(values) == 1, f'expected one {description}, got {len(values)}')
    return values[0]


def index(lines, marker):
    return single((i for i, line in enumerate(lines) if line.endswith(marker)), marker)


def fields(line, prefix):
    require(line.startswith(prefix), 'unexpected record prefix')
    out = {}
    for item in line[len(prefix):].split():
        k, value = item.split('=', 1)
        require(k and value and k not in out, f'ambiguous field {k}')
        out[k] = int(value) if re.fullmatch('-?[0-9]+', value) else value
    return out


def status(root, action, old_state, new_state, generation, completed):
    lines = (root / (action + '.log')).read_text().splitlines()
    require(len(lines) == 3 and lines[1] == f'action={action} ioctl_return=0',
            f'invalid {action} status')
    for line, prefix, state, gen in [(lines[0], 'before ', old_state, generation),
                                     (lines[2], 'after ', new_state,
                                      generation + int(action == 'resume'))]:
        record = fields(line, prefix)
        require(record == dict(state=state, generation=gen, clients=1, sequence=1,
                               completed=completed, failed=0, last_status=0),
                f'unexpected {action} lifecycle report')


def check_zero(line, session, team, queue, transaction):
    item = parse_kernel_reclaim_line(line)
    expected = dict(session=session, team=team, device_used=int(queue != 0),
                    queue=queue, sequence=transaction, queue_handles=0,
                    queue_instances=0, tickets=0, roots=0, bindings=0,
                    pins=0, pages=0, objects=0)
    require(item.get('time_us', 0) > 0 and item == dict(expected, time_us=item['time_us']),
            'reclaim identity or counters do not match')
    return item


def check_retirement(events, identity, last):
    require([e['event'] for e in events] == ORDER, 'missing final transaction chain')
    submit, complete, release, retire, ticket = events
    for e in events:
        require(all(e[k] == v for k, v in identity.items()) and
                e['transaction'] == last['queue'], 'transaction identity mismatch')
    require(submit['sequence'] == complete['cookie_sequence'] == last['sequence'] and
            submit['ticket'] == retire['ticket'] == ticket['ticket'] > 0 and
            submit['root_lease'] == complete['root_lease'] == release['root_lease'] > 0,
            'submission, ticket or root mismatch')
    require(0 < complete['cookie'] == retire['cookie'] <= 0xffffffff and
            complete['cookie_complement'] == (complete['cookie'] ^ 0xffffffff)
            and complete['cookie_match'] == complete['idle_clear'] ==
            complete['tlb_invalidated'] == 1, 'invalid completion proof')


def check_exit_receipts(root, probe, lines, closed_at, receipts, unused, identity, last, close, end):
    """Check both sessions in the close capture without a reset or successor."""
    require(re.fullmatch(r'GAME_START name=\w+ policy=collect us=\d+\n'
                         r'GAME_EXIT code=\d+ us=\d+\nSTART_CAPTURE status=\d+\nCOLLECT_ONLY\n',
                         probe) and not any((root / path).exists() for path in
                                            ('quiesce.log', 'resume.log',
                                             'session-lifecycle/after-quiescence')),
            'unexpected transition or incomplete collect-only evidence')
    require(not any(line.startswith(RECLAIM) for line in lines[:closed_at]),
            'receipt precedes device close')
    require(not any(line.startswith((OWNER, 'KERN: private RCS '))
                    and not line.startswith(RECLAIM) for line in lines[closed_at + 1:]),
            'unexpected owner activity during exit')
    final_result = max(i for i, line in enumerate(lines) if line.startswith(RESULT))
    require(not any(line.startswith(BEGIN) for line in lines[final_result + 1:]),
            'submission after final result')
    # Either session may be reaped first. Check timestamps in log order.
    records = {}
    previous = close['time_us']
    for line in receipts:
        used = parse_kernel_reclaim_line(line)['device_used']
        require(used not in records, 'duplicate session receipt')
        if used:
            record = check_zero(line, identity['session'], identity['team'],
                                identity['queue'], last['queue'])
        else:
            record = check_zero(line, unused['session'], identity['team'], 0, 0)
        require(previous <= record['time_us'] <= end, 'reclaim order or time outside game exit')
        previous = record['time_us']
        records[used] = record
    return records[0], records[1]


def review(root, label, *, sequence_offset=0):
    require(re.fullmatch('[A-Za-z0-9_]+', label), 'invalid label')
    team = int((root / f'{label}.team').read_text())
    launch = (root / f'{label}.launch').read_text().strip()
    require(team > 0 and re.fullmatch(label + r'-\d{8}T\d{6}Z-' + str(team), launch),
            'team or launch mismatch')
    require((root / f'{label}.argv').read_text() == './launch-first-level.sh\n',
            'wrong game launcher')
    probe = (root / 'probe.log').read_text()
    starts = re.findall(r'^(?:GAME_START name=(\w+) policy=([\w-]+)|START) us=(\d+)$',
                        probe, re.M)
    name, policy, start = single(starts, 'launch start')
    start = int(start)
    code, end = map(int, single(re.findall(r'^GAME_EXIT code=(\d+) us=(\d+)$', probe, re.M),
                                'game exit'))
    require(0 < start < end, 'invalid game timing')
    if name:
        require(name == label and policy in POLICIES and
                (root / 'transition.policy').read_text() == policy + '\n' and
                (root / f'{label}.status').read_text() == str(code) + '\n',
                'wrong launch policy or exit code')
    else:
        policy = 'collect'
    teams = (root / 'teams-after.log').read_text().splitlines()
    require(len(teams) > 1 and teams[0].split() == ['Team', 'Id', '#Threads', 'Gid', 'Uid'],
            'missing team list')
    for line in teams[1:]:
        row = line.rsplit(None, 4)
        require(len(row) == 5 and int(row[1]) != team and
                not re.search(r'(^|/)quake2( |$)', row[0]), 'game team still alive')
    engine = (root / 'engine.log').read_text(errors='replace').splitlines()
    idle = single((line for line in engine if IDLE in line), 'device idle result')
    if code == 0 and idle == IDLE + ': VkResult=0':
        mode = 'success'
    elif code == 1 and idle == IDLE + ' (partial init): VkResult=-4':
        mode = 'reject'
    else:
        raise ValueError('uncategorized exit or device idle result')

    close_lines, close_token = read_capture(root, 'after-final-close')
    open_lines = close_lines
    if (root / 'session-lifecycle/sustained-start').exists():
        open_lines, _ = read_capture(root, 'sustained-start')
    marker = 'renkumark workload start token=' + launch
    begin = index(open_lines, marker)
    require(not any('<DROP>' in l or 'renkumark workload start token=' in l
                    for l in open_lines[begin + 1:]), 'ambiguous opening capture')
    opened = [fields(l, OWNER + 'lifecycle ') for l in open_lines[begin + 1:]
              if l.startswith((EVENT + 'session_open ', EVENT + 'queue_create '))]
    require([e['event'] for e in opened] == ['session_open', 'session_open', 'queue_create'],
            'expected probe, device and one private queue')
    unused, active, queue = opened
    require(all(e['team'] == team for e in opened) and
            0 < unused['session'] < active['session'] == queue['session'] and
            queue['queue'] > 0, 'wrong session or queue identity')
    session = active['session']
    identity = dict(session=session, team=team, queue=queue['queue'])
    # Syslog may rotate many times during gameplay. Require a unique current
    # launch in the opening receipt and a timed matching close in the tail.
    prefix_present = any(marker in l for l in close_lines)
    if prefix_present:
        close_lines = close_lines[index(close_lines, marker) + 1:]
    elif mode == 'reject':
        raise ValueError('rejected preflight requires a contiguous launch log')
    require(not any('renkumark workload start token=' in l or '<DROP>' in l
                    for l in close_lines), 'intervening launch or dropped messages')
    tail_open = [fields(l, OWNER + 'lifecycle ') for l in close_lines
                 if l.startswith((EVENT + 'session_open ', EVENT + 'queue_create '))]
    require((tail_open == opened) if prefix_present else not tail_open,
            'unexpected additional opening records')
    require(not any(l == RESET for l in close_lines), 'unexpected reset before close')
    closes = [fields(l, CLOSE) for l in close_lines if l.startswith(CLOSE)]
    close = single(closes, 'device close')
    require(close['id'] == session and close['team'] == team and close['status'] == 0,
            'close mismatch')
    results = [fields(l, RESULT) for l in close_lines if l.startswith(RESULT)]
    require(results, 'missing transactions')
    for r in results:
        require(r['stage'] == 8 and r['error'] == r['resources_retained'] == 0
                and r['output_written'] in (0, 1) and all(r[k] == 1 for k in
                ('ok', 'outcome', 'published', 'activated', 'switched_away', 'cookie',
                 'idle_error_clear', 'tlb_invalidated', 'root_retired', 'root_released')),
                'unsuccessful transaction')
    last = results[-1]
    require(last['queue'] >= len(results) and
            all(r['sequence'] == sequence_offset + r['queue'] and r['queue'] == last['queue'] - i
                for i, r in enumerate(reversed(results))), 'unexpected transaction numbering')
    closed_at = single((i for i, line in enumerate(close_lines) if line.startswith(CLOSE)),
                       'close position')
    require(not any(l.startswith((BEGIN, RESULT, EVENT, TRACE, ERROR))
                    for l in close_lines[closed_at + 1:]), 'work after owner close')
    errors = [l for l in close_lines if l.startswith(ERROR)]
    if mode == 'reject':
        failure = fields(single(errors, 'failed preflight'), ERROR)
        require(failure['status'] < 0 and failure['stage'] == 'preflight' and
                failure['diagnostic'] == 36 and failure['retire_active'] == 1 and
                all(failure[k] == 0 for k in ['image_built', 'image_bound', 'owner_faulted', 'setup']),
                'failure is not a bounded preflight rejection')
        trace_line = single((l for l in close_lines if l.startswith(TRACE)), 'trace')
        trace = fields(trace_line, TRACE)
        require(max(i for i, l in enumerate(close_lines) if l.startswith(RESULT))
                < close_lines.index(trace_line) < close_lines.index(errors[0]) < closed_at,
                'rejection order mismatch')
        require(trace['queue'] == queue['queue'] and trace['status'] == failure['status']
                and last['queue'] == len(results), 'preflight identity mismatch')
    else:
        require(not errors, 'unexpected failed preflight')
    chain = [fields(l, OWNER + 'lifecycle ') for l in close_lines if l.startswith(EVENT)
             and not l.startswith((EVENT + 'session_open ', EVENT + 'queue_create '))]
    if mode == 'success' or chain:
        check_retirement(chain, identity, last)
    else:
        require(all(r['output_written'] == 0 for r in results), 'missing data transfer receipt')
    times = [start] + [v['time_us'] for v in opened + chain + [close]] + [end]
    require(times == sorted(times), 'guest event timestamps out of order')
    receipts = [line for line in close_lines if line.startswith(RECLAIM)]
    during_exit = bool(name) and policy == 'collect' and len(receipts) == 2
    if during_exit:
        require(not any(l.startswith(RESET) for l in open_lines[begin + 1:]),
                'unexpected reset in opening capture')
        unused_record, used_record = check_exit_receipts(
            root, probe, close_lines, closed_at, receipts, unused, identity, last, close, end)
    else:
        reclaimed = single(receipts, 'unused session reclaim')
        unused_record = check_zero(reclaimed, unused['session'], team, 0, 0)
        require(close_lines.index(reclaimed) > closed_at, 'unused session reclaim before close')
        require(close['time_us'] <= unused_record['time_us'] <= end, 'wrong unused session time')
    result = dict(launch=launch, **identity, game_exit=code, process_exit_us=end,
                  renderer_frames=renderer_frames(engine, idle),
                  idle=idle, game_idle_succeeded=mode == 'success',
                  mode=mode, policy=policy, unused=unused_record,
                  last_transaction=last, retained_results=len(results),
                  retirement=chain, close=close, reclaimed=False,
                  reclamation_method='unresolved',
                  unassisted_exit_and_reclamation=False, clean_exit_and_reclamation=False)
    if mode == 'reject':
        result.update(failure=failure, trace=trace)
    if during_exit:
        result.update(reclaimed=True, reclaim=used_record, reclamation_method='unassisted',
                      close_to_reclaim_us=used_record['time_us'] - close['time_us'],
                      process_exit_to_reclaim_us=used_record['time_us'] - end,
                      clean_exit_and_reclamation=mode == 'success',
                      unassisted_exit_and_reclamation=mode == 'success')
        return result
    if not (root / 'session-lifecycle/after-quiescence').exists():
        result['reason'] = 'device session reclamation unresolved'
        return result
    require(policy in ('controlled-' + mode, 'controlled-either'), 'unauthorized branch')
    t = int(single(re.findall(f'^TRANSITION mode={mode} team={team} session={session} '
                              rf'queue={queue["queue"]} us=(\d+)$', probe, re.M), 'transition'))
    u = int(single(re.findall(r'^TRANSITION_END rc=0 us=(\d+)$', probe, re.M), 'transition end'))
    status(root, 'quiesce', 1, 4, 1, last['sequence'])
    status(root, 'resume', 4, 1, 1, last['sequence'])
    lines, token = read_capture(root, 'after-quiescence')
    first = index(lines, close_token)
    overlap = close_lines[closed_at:]
    require(first + 1 >= len(overlap) and
            lines[first + 1 - len(overlap):first + 1] == overlap,
            'close-to-transition overlap changed')
    tail = lines[first + 1:]
    require(len(tail) >= 3 and tail[-1].endswith(token), 'incomplete post-transition archive')
    reset = single((i for i, line in enumerate(tail) if line == RESET), 'confirmed reset')
    pos = single((i for i, line in enumerate(tail) if line.startswith(RECLAIM)),
                 'device session reclaim')
    require(reset < pos and not any(l.startswith((EVENT, CLOSE, BEGIN, RESULT, TRACE, ERROR)) or
            'renkumark workload start token=' in l or '<DROP>' in l for l in tail),
            'invalid close/reset/reclaim order or intervening work')
    record = check_zero(tail[pos], session, team, queue['queue'], last['queue'])
    require(end < t <= record['time_us'] <= u, 'reclaim outside controlled transition')
    result.update(reclaimed=True, reclaim=record, reclamation_method='reset-assisted',
                  close_to_reclaim_us=record['time_us'] - close['time_us'],
                  process_exit_to_reclaim_us=record['time_us'] - end,
                  clean_exit_and_reclamation=mode == 'success')
    return result


def operator_review(folder, label, candidate):
    require(re.fullmatch('[a-f0-9]{64}', candidate), 'invalid candidate digest')
    on = (folder / 'on-read.txt').read_bytes()
    require(on.count(b'\n') == 1 and on.endswith(b' True confirmed persistent-session readback\n'),
            'missing confirmed power-on')
    expected = [f'image_sha_before_boot={candidate}', 'bfs_exit=0', 'physical_run_error=None']
    require(sorted((folder / 'operator-result.txt').read_text().splitlines()) == sorted(expected),
            'wrong candidate or operator failure')
    detached = (folder / 'detached-image.sha256').read_text().split()
    require(len(detached) == 2 and detached[0] == candidate and detached[1].startswith('/data/'),
            'detached readback does not match candidate')
    after = digest(folder / 'after-run.img')
    require((folder / 'after-run.sha256').read_text().split() == [after, 'after-run.img'],
            'wrong returned disk hash')
    boot = hashlib.sha256(candidate.encode() + b'\n' + on).hexdigest()[:24]
    root = folder / 'results'
    result = review(root, label)
    paths = [folder / f for f in ('detached-image.sha256', 'operator-result.txt',
                                  'on-read.txt', 'after-run.sha256')]
    paths += [p for p in root.iterdir() if p.name.startswith(label + '.') or
              p.name in ('engine.log', 'teams-after.log', 'probe.log', 'transition.policy',
                         'quiesce.log', 'resume.log')]
    paths += [p for p in (root / 'session-lifecycle').rglob('*') if p.is_file()]
    result.update(boot_id=label.lower() + '-' + boot, candidate_sha256=candidate,
                  after_run_sha256=after, files={str(p.relative_to(folder)): digest(p)
                                                for p in sorted(paths)})
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('operator', type=Path)
    parser.add_argument('label')
    parser.add_argument('candidate_sha256')
    args = parser.parse_args()
    try:
        receipt = operator_review(args.operator, args.label, args.candidate_sha256)
    except (ValueError, KeyError, IndexError, OSError, TypeError) as error:
        print(json.dumps(dict(clean_exit_and_reclamation=False, error=str(error))))
        return 2
    print(json.dumps(receipt, indent=2))
    return 0 if receipt['clean_exit_and_reclamation'] else 1


if __name__ == '__main__':
    sys.exit(main())
