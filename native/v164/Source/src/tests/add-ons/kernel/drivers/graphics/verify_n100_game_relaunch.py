#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Verify two short collect-only gameplay lifecycles in one verified extraction.

Requires continuous syslog coverage from the first launch through the
second close. Does not assess rendering, input, or endurance.
"""
import argparse
import json
from pathlib import Path
import re
import sys

from verify_n100_game_lifecycle import (BEGIN, EVENT, OWNER, RESULT, digest, fields, index,
                                        operator_review, read_capture, require, review, single)


START = 'renkumark workload start token='


def continuous_capture(path, phase):
    lines, token = read_capture(path, phase)
    folder = path / 'session-lifecycle' / phase
    generations = sorted(int(p.suffix[1:]) for p in folder.glob('syslog.*'))
    require(generations == list(range(1, len(generations) + 1)), 'missing syslog generation')
    return lines, token


def check_submissions(lines, receipt):
    # Each queue starts at transaction 1. Global image sequences are checked
    # in review(), including the offset inherited from the first launch.
    local = 1
    pending = False
    sequence = lease = None
    opened = False
    for line in lines:
        if line.startswith(EVENT + 'queue_create '):
            opened = True
        elif line.startswith(BEGIN):
            row = fields(line, BEGIN)
            require(opened and not pending and row['queue'] == local and
                    row['image_built'] == row['image_bound'] == 1, 'unpaired submit')
            lease = row.get('root_lease', 0)
            require(lease > 0, 'missing submission lease')
            pending = True
            sequence = row['sequence']
        elif line.startswith(RESULT):
            row = fields(line, RESULT)
            require(pending and row['queue'] == local and row['sequence'] == sequence,
                    'unpaired transaction result')
            pending = False
            local += 1
        elif line.startswith(EVENT + 'transaction_submit '):
            require(not pending and local == receipt['retained_results'] + 1,
                    'final lifecycle chain before last result')
    require(not pending and local == receipt['retained_results'] + 1,
            'incomplete transaction history')
    require(lease == receipt['retirement'][0]['root_lease'], 'final lease mismatch')


def interval(path, receipt):
    require(receipt['unassisted_exit_and_reclamation'], 'missing unassisted successful exit')
    lines, token = continuous_capture(path, 'after-final-close')
    start = index(lines, START + receipt['launch'])
    # With a separate opening capture, verify its exact overlap as well.
    require(receipt['session'] == receipt['unused']['session'] + 1, 'skipped session')
    check_submissions(lines[start + 1:], receipt)
    has_opening = (path / 'session-lifecycle/sustained-start').exists()
    status = single(re.findall(r'^START_CAPTURE status=(\d+)$', (path / 'probe.log').read_text(),
                               re.M), 'opening capture status')
    require((status == '0') == has_opening, 'opening capture status mismatch')
    if has_opening:
        opened, _ = continuous_capture(path, 'sustained-start')
        opening = opened[index(opened, START + receipt['launch']):]
        require(lines[start:start + len(opening)] == opening, 'opening history changed')
    return lines, start, token


def verify(folder, label, next_label, candidate):
    require(label != next_label, 'expected two distinct launch labels')
    first = operator_review(folder, label, candidate)
    root = folder / 'results'
    second_root = root / 'relaunch'
    second = review(second_root, next_label, sequence_offset=first['last_transaction']['sequence'])
    previous, start, token = interval(root, first)
    lines, again, _ = interval(second_root, second)
    require(first['team'] != second['team'] and second['queue'] == first['queue'] + 1 and
            second['unused']['session'] == first['session'] + 1, 'unexpected team, queue or session')
    before = index(lines, START + first['launch'])
    end = index(lines, token)
    require(before < end < again and lines[before:end + 1] == previous[start:],
            'missing or changed first launch history')
    require(not any('acpi_init: found ACPI RSDP' in line for line in lines[before:]),
            'intervening boot marker')
    gap = lines[end + 1:again]
    require(not any('<DROP>' in line or START in line or
                    line.startswith((OWNER, 'KERN: private RCS ')) for line in gap),
            'intervening owner activity or gap in log')
    start_us = int(single(re.findall(r'^GAME_START name=\w+ policy=collect us=(\d+)$',
                                     (second_root / 'probe.log').read_text(), re.M),
                          'relaunch timestamp'))
    delta = start_us - first['process_exit_us']
    require(delta > 0, 'relaunch did not follow first exit')
    files = first.pop('files')
    files.update({str(p.relative_to(folder)): digest(p)
                  for p in sorted(second_root.rglob('*')) if p.is_file()})
    identity = {key: first.pop(key) for key in ('boot_id', 'candidate_sha256', 'after_run_sha256')}
    return dict(**identity, runs=[first, second], exit_to_relaunch_us=delta,
                unassisted_relaunch=True, files=files)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('operator', type=Path)
    parser.add_argument('label')
    parser.add_argument('next_label')
    parser.add_argument('candidate_sha256')
    args = parser.parse_args()
    try:
        result = verify(args.operator, args.label, args.next_label, args.candidate_sha256)
    except (ValueError, KeyError, IndexError, OSError, TypeError) as error:
        print(json.dumps(dict(unassisted_relaunch=False, error=str(error))))
        return 2
    print(json.dumps(result, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
