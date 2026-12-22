#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check deferred reclaim across two launches on one independently verified boot.

Host evidence only. This never invokes or authorizes another workload or reset.
Exit 1 preserves the failed game even when both sessions reclaimed. Exit 2 means
inconclusive. The primary game verifier and admission policy remain separate.
"""
import argparse
import json
from pathlib import Path
import re
import sys

from verify_n100_final_session import read_capture, require, RESET
import verify_n100_game_lifecycle as game

START = 'renkumark workload start token='
BUSY = 'KERN: intel_extreme: private queue session close deferred: -2147483634'
BEGIN = game.BEGIN


def continuation(early, late, token):
    # Require the complete reviewed game interval in every snapshot. A log
    # rotation losing the launch marker leaves this paired audit inconclusive.
    first = game.index(early, START + token)
    again = game.index(late, START + token)
    end = game.index(late, early[-1]) + 1
    require(early[first:] == late[again:end], 'inconsistent launch history')
    return late[end:]


def bridge(root, name, state, completed):
    expected = (f'status state={state} generation=1 clients=1 sequence={state} '
                f'completed={completed} failed=0 last_status=0')
    require((root / (name + '.log')).read_text().splitlines() == [expected],
            f'inconsistent {name} bridge status')


def launch(root, label):
    require(re.fullmatch('[A-Za-z0-9_-]+', label), 'invalid label')
    team = int((root / (label + '.team')).read_text())
    token = (root / (label + '.launch')).read_text().strip()
    require(team > 0 and re.fullmatch(re.escape(label) + r'-\d{8}T\d{6}Z-' + str(team), token),
            'launch identity')
    return team, token


def records(lines, team, offset, prior=None):
    """Require a complete synchronous submission history and both close identities."""
    events, begins, results, zeros = [], 0, [], []
    busy = closed = False
    for line in lines:
        require(line != RESET and not line.startswith((game.ERROR, game.TRACE)) and
                'owner_faulted=1' not in line, 'fault, preflight failure or early reset')
        if line.startswith(game.EVENT):
            require(not closed and (len(events) >= 3) == busy, 'lifecycle event order')
            events.append(game.fields(line, game.OWNER + 'lifecycle '))
        elif line.startswith((BEGIN, game.RESULT)):
            require(len(events) == 3 and not busy, 'transaction outside open queue')
            n = len(results) + 1
            opening = line.startswith(BEGIN)
            require(begins == len(results) + int(not opening), 'unpaired submission')
            item = game.fields(line, BEGIN if opening else game.RESULT)
            require(item['queue'] == n and item['sequence'] == offset + n, 'sequence gap')
            if opening:
                require(item['image_built'] == item['image_bound'] == 1, 'incomplete image')
                begins += 1
            else:
                require(item['stage'] == 8 and item['error'] == item['resources_retained'] == 0
                        and all(item[k] == 1 for k in ('ok', 'outcome', 'published', 'activated',
                            'switched_away', 'cookie', 'idle_error_clear', 'tlb_invalidated',
                            'root_retired', 'root_released')), 'unretired transaction')
                results.append(item)
        elif line == BUSY:
            require(results and len(results) == begins and not busy, 'invalid deferred close')
            busy = True
        elif line.startswith(game.CLOSE):
            require(len(events) == 8 and not closed, 'close order')
            close = game.fields(line, game.CLOSE)
            closed = True
        elif line.startswith(game.RECLAIM):
            if not closed:
                require(prior and not zeros and begins == len(results) == 1 and not busy,
                        'prior reclaim outside first completed switch')
                zeros.append(game.check_zero(line, prior['session'], prior['team'],
                                             prior['queue'], prior['transaction']))
            else:
                require(len(zeros) == int(prior is not None), 'missing handoff or extra probe')
                zeros.append(game.check_zero(line, events[0]['session'], team, 0, 0))
    require(closed and len(zeros) == 1 + int(prior is not None), 'missing close or reclaim')
    probe, active, queue = events[:3]
    require([e['event'] for e in events[:3]] == ['session_open', 'session_open', 'queue_create']
            and all(e['team'] == team for e in events)
            and 0 < probe['session'] < active['session'] == queue['session']
            and queue['queue'] > 0 and close['id'] == active['session']
            and close['status'] == 0 and close['team'] == team, 'session identity')
    identity = dict(team=team, session=active['session'], queue=queue['queue'])
    game.check_retirement(events[3:], identity, results[-1])
    times = [e['time_us'] for e in events + [close, zeros[-1]]]
    require(times[0] > 0 and times == sorted(times), 'unordered receipt times')
    if prior:
        require(probe['session'] > prior['session'] and team != prior['team']
                and queue['queue'] != prior['queue'] and prior['close_us'] < times[0]
                and queue['time_us'] <= zeros[0]['time_us'] <= close['time_us'],
                'ambiguous handoff')
        # Only the final transaction has detailed timing. The prior receipt
        # follows the first retirement and precedes any second submission.
        final_submit, _, _, final_retire, _ = events[3:]
        if len(results) == 1:
            require(final_retire['time_us'] <= zeros[0]['time_us'],
                    'prior reclaim predates successor retirement')
        else:
            require(zeros[0]['time_us'] <= final_submit['time_us'],
                    'prior reclaim postdates final successor submission')
    return dict(**identity, transaction=len(results), sequence=results[-1]['sequence'],
                open_us=times[0], close_us=close['time_us'], probe_reclaim=zeros[-1],
                previous_reclaim=zeros[0] if prior else None)


def review(root, label, control):
    other = root / 'control'
    team, token = launch(root, label)
    team2, token2 = launch(other, control)
    require((root / (label + '.status')).read_text() == '1\n' and
            (other / (control + '.status')).read_text() == '0\n', 'unexpected exit pair')
    probe = (root / 'probe.log').read_text().splitlines()
    require([s for s in probe if s.startswith('TRANSITION')] ==
            ['TRANSITION_SKIPPED reason=idle-count'] and
            not any((root / p).exists() for p in ('quiesce.log', 'resume.log',
                                                  'session-lifecycle/after-quiescence')),
            'unexpected game transition')
    require((root / (label + '.argv')).read_text() == './launch-first-level.sh\n'
            and (other / (control + '.argv')).read_text().splitlines() == [
                './renkumark', '--test', 'RM001', '--capture-frame', '30', '--output',
                '/boot/home/q2-results/control/' + control], 'unexpected launch commands')
    require((root / 'transition.policy').read_text() == 'controlled-either\n',
            'unexpected game policy')
    start = game.single((s for s in probe if s.startswith('GAME_START')), 'game start')
    exit_line = game.single((s for s in probe if s.startswith('GAME_EXIT')), 'game exit')
    require(re.fullmatch(r'GAME_START name=' + re.escape(label) +
                         r' policy=controlled-either us=\d+', start)
            and re.fullmatch(r'GAME_EXIT code=1 us=\d+', exit_line)
            and probe.index(start) < probe.index(exit_line)
            < probe.index('TRANSITION_SKIPPED reason=idle-count'), 'inconsistent game exit')
    control_probe = (other / 'probe.log').read_text().splitlines()
    require(control_probe and control_probe[-1] == 'CONTROL_COMPLETE'
            and control_probe.count('CONTROL_COMPLETE') == 1
            and not any('GUARD_STOP' in s for s in control_probe), 'incomplete control')
    engine = (root / 'engine.log').read_text().splitlines()
    require(not any(game.IDLE in s for s in engine) and
            'VkResult=-4 (VK_ERROR_DEVICE_LOST)' in game.single(
                (s for s in engine if s.startswith('QVk first Vulkan error:')), 'first error'),
            'expected device loss without idle result')
    close = read_capture(root, 'after-final-close')[0]
    passive = read_capture(root / 'passive-late', 'after-final-close')[0]
    follow = read_capture(other, 'after-final-close')[0]
    final = read_capture(other, 'after-quiescence')[0]
    launch_at = game.index(close, START + token)
    require(not any(START in s or s.startswith((game.EVENT, game.CLOSE, game.RECLAIM,
                                               BEGIN, game.RESULT)) for s in close[:launch_at]),
            'earlier workload on this boot')
    history = close[launch_at:]
    history += continuation(close, passive, token)
    history += continuation(passive, follow, token)
    tail = continuation(follow, final, token)
    require([s.split(START, 1)[1] for s in history + tail if START in s] == [token, token2]
            and not any('<DROP>' in s or 'acpi_init: found ACPI RSDP' in s
                        for s in history + tail), 'missing or intervening work')
    switch = game.index(history, START + token2)
    first = records(history[:switch], team, 0)
    second = records(history[switch:], team2, first['sequence'], first)
    bridge(root, 'before-game', 0, 0)
    bridge(root, 'after-game', 1, first['sequence'])
    bridge(other, 'before-control', 1, first['sequence'])
    bridge(other, 'after-control', 1, second['sequence'])
    for action, before, after in [('quiesce', 1, 4), ('resume', 4, 1)]:
        game.status(other, action, before, after, 1, second['sequence'])
    owner = [s for s in tail if s.startswith((game.OWNER, 'KERN: private RCS '))]
    require(len(owner) == 2 and owner[0] == RESET, 'unexpected reset or work')
    last = game.check_zero(owner[1], second['session'], team2, second['queue'], second['transaction'])
    begin, end, transition, resumed = (int((other / (k + '.us')).read_text())
                                       for k in ('begin', 'end', 'transition', 'resumed'))
    exit_us = int(exit_line.split('us=')[1])
    require(0 < int(start.split('us=')[1]) <= first['open_us'] <= first['close_us']
            <= first['probe_reclaim']['time_us'] <= exit_us < begin, 'inconsistent game timing')
    require(begin <= second['open_us']
            <= second['previous_reclaim']['time_us'] <= second['probe_reclaim']['time_us']
            <= end < transition <= last['time_us'] <= resumed,
            'reclaim outside control interval')
    return dict(game_launch=token, control_launch=token2, game_exit=1, idle=None,
                process_exit_us=exit_us, game_idle_succeeded=None,
                game_reclamation_method='successor-assisted',
                control_reclamation_method='reset-assisted',
                close_to_reclaim_us=second['previous_reclaim']['time_us'] - first['close_us'],
                process_exit_to_reclaim_us=second['previous_reclaim']['time_us'] - exit_us,
                clean_exit_and_reclamation=False, game_reclaim=second['previous_reclaim'],
                control_reclaim=last, control_completed=second['sequence'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('results', type=Path)
    parser.add_argument('game')
    parser.add_argument('control')
    args = parser.parse_args()
    try:
        print(json.dumps(review(args.results, args.game, args.control), indent=2))
    except (ValueError, KeyError, IndexError, OSError, TypeError) as exc:
        print(json.dumps(dict(clean_exit_and_reclamation=False, error=str(exc))))
        sys.exit(2)
    sys.exit(1)
