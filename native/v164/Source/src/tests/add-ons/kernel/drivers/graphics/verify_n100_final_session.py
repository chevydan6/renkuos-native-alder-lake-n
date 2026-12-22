#!/usr/bin/env python3
"""Verify the final RenkuMark team's close/reclaim receipts on a single boot."""

import argparse
import hashlib
import json
import re
from pathlib import Path
from validate_n100_lifecycle_receipt import parse_kernel_reclaim_line


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_capture(root, phase):
    folder = root / 'session-lifecycle' / phase
    token = (folder / 'capture.token').read_text().strip()
    require(re.fullmatch(re.escape(phase) + r'-\d{8}T\d{6}Z-\d+', token),
            f'invalid {phase} token')
    files = {}
    for row in (folder / 'archive.sha256').read_text().splitlines():
        digest, name = row.split()
        require(name == 'capture.token' or re.fullmatch(r'syslog(?:\.[1-9]\d*)?', name),
                'unexpected archive entry')
        data = (folder / name).read_bytes()
        require(name not in files and hashlib.sha256(data).hexdigest() == digest,
                f'{phase} checksum mismatch for {name}')
        files[name] = data
    require('syslog' in files and 'capture.token' in files, 'incomplete archive')
    require(set(files) == {p.name for p in folder.iterdir() if p.name != 'archive.sha256'},
            'unlisted archive entries')
    del files['capture.token']
    lines = []
    for name in sorted(files, key=lambda n: int(n.partition('.')[2] or 0), reverse=True):
        lines.extend(files[name].decode(errors='replace').splitlines())
    bound = f'renkumark session capture token={token}'
    ends = [i for i, line in enumerate(lines) if line.endswith(bound)]
    require(len(ends) == 1, f'{phase} capture marker missing or repeated')
    return lines[:ends[0] + 1], bound


CLOSE = re.compile(r'\bKERN: intel_memory_owner: device-used buffer session close requested id=(\d+) team=(\d+)(?: status=0 time_us=[0-9]{1,20})?$')
RECLAIM = re.compile(r'\bKERN: intel_memory_owner: device-used buffer session reclaimed id=(\d+)$')
RESET = 'KERN: intel_memory_owner: private RCS reset and TLB invalidation confirmed'
LIFECYCLE_EVENT = re.compile(
    r'\bKERN: intel_memory_owner: lifecycle event=([a-z_]+) (.*)$')


def audit(root):
    probe = (root / 'probe.log').read_text()
    begins = re.findall(r'^BEGIN ([-\w]+) ', probe, re.M)
    end_rows = re.findall(r'^END ([-\w]+) (-?\d+) ', probe, re.M)
    ends = [row[0] for row in end_rows]
    require(begins and begins == ends, 'incomplete or ambiguous workload launch sequence')
    require('WORKLOAD_FAILURES 0' in probe.splitlines(), 'suite reports workload failures')
    require(probe.splitlines().count('RUN_MODE qualification+sustained') == 1,
            'suite did not enter the sustained RM001 run')
    require(end_rows[-1] == ('RM001-sustained', '0'),
            'final launch is not a successful RM001 sustained run')
    last = ends[-1]
    team = int((root / f'{last}.team').read_text())
    launch = (root / f'{last}.launch').read_text().strip()
    require(team > 0 and re.fullmatch(re.escape(last) + r'-\d{8}T\d{6}Z-' + str(team), launch),
            'launch token disagrees with recorded team')
    before, before_end = read_capture(root, 'after-final-close')
    after, _ = read_capture(root, 'after-quiescence')
    sustained_start_path = root / 'session-lifecycle' / 'sustained-start'
    started = None
    start_observation = []
    if sustained_start_path.exists():
        started, _ = read_capture(root, 'sustained-start')
        starts = [i for i, line in enumerate(started)
                  if line.endswith(f'renkumark workload start token={launch}')]
        require(len(starts) == 1,
                'missing or repeated sustained-start marker for final workload')
        start_observation = started[starts[0] + 1:]
    else:
        starts = [i for i, line in enumerate(before)
                  if line.endswith(f'renkumark workload start token={launch}')]
        require(len(starts) == 1, 'missing or repeated start marker for final workload')
    overlaps = [i for i, line in enumerate(after) if line.endswith(before_end)]
    require(len(overlaps) == 1, 'later capture does not retain first capture boundary')
    recent = list(before) if started is not None else before[starts[0] + 1:]
    boundary = len(recent)
    recent.extend(after[overlaps[0] + 1:])
    observation = start_observation + recent
    require(not any('acpi_init: found ACPI RSDP' in line for line in observation),
            'a reboot interrupts the observation')
    other_workloads = [line for line in observation
        if 'renkumark workload start token=' in line
        and not line.endswith(f'renkumark workload start token={launch}')]
    require(not other_workloads,
            'an additional workload interrupts the final-session observation')
    closes = {}
    released = {}
    detailed_reclaims = {}
    confirmed = []
    for i, line in enumerate(recent):
        close = CLOSE.search(line)
        if close and int(close[2]) == team:
            session = int(close[1])
            require(session not in closes, 'duplicate device close for final team')
            closes[session] = i
        if line.endswith(RESET):
            confirmed.append(i)
        legacy = RECLAIM.search(line)
        if 'KERN: intel_memory_owner: buffer session reclaimed ' in line:
            record = parse_kernel_reclaim_line(line)
            session = record['session']
            if session not in closes:
                continue
            require(record['team'] == team and record['device_used'] == 1,
                    'reclaimed session has wrong team or device usage')
            require(not any(record[key] for key in ('queue_handles', 'queue_instances',
                    'tickets', 'roots', 'bindings', 'pins', 'pages', 'objects')),
                    'reclaim reports retained resources')
            detailed_reclaims.setdefault(session, []).append(record)
        elif legacy:
            session = int(legacy[1])
        else:
            continue
        if session in closes:
            require(session not in released, 'duplicate final-session reclamation')
            released[session] = i
    require(closes, 'no owner close receipt identifies a device-used session for the final team')
    require(all(i < boundary for i in closes.values()), 'final close outside first capture')
    require(set(released) == set(closes), f'missing reclaim for sessions {sorted(closes.keys() - released.keys())}')
    result = dict(workload=last, team=team, sessions=[
        dict(id=s, reclamation_phase='after-final-close' if released[s] < boundary else 'after-quiescence',
             reset_confirmed_between_close_and_reclaim=any(closes[s] < i < released[s] for i in confirmed))
        for s in sorted(closes)])
    if started is not None:
        session_opens = []
        queue_creates = []
        for line_index, line in enumerate(start_observation):
            event = LIFECYCLE_EVENT.search(line)
            if event is None:
                continue
            fields = dict(re.findall(r'([A-Za-z_][A-Za-z0-9_]*)=([^\s]+)', event.group(2)))
            if fields.get('team') != str(team):
                continue
            fields['_line_index'] = str(line_index)
            if event.group(1) == 'session_open':
                session_opens.append(fields)
            elif event.group(1) == 'queue_create':
                queue_creates.append(fields)
        require(session_opens, 'sustained-start capture lacks session_open for final team')
        require(queue_creates, 'sustained-start capture lacks queue_create for final team')
        # A team may open a device-unused session before the device-used one.
        # Queue creation selects the active owner session and queue.
        active = [q for q in queue_creates
                  if any(s.get('session') == q.get('session')
                      and int(s['_line_index']) < int(q['_line_index'])
                      for s in session_opens)]
        require(len(active) == len(queue_creates) == 1 and len(session_opens) == len({row['session'] for row in session_opens}),
                'sustained-start must identify exactly one queue for an opened team session')
        active_session = int(active[0]['session'])
        active_queue = int(active[0]['queue'])
        require(set(closes) == {active_session},
                'final close does not identify the sustained-start active session')
        lifecycle = []
        for line_index, line in enumerate(recent):
            event = LIFECYCLE_EVENT.search(line)
            if event is None:
                continue
            fields = dict(re.findall(r'([A-Za-z_][A-Za-z0-9_]*)=([^\s]+)', event.group(2)))
            if fields.get('team') == str(team) and fields.get('session') == str(active_session):
                lifecycle.append({'event': event.group(1), 'line_index': line_index, **fields})
        active_events = [row for row in lifecycle
                         if row.get('queue') == str(active_queue)]
        submits = [row for row in active_events if row['event'] == 'transaction_submit']
        retires = [row for row in active_events if row['event'] == 'transaction_retire']
        require(submits, 'final active session has no matching transaction_submit receipt')
        require(retires, 'final active session has no matching transaction_retire receipt')
        retired = []
        for submit in submits:
            transaction = submit.get('transaction')
            ticket = submit.get('ticket')
            matching = [row for row in retires
                        if row.get('transaction') == submit.get('transaction')
                        and row.get('ticket') == submit.get('ticket')]
            completes = [row for row in active_events if row['event'] == 'gpu_complete'
                and row.get('transaction') == transaction
                and row.get('root_lease') == submit.get('root_lease')
                and row.get('cookie_match') == '1'
                and row.get('idle_clear') == '1'
                and row.get('tlb_invalidated') == '1'
                and row.get('cookie_sequence') == submit.get('sequence')]
            if len(matching) != 1 or len(completes) != 1:
                continue
            retire = matching[0]
            complete_event = completes[0]
            cookie = int(complete_event['cookie'])
            cookie_complement = int(complete_event['cookie_complement'])
            complete = (cookie > 0 and cookie <= 0xffffffff
                and cookie_complement == ((~cookie) & 0xffffffff)
                and retire.get('cookie') == complete_event.get('cookie'))
            root_releases = [row for row in active_events if row['event'] == 'root_release'
                and row.get('transaction') == transaction
                and row.get('root_lease') == submit.get('root_lease')]
            ticket_releases = [row for row in active_events if row['event'] == 'ticket_release'
                and row.get('transaction') == transaction
                and row.get('ticket') == ticket]
            if complete and len(root_releases) == 1 and len(ticket_releases) == 1:
                ordered = [submit['line_index'], complete_event['line_index'],
                    root_releases[0]['line_index'], retire['line_index'],
                    ticket_releases[0]['line_index']]
                if (ordered != sorted(ordered) or len(set(ordered)) != len(ordered)
                        or ordered[-1] >= closes[active_session]):
                    continue
                retired.append({'transaction': int(transaction), 'ticket': int(ticket),
                    'queue': active_queue, 'session': active_session,
                    'sequence': int(submit['sequence']),
                    'submit': True, 'gpu_complete': True, 'root_release': True,
                    'transaction_retire': True, 'ticket_release': True,
                    'ordered_lifecycle_line_indexes': ordered,
                    'cookie': cookie, 'cookie_complement': cookie_complement})
        require(retired,
                'active queue lacks an ordered submit/complete/root-release/retire/ticket-release chain with a valid cookie')
        require(len(submits) == len(retires) == len(retired) == 1,
                'expected unique final transaction at session close')
        require(active_session in detailed_reclaims, 'missing detailed active session reclaim')
        records = detailed_reclaims[active_session]
        require(len(records) == 1, 'active session has duplicate detailed reclaim records')
        reclaim = records[0]
        require(reclaim['queue'] == active_queue,
                'detailed reclaim last_admitted_queue differs from sustained-start queue')
        require(any(row['transaction'] == reclaim['sequence'] for row in retired),
                'detailed reclaim last_admitted_sequence has no matching retired transaction')
        result['sustained_start'] = {
            'marker': launch,
            'session': active_session,
            'queue': active_queue,
            'session_open_count': len(session_opens),
            'transaction_retirements': retired,
            'evidence_note': 'start marker/session/queue are from sustained-start; final receipts are correlated by team/session/queue/transaction/ticket across the later capture',
        }
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('results', type=Path)
    parser.add_argument('--require-reset', action='store_true',
                        help='require a confirmed RCS reset between each final close and reclamation')
    args = parser.parse_args()
    try:
        receipt = audit(args.results)
        if args.require_reset:
            require(all(s['reset_confirmed_between_close_and_reclaim'] for s in receipt['sessions']),
                    'final reclamation lacks an intervening confirmed reset')
    except (OSError, ValueError) as error:
        print(json.dumps({'verified': False, 'reason': str(error)}))
        raise SystemExit(1)
    print(json.dumps({'verified': True, **receipt}, indent=2))
