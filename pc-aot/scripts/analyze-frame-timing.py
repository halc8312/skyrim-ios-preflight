#!/usr/bin/env python3
"""Summarize one launch's numeric host timing log locally, without copying raw lines.

Histograms are approximate, slow spans are sampled, and overlap is not causation.
No game names, addresses, paths from the log, or shader contents are emitted.
"""
import argparse
from bisect import bisect_right
from functools import lru_cache
import heapq
import importlib.util
import json
from pathlib import Path
import re
import sys

KINDS = ('frame_gap', 'present_host', 'pacer', 'hlsl', 'graphics_pipeline',
         'compute_pipeline', 'shader_module', 'graphics_compile_wait',
         'compute_compile_wait', 'read_file', 'read_file_ex', 'd3d_shader_create',
         'texture_load', 'xwma_decode', 'resource_wait', 'd3d_shader_wait',
         'image_acquire', 'queue_present', 'queue_submit', 'fence_wait', 'submission_wait',
         'mvk_msl_wait', 'mvk_specialize_wait', 'mvk_pipeline_wait', 'mvk_other_wait',
         'mvk_dispatch_wait', 'mvk_dispatch_block', 'write_file', 'write_file_ex',
         'save_candidate_write', 'save_candidate_write_ex', 'save_candidate_window', 'mvk_cold_lock_wait',
         'mvk_convert', 'pacer_runloop', 'pacer_sleep', 'ui_pump', 'pacer_overrun',
         'graphics_state_wait', 'save_first_to_last_write_start', 'save_last_write_start_to_close',
         'save_close_call', 'display_interval', 'display_dropped', 'display_latency',
         'gpu_command_buffer', 'gpu_frame_busy', 'gpu_frame_span')
U64 = (1 << 64) - 1
UPPER = (0, 1000000, 2000000, 4000000, 8000000, 12000000, 16666667,
         20000000, 25000000, 33333334, 40000000, 50000000, 66666667,
         100000000, 166666667, 250000000, 500000000, 1000000000, 2000000000, U64)
THRESHOLD = 50000000
MAX_BYTES = 256 * 1024 * 1024
MAX_SPANS = 100000
MAX_LINE = 1024 * 1024
MAX_SHADER_LEAD_DETAILS = 20
SHADER_LEAD_TIMES = ('ready_ns', 'queued_ns', 'worker_ns', 'compile_ns', 'published_ns',
                     'wait_start_ns', 'wait_end_ns')
LOCK_THRESHOLD = 16666667
LOCK_CAPACITY = 16
LOCK_NAMES = ('unknown', 'd3d9', 'audio', 'com', 'shadow', 'bc')
LOCK_PHASES = ('unknown', 'wait', 'hold', 'work')
LOCK_OPERATIONS = ('unknown', 'd3d9_other', 'd3d9_present', 'audio_other',
                   'audio_submit', 'audio_get_state', 'audio_flush', 'audio_mix',
                   'audio_destroy', 'com_lookup', 'com_wrap', 'com_forget',
                   'shadow_cleanup', 'bc_cleanup', 'adpcm_decode', 'audio_reset')
LOCK_FIELDS = 'lock,phase,operation,instance,thread,owner_thread,owner_operation,start_ns,end_ns,cpu_ns,cpu_valid'
SAVE_LIFETIMES = {'save_candidate_window', 'save_first_to_last_write_start', 'save_last_write_start_to_close'}
# These spans describe outcomes or elapsed handle lifetimes. They can cover an
# entire frame even when no instrumented host operation ran in that interval.
CONTEXT_SPANS = SAVE_LIFETIMES | {'frame_gap', 'pacer_overrun', 'display_interval',
    'display_dropped', 'display_latency', 'gpu_command_buffer', 'gpu_frame_busy', 'gpu_frame_span'}


def unsigned(value):
    if not re.fullmatch(r'[0-9]{1,20}', value):
        raise ValueError('invalid integer')
    result = int(value)
    if result > U64:
        raise ValueError('integer overflow')
    return result


def fields(text, expected):
    result = {}
    for token in text.strip().split():
        key, separator, value = token.partition('=')
        if not separator or key in result or key not in expected:
            raise ValueError('invalid fields')
        result[key] = value
    if result.keys() != expected:
        raise ValueError('missing fields')
    return result


# Numeric input schedule from benchmark.c. These are controller actions; the
# game can be in any location and does not report the presence of enemies.
BENCH_ACTIONS = {
    1: ('idle', 'turn_right', 'turn_left', 'idle'),
    2: ('idle', 'move_forward', 'idle'),
    3: ('idle',), 4: ('idle', 'left_trigger', 'idle', 'both_triggers', 'idle', 'both_triggers', 'idle'),
    5: ('idle',),
}
BENCH_ACTIONS[6] = BENCH_ACTIONS[4]


def benchmark(text):
    columns = fields(text, set('schema run scene status start_ns end_ns intervals total_ns over100 max_ns '
                               'p99_ms render selected_height cap thermal low_power seen phase_ms'.split()))
    groups = {'render': ('x', 2), 'cap': (',', 2), 'thermal': (',', 2), 'phase_ms': (',', 8)}
    row = {name: unsigned(value) for name, value in columns.items() if name not in groups}
    for name, (separator, count) in groups.items():
        values = [unsigned(value) for value in columns[name].split(separator)]
        if len(values) != count:
            raise ValueError('invalid benchmark group')
        row[name] = values
    if (row['schema'] != 1 or not row['run'] or row['scene'] not in BENCH_ACTIONS or
            row['status'] not in (1, 2, 3, 4) or row['low_power'] > 1 or
            not (row['thermal'][0] <= row['thermal'][1] <= 3) or
            row['over100'] > row['intervals'] or row['max_ns'] > row['total_ns'] or row['p99_ms'] > 2000):
        raise ValueError('invalid benchmark result')
    times = row['phase_ms']
    steps = len(BENCH_ACTIONS[row['scene']])
    if row['seen'] >= 1 << steps or any(t for i, t in enumerate(times) if not row['seen'] & (1 << i)):
        raise ValueError('invalid input phase mask')
    observed = [times[i] for i in range(steps) if row['seen'] & (1 << i)]
    if observed != sorted(observed) or any(t >= 20_000 for t in observed):
        raise ValueError('invalid input phase time')
    if row['status'] == 1 and (row['seen'] != (1 << steps) - 1 or not row['intervals'] or
                               not row['total_ns'] or row['end_ns'] - row['start_ns'] < row['total_ns']):
        raise ValueError('incomplete benchmark marked complete')
    return row


def benchmark_summary(rows, spans):
    reports, completed = [], []
    for row in sorted(rows, key=lambda r: (r['start_ns'], r['run'])):
        report = {k: row[k] for k in ('run', 'scene', 'status', 'intervals', 'total_ns', 'over100', 'p99_ms',
                                      'render', 'selected_height', 'cap', 'thermal', 'low_power')}
        report.update(max_ms=row['max_ns'] / 1e6,
                      mean_fps=row['intervals'] * 1e9 / row['total_ns'] if row['total_ns'] else None,
                      sampled_gaps_over_100ms=0, longest_sample=None)
        reports.append(report)
        if row['status'] == 1:
            begin = row['end_ns'] - row['total_ns']  # first measured present
            if completed and begin < completed[-1][1]['end_ns']:
                raise RuntimeError('overlapping complete benchmark runs; use one launch log')
            completed.append((begin, row, report))
    if not completed:
        return reports
    starts = [begin for begin, _, _ in completed]
    unique = {(s['start'], s['end'], s['thread']) for s in spans
              if s['kind'] == 'frame_gap' and s['end'] - s['start'] > 100_000_000}
    for start, end, thread in sorted(unique):
        idx = bisect_right(starts, start) - 1
        if idx < 0:
            continue
        _, row, report = completed[idx]
        if end > row['end_ns']:
            continue
        report['sampled_gaps_over_100ms'] += 1
        duration = (end - start) / 1e6
        longest = report['longest_sample']
        if longest is None or duration > longest['duration_ms']:
            actions = BENCH_ACTIONS[row['scene']]
            observed = row['phase_ms'][:len(actions)]
            def action_at(ts):
                elapsed = (ts - row['start_ns']) // 1_000_000
                index = bisect_right(observed, elapsed) - 1
                return actions[index] if index >= 0 and elapsed < 20_000 else None
            report['longest_sample'] = dict(start_ms_from_benchmark=(start - row['start_ns']) / 1e6,
                duration_ms=duration, thread=thread, input_at_start=action_at(start), input_at_end=action_at(end))
    return reports


def compare_benchmarks(left, right):
    def group(report):
        groups = {}
        for row in report['benchmark_runs']:
            if (row['status'] != 1 or not all(row['render']) or row['cap'][0] != row['cap'][1] or
                    row['thermal'][0] != row['thermal'][1]):
                continue
            key = (row['scene'], *row['render'], row['selected_height'], row['cap'][0],
                   row['thermal'][0], row['low_power'])
            groups.setdefault(key, []).append(row)
        return groups

    def figures(rows):
        measured = sum(r['total_ns'] for r in rows) / 1e9
        return dict(runs=[r['run'] for r in rows], measured_seconds=measured,
                    mean_fps=sum(r['intervals'] for r in rows) / measured,
                    gaps_over_100ms_per_minute=60 * sum(r['over100'] for r in rows) / measured,
                    p99_ms_by_run=[r['p99_ms'] for r in rows], max_ms=max(r['max_ms'] for r in rows))

    a, b = group(left), group(right)
    common = sorted(a.keys() & b.keys())
    return dict(matched=[dict(scene=k[0], render=list(k[1:3]), selected_height=k[3], cap=k[4],
                              thermal=k[5], low_power=k[6], first=figures(a[k]), second=figures(b[k]))
                         for k in common],
                unmatched_runs=[len(report['benchmark_runs']) - sum(len(groups[k]) for k in common)
                                for report, groups in ((left, a), (right, b))],
                scope='Recorded input and display conditions. Confirm the same device, save, scene contents '
                      'and cache warm-up independently. Each p99 is for one run.')


def timing(text):
    f = fields(text, set(('schema', 'approximate_window', 'end_ns', 'window_ns',
                        'kind', 'samples', 'total_ns', 'max_ns', 'failures_known',
                        'failures', 'sleep_calls', 'bins')))
    if f['schema'] != '1' or f['approximate_window'] != '1' or f['kind'] not in KINDS:
        raise ValueError('unknown schema')
    result = {k: unsigned(v) for k, v in f.items() if k not in ('bins', 'kind')}
    result['kind'] = f['kind']
    result['bins'] = [unsigned(v) for v in f['bins'].split(',')]
    if len(result['bins']) != 20 or sum(result['bins']) != result['samples']:
        raise ValueError('histogram mismatch')
    if result['failures_known'] > 1 or not result['end_ns']:
        raise ValueError('invalid metadata')
    return result


def stalls(text, include_window=False):
    expected = set(('schema', 'threshold_ns', 'count', 'dropped_busy',
                    'dropped_full', 'fields', 'spans'))
    if re.search(r'(?:^|\s)schema=3(?:\s|$)', text):
        expected.update(('window_start_ns', 'window_end_ns'))
    f = fields(text, expected)
    schema = unsigned(f['schema'])
    layout = 'kind,thread,start_ns,end_ns,failed,estimated_end'
    if schema in (2,3): layout += ',role,source,result'
    if schema not in (1,2,3) or unsigned(f['threshold_ns']) != THRESHOLD or f['fields'] != layout:
        raise ValueError('unknown schema')
    window = None
    if schema == 3:
        start, end = unsigned(f['window_start_ns']), unsigned(f['window_end_ns'])
        if start > end: raise ValueError('invalid stall window')
        if end: window = dict(start=start, end=end, inferred=False)
    frame_capacity, work_capacity = (8,32) if schema == 3 else (4,12)
    count = unsigned(f['count'])
    if count > frame_capacity + work_capacity:
        raise ValueError('too many spans')
    result = []
    for record in f['spans'].split(';') if f['spans'] else []:
        v = [unsigned(item) for item in record.split(',')]
        if len(v) != (6 if schema == 1 else 9):
            raise ValueError('invalid span')
        kind, thread, start, end, failed, estimated = v[:6]
        role, source, wait_result = v[6:] if schema in (2,3) else (0,0,0)
        if role > 2 or source > 3 or wait_result > 2:
            raise ValueError('invalid work context')
        if kind >= len(KINDS) or not start or end < start or end-start < THRESHOLD or failed > 1 or estimated > 1:
            raise ValueError('invalid span')
        result.append(dict(kind=KINDS[kind], thread=thread, start=start, end=end,
                           failed=failed, estimated_end=estimated, role=role, source=source, result=wait_result))
    if len(result) != count or sum(s['kind'] == 'frame_gap' for s in result) > frame_capacity or \
            sum(s['kind'] != 'frame_gap' for s in result) > work_capacity:
        raise ValueError('span count mismatch')
    output = (result, unsigned(f['dropped_busy']), unsigned(f['dropped_full']))
    return (*output, window) if include_window else output


def shader_lead(text):
    """A verified returned-library producer, not every owner during the wait."""
    values = fields(text, {'schema', 'seq', 'result', *SHADER_LEAD_TIMES})
    if values['schema'] != '1':
        raise ValueError('unknown shader lead schema')
    row = {key: unsigned(value) for key, value in values.items()}
    if not row['seq'] or row['result'] not in (1, 2) or not row['wait_start_ns'] or \
            row['wait_end_ns'] - row['wait_start_ns'] < THRESHOLD:
        raise ValueError('invalid shader lead wait')
    producer = [row[key] for key in SHADER_LEAD_TIMES[:5]]
    if any(producer):
        ready, queued, worker, compile_request, published = producer
        if row['result'] != 1 or not 0 < queued <= worker <= compile_request <= published <= row['wait_end_ns'] or \
                (ready and ready > queued):
            raise ValueError('invalid shader lead producer')
    return row


def shader_lead_drops(text):
    values = fields(text, {'schema', 'seq', 'busy', 'full'})
    if values['schema'] != '1':
        raise ValueError('unknown shader lead drops schema')
    row = {key: unsigned(values[key]) for key in ('seq', 'busy', 'full')}
    if not row['seq']:
        raise ValueError('invalid shader lead sequence')
    return row


def shader_lead_summary(rows, duplicates, conflicts, drops, launch_origin, timing_origin):
    """Bound detail output; no all-frames x all-leads correlation scan."""
    origin = launch_origin if launch_origin is not None else timing_origin
    origin_kind = 'launch' if launch_origin is not None else 'first_timing_window'
    if origin is None:
        origin = min((row['wait_start_ns'] for row in rows), default=None)
        origin_kind = 'first_observed_shader_wait' if origin is not None else 'unobserved'
    groups = {key: dict(count=0, total_wait_ms=0.0, max_wait_ms=None) for key in
              ('hit_verified_prefetch', 'hit_producer_unobserved', 'create')}
    intervals = {key: dict(samples=0, total_ms=0.0, max_ms=None) for key in
                 ('ready_to_queue', 'queue_to_worker', 'worker_to_compile_request', 'compile_to_publication')}
    for row in rows:
        group = groups['create' if row['result'] == 2 else
                       'hit_verified_prefetch' if row['queued_ns'] else 'hit_producer_unobserved']
        elapsed = (row['wait_end_ns'] - row['wait_start_ns']) / 1e6
        group['count'] += 1
        group['total_wait_ms'] += elapsed
        group['max_wait_ms'] = max(group['max_wait_ms'] or 0, elapsed)
        if row['queued_ns']:
            for key, start, end in (('ready_to_queue', 'ready_ns', 'queued_ns'),
                                    ('queue_to_worker', 'queued_ns', 'worker_ns'),
                                    ('worker_to_compile_request', 'worker_ns', 'compile_ns'),
                                    ('compile_to_publication', 'compile_ns', 'published_ns')):
                if not row[start]:
                    continue
                item = intervals[key]
                elapsed = (row[end] - row[start]) / 1e6
                item['samples'] += 1
                item['total_ms'] += elapsed
                item['max_ms'] = max(item['max_ms'] or 0, elapsed)
    details = []
    for row in heapq.nlargest(MAX_SHADER_LEAD_DETAILS, rows,
                             key=lambda r: r['wait_end_ns'] - r['wait_start_ns']):
        known = bool(row['queued_ns'])
        details.append(dict(seq=row['seq'], result=row['result'], verified_prefetch_producer=known,
            wait_ms=(row['wait_end_ns'] - row['wait_start_ns']) / 1e6,
            times_ms_from_origin={key[:-3]: (row[key] - origin) / 1e6 if row[key] else None
                                  for key in SHADER_LEAD_TIMES},
            producer_lead_to_wait_start_ms={key[:-3]: (row['wait_start_ns'] - row[key]) / 1e6
                                            if row[key] else None for key in SHADER_LEAD_TIMES[:5]},
            ready_to_queue_ms=(row['queued_ns'] - row['ready_ns']) / 1e6 if row['ready_ns'] else None,
            queue_to_worker_ms=(row['worker_ns'] - row['queued_ns']) / 1e6 if known else None,
            worker_to_compile_request_ms=(row['compile_ns'] - row['worker_ns']) / 1e6 if known else None,
            compile_to_publication_ms=(row['published_ns'] - row['compile_ns']) / 1e6 if known else None))
    lost = bool(drops['busy'] or drops['full'])
    status = ('observed_with_drops' if lost else 'observed') if rows else 'drops_only' if lost else 'unobserved'
    if conflicts['sequences']:
        status = 'observed_with_conflicts' if rows else 'conflicts_only'
    return dict(status=status,
        observations=len(rows), duplicate_records=sum(duplicates.values()),
        duplicate_lead_records=duplicates['lead'], duplicate_drop_records=duplicates['drops'],
        conflicting_sequences=conflicts['sequences'], conflicting_records=conflicts['records'],
        drop_records=drops['records'],
        dropped_busy=drops['busy'], dropped_full=drops['full'], results=groups,
        producer_intervals=intervals, time_origin=origin_kind,
        longest_waits=details, additional_observations=max(0, len(rows) - len(details)),
        scope='Completed foreground draw cold waits >=50ms. Zero producer fields mean unobserved, not no prefetch.',
        interpretation='Producer timestamps identify the returned library only, not all lock owners. Positive lead means before draw wait start; compile-to-publication is host wall time, not hardware compilation time. Details are the longest waits; aggregates cover all unique observations.',
        drops_scope='Drops are session totals without timestamps and cannot be assigned to a frame. Different reporter sequences are separate drains even when counts match; conflicting sequences are excluded entirely. Sequence is output order only, not a producer or thread ID.')


DISPLAY_EDGES_MS = ('0', '1', '2', '4', '8', '12', '16.67', '20', '25', '33.33', '40', '50',
                    '66.67', '100', '166.67', '250', '500', '1000', '2000', 'inf')


def display_summary(aggregate):
    """Presented-interval shape and dropped presents, from Metal's presented times.

    Bucket edges are the recorder's own; at 60 Hz a steady 16.67 ms lands in the
    12-16.67 bin and one missed refresh lands in 25-33.33. None when the log has
    no display kinds (older builds, or the observer was disabled).
    """
    interval = aggregate.get('display_interval')
    dropped = aggregate.get('display_dropped')
    if not interval and not dropped:
        return None
    result = dict(dropped_presents=sum(dropped['bins']) if dropped else 0)
    if interval:
        bins = interval['bins']
        total = sum(bins)
        result['intervals'] = total
        result['interval_bins_ms'] = {'%s-%s' % (DISPLAY_EDGES_MS[i-1] if i else '0', DISPLAY_EDGES_MS[i]): count
                                      for i, count in enumerate(bins) if count}
        result['share_over_20ms'] = sum(bins[8:]) / total if total else None
        result['share_over_33ms'] = sum(bins[10:]) / total if total else None
        result['share_over_50ms'] = sum(bins[12:]) / total if total else None
        result['share_over_100ms'] = sum(bins[14:]) / total if total else None
        result['approximate_mean_ms'] = interval['total_ns'] / total / 1e6 if total else None
        result['approximate_fps'] = total * 1e9 / interval['total_ns'] if interval['total_ns'] else None
    return result


def percentile(bins, percent):
    total = sum(bins)
    if not total:
        return None
    rank = (total * percent + 99) // 100
    accumulated = 0
    for i, count in enumerate(bins):
        accumulated += count
        if accumulated >= rank:
            return {'lower_exclusive_ms': UPPER[i-1]/1e6 if i else None,
                    'upper_inclusive_ms': UPPER[i]/1e6 if UPPER[i] != U64 else None}
    raise AssertionError('rank')


def locks(text):
    """Numeric observations, never a claim that one sampled owner caused a wait."""
    f = fields(text, {'schema', 'threshold_ns', 'count', 'dropped_busy', 'dropped_full',
                      'window_start_ns', 'window_end_ns', 'totals', 'fields', 'spans'})
    if f['schema'] != '1' or unsigned(f['threshold_ns']) != LOCK_THRESHOLD or f['fields'] != LOCK_FIELDS:
        raise ValueError('unknown lock schema')
    count = unsigned(f['count'])
    start, end = unsigned(f['window_start_ns']), unsigned(f['window_end_ns'])
    if count > LOCK_CAPACITY or not end or start > end:
        raise ValueError('invalid lock window')
    totals = [unsigned(value) for value in f['totals'].split(',')]
    if len(totals) != 6:
        raise ValueError('invalid lock totals')
    samples = []
    for record in f['spans'].split(';') if f['spans'] else []:
        v = [unsigned(value) for value in record.split(',')]
        if len(v) != 11:
            raise ValueError('invalid lock span')
        lock, phase, operation, instance, thread, owner, owner_op, begun, ended, cpu, cpu_valid = v
        if not 1 <= lock <= 5 or not 1 <= phase <= 3 or operation > 15 or owner_op > 15 or \
                not begun or ended < begun or ended-begun < LOCK_THRESHOLD or cpu_valid > 1 or \
                (not cpu_valid and cpu) or (cpu_valid and cpu > ended-begun) or (not owner and owner_op):
            raise ValueError('invalid lock metadata')
        samples.append(dict(lock=lock, phase=phase, operation=operation, instance=instance,
                            thread=thread, owner_thread=owner, owner_operation=owner_op,
                            start=begun, end=ended, cpu_ns=cpu, cpu_valid=cpu_valid))
    if len(samples) != count:
        raise ValueError('lock count mismatch')
    return samples, dict(window=dict(start=start, end=end),
                          dropped_busy=unsigned(f['dropped_busy']), dropped_full=unsigned(f['dropped_full']),
                          totals=totals)


def interval_union_ns(intervals):
    """Wall-time union only: nested/cross-thread work is never added twice."""
    total = 0
    previous_end = 0
    for start, end in sorted(intervals):
        if end > max(start, previous_end):
            total += end - max(start, previous_end)
        previous_end = max(previous_end, end)
    return total


def sampled_long_gap_summary(spans, lock_spans, drop_windows=()):
    frames = sorted({(s['end'], s['start'], s['thread']) for s in spans
                     if s['kind'] == 'frame_gap' and s['end'] - s['start'] > 100_000_000})
    # For each frame, only spans starting before its end can overlap. Among
    # those, one ending after its start suffices, including nested spans.
    events = []
    if frames:
        events.extend((s['start'], s['end'], 0) for s in spans if s['kind'] not in CONTEXT_SPANS)
        events.extend((s['start'], s['end'], 1) for s in lock_spans)
        events.extend((w['start'], w['end'], 2) for w in drop_windows if w and w['end'] > w['start'])
        events.sort()
    latest_end = [0, 0, 0]
    cursor = host = lock_only = no_match_with_drops = 0
    for end, start, _thread in frames:
        while cursor < len(events) and events[cursor][0] < end:
            _, finish, category = events[cursor]
            latest_end[category] = max(latest_end[category], finish)
            cursor += 1
        if latest_end[0] > start:
            host += 1
        elif latest_end[1] > start:
            lock_only += 1
        elif latest_end[2] > start:
            no_match_with_drops += 1
    return dict(sampled=len(frames), with_host_operation=host, with_lock_only=lock_only,
                without_sampled_host_or_lock=len(frames)-host-lock_only,
                without_sampled_host_or_lock_in_drop_window=no_match_with_drops)


@lru_cache(maxsize=1)
def cpu_parser():
    # The private receiver also loads this analyzer by filename, with no
    # scripts/ entry in sys.path. Resolve the sibling against our own path.
    path = Path(__file__).with_name('analyze-cpu-samples.py')
    spec = importlib.util.spec_from_file_location('skyrim_frame_cpu_records', path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def correlate_cpu_gaps(gaps, images, spans, frames, correlations, scoped, launch_origin):
    """Join integer recorder identities; a missing partner does not identify a drop."""
    stall_flags = {}
    for frame in spans:
        if frame['kind'] != 'frame_gap' or frame['end'] - frame['start'] <= THRESHOLD:
            continue
        key = (frame['start'], frame['end'], frame['thread'])
        flags = tuple(frame[k] for k in ('estimated_end', 'failed', 'role', 'source', 'result'))
        if key in stall_flags and stall_flags[key] != flags:
            stall_flags[key] = None
        else:
            stall_flags[key] = flags

    counts = dict(matched=0, partial=0, invalid=0, unverified=0, stall_only=0, cpu_only=0)
    cpu_rows = {}
    cpu_only = []
    cpu_only_by_status = dict(complete=0, partial=0, invalid=0)
    dropped = 0
    for row, _ in gaps.reports(images):
        key = (row['start_ns'], row['end_ns'], row['present_thread'])
        if row['status'] == 'complete':
            dropped += row['dropped_gaps']
        if key not in stall_flags:
            counts['cpu_only'] += 1
            cpu_only_by_status[row['status']] += 1
            cpu_only.append(row)
            continue
        flags = stall_flags[key]
        if not scoped or (launch_origin is not None and key[0] < launch_origin):
            evidence = dict(status='unverified_launch')
        elif not key[2]:
            evidence = dict(status='unknown_present_thread')
        elif flags is None or flags[0] or flags[1]:
            evidence = dict(status='unverified_stall')
        elif row['status'] == 'complete':
            evidence = dict(status='matched', main_thread=row['main_thread'], main_is_present=row['main_is_present'],
                            sampler_thread=row['sampler_thread'], eligible=row['eligible'], kept=row['kept'],
                            received_samples=row['received_samples'], observed=row['observed'])
        else:
            evidence = dict(status=row['status'], missing_parts=row.get('missing_parts'))
        status = evidence['status']
        counts[status if status in counts else 'unverified'] += 1
        cpu_rows[key] = evidence
    counts['stall_only'] = len(stall_flags) - len(cpu_rows)
    for frame, detail in zip(frames, correlations):
        key = (frame['start'], frame['end'], frame['thread'])
        detail.update(start_ns=key[0], end_ns=key[1], present_thread=key[2])
        detail['main_thread_cpu'] = cpu_rows.get(key, dict(status='stall_only' if key in stall_flags
                                                           else 'cpu_threshold_not_exceeded'))
    longest = heapq.nlargest(20, cpu_only, key=lambda r: r['end_ns'] - r['start_ns'])
    return dict(counts=counts, cpu_only_by_status=cpu_only_by_status, invalid_cpu_records=gaps.invalid_records,
                cpu_reported_other_dropped_gaps=dropped, longest_cpu_only=longest,
                scope='Counts use unique gap endpoints and present-thread ordinals. Main-thread samples '
                      'cover the final 500 ms at most. Recorder drops are aggregate evidence and cannot '
                      'identify a particular missing partner. Observed thread states do not establish a cause.')


def summarize(lines, *, session_scoped=False):
    gaps = None
    images = {}
    image_conflict = False
    evidence_before_launch = False
    aggregate = {}
    benchmarks = {}
    duplicate_benchmarks = 0
    shader_reporter_records = {}
    shader_lead_duplicates = dict(lead=0, drops=0)
    shader_lead_conflicts = dict(sequences=0, records=0)
    launch_origin = None
    context_rows = []
    spans = []
    lock_spans = []
    lock_windows = []
    lock_last_end = 0
    lock_duplicates = 0
    sampling_windows = []
    current_window = None
    timing_origin = None
    invalid = duplicate = dropped_busy = dropped_full = timing_records = stall_records = 0
    last_stall_end = duplicate_stall_records = 0
    last_stall_payload = None
    last_end = 0
    current_kinds = set()
    for line in lines:
        cpu_marker = re.search(r'(?<!\w)IOS_CPU_(GAP|IMAGE) ', line) \
            if 'IOS_CPU_GAP ' in line or 'IOS_CPU_IMAGE ' in line else None
        if cpu_marker:
            parser = cpu_parser()
            payload = line[cpu_marker.end():]
            if cpu_marker[1] == 'GAP':
                if gaps is None:
                    gaps = parser.GapReports()
                evidence_before_launch |= launch_origin is None
                gaps.add(payload)
            else:
                try:
                    index, image = parser.parse_image(payload)
                    if index < 32:
                        image_conflict |= index in images and images[index] != image
                        images[index] = image
                except ValueError:
                    pass  # Missing image metadata is supported by the CPU parser.
            continue
        if 'IOS_BENCHMARK ' in line:
            try:
                result = benchmark(line.split('IOS_BENCHMARK ', 1)[1])
                key = result['run']
                if key in benchmarks:
                    if benchmarks[key] != result:
                        raise RuntimeError('conflicting benchmark run number; use one launch log')
                    duplicate_benchmarks += 1
                elif len(benchmarks) < MAX_SPANS:
                    benchmarks[key] = result
                else:
                    raise RuntimeError('benchmark record bound exceeded')
            except ValueError:
                invalid += 1
            continue
        launch = re.fullmatch(r'IOS_STAGE sdl-application-entry monotonic=([0-9]{1,20})[.]([0-9]{9})', line.strip()) \
            if line.startswith('IOS_STAGE sdl-application-entry ') else None
        if launch:
            started = int(launch[1]) * 1000000000 + int(launch[2])
            if 0 < started <= U64:
                if launch_origin is not None and launch_origin != started:
                    raise RuntimeError('multiple launch origins; use one unmodified launch log')
                launch_origin = started
            continue
        lead_marker = 'IOS_SHADER_LEAD_DROPS ' if 'IOS_SHADER_LEAD_DROPS ' in line else \
                      'IOS_SHADER_LEAD ' if 'IOS_SHADER_LEAD ' in line else None
        if lead_marker:
            try:
                kind = 'drops' if lead_marker == 'IOS_SHADER_LEAD_DROPS ' else 'lead'
                parser = shader_lead_drops if kind == 'drops' else shader_lead
                row = parser(line.split(lead_marker, 1)[1])
                seq = row['seq']
                if seq in shader_reporter_records:
                    previous = shader_reporter_records[seq]
                    if previous == (kind, row):
                        shader_lead_duplicates[kind] += 1
                    else:
                        # A conflicting reuse makes both records ambiguous;
                        # do not preserve whichever one happened to arrive first.
                        removed = 2 if previous is not None else 1
                        shader_lead_conflicts['sequences'] += previous is not None
                        shader_lead_conflicts['records'] += removed
                        invalid += removed
                        shader_reporter_records[seq] = None
                    continue
                if len(shader_reporter_records) >= MAX_SPANS:
                    raise RuntimeError('shader lead reporter sequence bound exceeded')
                shader_reporter_records[seq] = (kind, row)
            except ValueError:
                invalid += 1
            continue
        if 'IOS_LOCK ' in line:
            try:
                samples, window = locks(line.split('IOS_LOCK ', 1)[1])
                lock_end = window['window']['end']
                if lock_end < lock_last_end:
                    raise RuntimeError('lock clock moved backwards; use one unmodified launch log')
                if lock_end and lock_end == lock_last_end:
                    lock_duplicates += 1
                    continue
                if len(lock_spans) + len(samples) > MAX_SPANS or len(lock_windows) >= MAX_SPANS:
                    raise RuntimeError('lock observation bound exceeded')
                lock_last_end = lock_end
                lock_spans.extend(samples)
                lock_windows.append(window)
            except ValueError:
                invalid += 1
            continue
        if 'IOS_TIMING_CONTEXT ' in line:
            try:
                raw = line.split('IOS_TIMING_CONTEXT ',1)[1]
                base, separator, suffix = raw.partition(' role=')
                if not separator: raise ValueError('missing context')
                c = {k:unsigned(v) for k,v in fields('role='+suffix, {'role','source','result'}).items()}
                if c['role']>2 or c['source']>3 or c['result']>2: raise ValueError('invalid context')
                row = timing(base)
                role_only = row['kind'] in ('mvk_cold_lock_wait','graphics_pipeline','compute_pipeline','mvk_convert')
                if row['kind'] not in ('mvk_msl_wait','graphics_compile_wait','compute_compile_wait','graphics_state_wait') and not role_only:
                    raise ValueError('unexpected context kind')
                if (row['kind']=='mvk_msl_wait' and c['result']) or (row['kind']!='mvk_msl_wait' and c['source']) or (role_only and c['result']):
                    raise ValueError('noncanonical context')
                if len(context_rows) >= MAX_SPANS: raise RuntimeError('context record bound exceeded')
                context_rows.append((row,c))
            except ValueError:
                invalid += 1
            continue
        marker = 'IOS_TIMING ' if 'IOS_TIMING ' in line else 'IOS_STALL ' if 'IOS_STALL ' in line else None
        if marker is None:
            continue
        try:
            tail = line.split(marker, 1)[1]
            if marker == 'IOS_TIMING ':
                row = timing(tail)
                if row['end_ns'] < last_end:
                    raise RuntimeError('timing clock moved backwards; use one unmodified launch log')
                if row['end_ns'] != last_end:
                    current_kinds = set()
                    last_end = row['end_ns']
                    current_window = dict(start=max(0, last_end-row['window_ns']),
                                          end=last_end, inferred=True)
                    if timing_origin is None: timing_origin = current_window['start']
                if row['kind'] in current_kinds:
                    duplicate += 1
                    continue
                current_kinds.add(row['kind'])
                a = aggregate.setdefault(row['kind'], dict(bins=[0]*20, total_ns=0, max_ns=0,
                                            failures=0, failures_known=True, sleep_calls=0, records=0))
                a['bins'] = [x+y for x,y in zip(a['bins'],row['bins'])]
                for key in ('total_ns','failures','sleep_calls'):
                    a[key] += row[key]
                a['max_ns'] = max(a['max_ns'],row['max_ns'])
                a['failures_known'] &= bool(row['failures_known'])
                a['records'] += 1
                timing_records += 1
            else:
                samples, busy, full, window = stalls(tail, include_window=True)
                if window:
                    # Schema 3 emits at most one drain per monotonic end time.
                    # Earlier schemas do not identify drains, so retain them.
                    end = window['end']
                    payload = (window['start'], busy, full, [s.copy() for s in samples])
                    if end < last_stall_end:
                        raise RuntimeError('stall clock moved backwards; use one unmodified launch log')
                    if end == last_stall_end:
                        if payload != last_stall_payload:
                            raise RuntimeError('conflicting stall records with the same window end')
                        duplicate_stall_records += 1
                        continue
                    last_stall_end, last_stall_payload = end, payload
                if len(spans)+len(samples) > MAX_SPANS:
                    raise RuntimeError('span bound exceeded; use a shorter single-launch log')
                if len(sampling_windows) >= MAX_SPANS:
                    raise RuntimeError('stall window bound exceeded')
                # Older versions have no explicit sampling window. The nearest
                # preceding histogram report is a conservative approximation;
                # standalone old stall records retain an unknown window.
                for sample in samples: sample['sampling_record'] = len(sampling_windows)
                sampling_windows.append(dict(window=window or current_window,
                                             dropped_busy=busy, dropped_full=full))
                if launch_origin is None and any(s['kind'] == 'frame_gap' for s in samples):
                    evidence_before_launch = True
                spans.extend(samples)
                dropped_busy += busy
                dropped_full += full
                stall_records += 1
        except ValueError:
            invalid += 1
    shader_leads = []
    lead_drops = dict(records=0, busy=0, full=0)
    for record in shader_reporter_records.values():
        if record is None:
            continue
        kind, row = record
        if kind == 'lead':
            shader_leads.append(row)
        else:
            lead_drops['records'] += 1
            lead_drops['busy'] += row['busy']
            lead_drops['full'] += row['full']
    kinds = {}
    for kind in KINDS:
        if kind not in aggregate:
            continue
        a = aggregate[kind]
        count = sum(a['bins'])
        observed_max = a['max_ns'] / 1e6
        if (kind in ('gpu_frame_busy', 'gpu_frame_span') and a['failures_known'] and a['failures']
                and not count and not a['max_ns']):
            observed_max = None
        kinds[kind] = dict(samples=count, records=a['records'],
            approximate_mean_ms=a['total_ns']/count/1e6 if count else None,
            observed_max_ms=observed_max, p50=percentile(a['bins'],50),
            p95=percentile(a['bins'],95), p99=percentile(a['bins'],99),
            over_50ms=sum(a['bins'][12:]), over_100ms=sum(a['bins'][14:]),
            over_250ms=sum(a['bins'][16:]), failures=a['failures'] if a['failures_known'] else None,
            sleep_calls=a['sleep_calls'])
    display = display_summary(aggregate)
    frames = sorted((s for s in spans if s['kind']=='frame_gap'),
                    key=lambda s:s['end']-s['start'], reverse=True)[:20]
    origin = min((s['start'] for s in spans),default=0)
    correlations = []
    for f in frames:
        overlap = []
        covered = []
        host_covered = []
        gpu_covered = []
        for s in spans:
            if s['kind'] == 'frame_gap':
                continue
            common = min(f['end'],s['end'])-max(f['start'],s['start'])
            if common <= 0:
                continue
            covered.append((max(f['start'],s['start']), min(f['end'],s['end'])))
            if s['kind'] not in CONTEXT_SPANS:
                host_covered.append(covered[-1])
            relation = 'unknown' if not f['thread'] or not s['thread'] else \
                       'same' if f['thread']==s['thread'] else 'different'
            if s['kind'] in SAVE_LIFETIMES:
                relation = 'handle_lifetime'
            elif s['kind'] == 'gpu_command_buffer':
                relation = 'gpu_execution'
                if not s['failed'] and not s['estimated_end']:
                    gpu_covered.append(covered[-1])
            overlap.append(dict(kind=s['kind'],thread_relation=relation, overlap_ms=common/1e6,
                duration_ms=(s['end']-s['start'])/1e6, estimated_endpoint=bool(s['estimated_end']),
                failed=bool(s['failed']), role=s['role'], source=s['source'], result=s['result']))
        overlap.sort(key=lambda s:s['overlap_ms'], reverse=True)
        source_record = sampling_windows[f['sampling_record']]
        relevant_drops = []
        later_drops = []
        for index, record in enumerate(sampling_windows):
            if not (record['dropped_busy'] or record['dropped_full']): continue
            w = record['window']
            if index == f['sampling_record'] or w is None or \
                    (w['start'] <= f['end'] and w['end'] >= f['start']):
                relevant_drops.append(record)
            elif w['end'] >= f['end']:
                # Work is recorded when it ends. A long overlapping operation
                # can be dropped in a later completion window, even if that
                # window itself no longer intersects this frame.
                later_drops.append(record)
        union = interval_union_ns(covered)
        lock_overlap = []
        lock_covered = []
        for sample in lock_spans:
            begin, end = max(f['start'], sample['start']), min(f['end'], sample['end'])
            if begin >= end:
                continue
            lock_covered.append((begin, end))
            lock_overlap.append(dict(lock=LOCK_NAMES[sample['lock']], phase=LOCK_PHASES[sample['phase']],
                operation=LOCK_OPERATIONS[sample['operation']], instance=sample['instance'],
                thread=sample['thread'], observed_owner_thread=sample['owner_thread'],
                observed_owner_operation=LOCK_OPERATIONS[sample['owner_operation']],
                thread_relation='unknown' if not f['thread'] or not sample['thread'] else
                    'same' if f['thread'] == sample['thread'] else 'different',
                overlap_ms=(end-begin)/1e6, duration_ms=(sample['end']-sample['start'])/1e6,
                observed_thread_cpu_ms=sample['cpu_ns']/1e6 if sample['cpu_valid'] else None))
        lock_overlap.sort(key=lambda item: item['overlap_ms'], reverse=True)
        lock_drops = [r for r in lock_windows if (r['dropped_busy'] or r['dropped_full']) and
                      r['window']['start'] <= f['end'] and r['window']['end'] >= f['start']]
        lock_late_drops = [r for r in lock_windows if (r['dropped_busy'] or r['dropped_full']) and
                           r['window']['start'] > f['end']]
        lock_window_known = any(r['window']['start'] <= f['end'] and r['window']['end'] >= f['start']
                                for r in lock_windows)
        correlations.append(dict(start_ms_from_first_sample=(f['start']-origin)/1e6,
            start_ms_from_launch=(f['start']-launch_origin)/1e6 if launch_origin is not None else None,
            start_ms_from_first_timing_window=(f['start']-timing_origin)/1e6 if timing_origin is not None else None,
            duration_ms=(f['end']-f['start'])/1e6, estimated_endpoint=bool(f['estimated_end']),
            overlaps=overlap[:12], additional_overlaps=max(0,len(overlap)-12),
            sampled_work_overlap_union_ms=union/1e6,
            sampled_host_operation_overlap_union_ms=interval_union_ns(host_covered)/1e6,
            sampled_gpu_command_overlap_union_ms=interval_union_ns(gpu_covered)/1e6 if gpu_covered else None,
            frame_interval_without_sampled_work_ms=(f['end']-f['start']-union)/1e6,
            sampling_status='drops_reported' if relevant_drops else
                'possible_late_drops' if later_drops else
                'no_reported_drops' if source_record['window'] else 'window_unknown',
            window_dropped_busy=sum(r['dropped_busy'] for r in relevant_drops),
            window_dropped_full=sum(r['dropped_full'] for r in relevant_drops),
            later_window_dropped_busy=sum(r['dropped_busy'] for r in later_drops),
            later_window_dropped_full=sum(r['dropped_full'] for r in later_drops),
            lock_overlaps=lock_overlap[:16], additional_lock_overlaps=max(0, len(lock_overlap)-16),
            sampled_lock_overlap_union_ms=interval_union_ns(lock_covered)/1e6,
            sampled_work_and_lock_overlap_union_ms=interval_union_ns(covered+lock_covered)/1e6,
            lock_sampling_status='drops_reported' if lock_drops else 'possible_late_drops' if lock_late_drops else
                'no_reported_drops' if lock_window_known else 'not_recorded',
            lock_window_dropped_busy=sum(r['dropped_busy'] for r in lock_drops),
            lock_window_dropped_full=sum(r['dropped_full'] for r in lock_drops),
            lock_later_window_dropped_busy=sum(r['dropped_busy'] for r in lock_late_drops),
            lock_later_window_dropped_full=sum(r['dropped_full'] for r in lock_late_drops)))
    contexts = {}
    seen_contexts = set()
    context_duplicates = 0
    context_last_end = 0
    for row,c in context_rows:
        if row['end_ns'] < context_last_end:
            raise RuntimeError('context clock moved backwards; use one unmodified launch log')
        context_last_end = row['end_ns']
        key = (row['kind'], c['role'], c['source'], c['result'])
        identity = (row['end_ns'], *key)
        if identity in seen_contexts:
            context_duplicates += 1
            continue
        seen_contexts.add(identity)
        a = contexts.setdefault(key, dict(kind=key[0], **c, samples=0, over_100ms=0, total_ns=0, max_ns=0, failures=0))
        a['samples'] += row['samples']
        a['over_100ms'] += sum(row['bins'][14:])
        a['total_ns'] += row['total_ns']
        a['max_ns'] = max(a['max_ns'], row['max_ns'])
        a['failures'] = a['failures'] + row['failures'] if row['failures_known'] and a['failures'] is not None else None
    result = dict(schema=1, scope='one launch; host wall time; not GPU time or a causal attribution',
        benchmark_runs=benchmark_summary(benchmarks.values(), spans), duplicate_benchmark_records=duplicate_benchmarks,
        shader_lead=shader_lead_summary(shader_leads, shader_lead_duplicates, shader_lead_conflicts,
                                        lead_drops, launch_origin, timing_origin),
        timing_records=timing_records, stall_records=stall_records, invalid_records=invalid, display=display,
        work_contexts=list(contexts.values()), duplicate_context_records=context_duplicates,
        duplicate_timing_records=duplicate, duplicate_stall_records=duplicate_stall_records,
        sampled_spans=len(spans), dropped_busy=dropped_busy,
        dropped_full=dropped_full, kinds=kinds, longest_sampled_frame_gaps=correlations,
        sampled_frame_gaps_over_100ms=sampled_long_gap_summary(spans, lock_spans, (
            rec['window'] for windows in (sampling_windows, lock_windows) for rec in windows
            if rec['dropped_busy'] or rec['dropped_full'])),
        sampling_windows_with_drops=sum(bool(r['dropped_busy'] or r['dropped_full']) for r in sampling_windows),
        lock_records=len(lock_windows), sampled_lock_spans=len(lock_spans),
        duplicate_lock_records=lock_duplicates,
        lock_dropped_busy=sum(r['dropped_busy'] for r in lock_windows),
        lock_dropped_full=sum(r['dropped_full'] for r in lock_windows),
        lock_observed_totals={key: sum(r['totals'][i] for r in lock_windows)
            for i, key in enumerate(('wait_count', 'wait_ns', 'hold_count', 'hold_ns', 'work_count', 'work_ns'))},
        caveats=['Histogram windows may straddle concurrent updates; percentiles are bucket ranges.',
                 'sampled_frame_gaps_over_100ms covers distinct sampled gaps beyond the top 20. Histogram counts can differ when individual spans or histogram records are missing.',
                 'The drop-window subset counts positive overlap with known or inferred recorder windows reporting drops. Unplaced or later completion-window drops may also hide operations.',
                 'Host operation overlap includes waits and work on other threads. Display/GPU observations, pacing overruns and save handle lifetimes are context only; the legacy work union also includes these spans.',
                 'Slow spans are incomplete samples; absence of overlap does not exclude a cause.',
                 'Overlapping or nested durations must not be added together.',
                 'Work-overlap union is across recorded threads, not causal attribution or GPU/CPU time. Uncovered time is not proof of guest CPU work.',
                 'Sampling windows are approximate completion windows; unknown or dropped windows cannot establish absence of work. No reported drops still excludes operations below the sampling threshold.',
                 'A later completion-window drop may hide a long operation that overlapped an earlier frame; possible_late_drops is uncertainty, not an attributed cause.',
                 'Context histograms partition existing timings; they are not additional work. Role identifies the requester, not the owner of a contended lock.',
                 'Lock totals cover instrumented intervals only, not every acquisition. Wait, hold and nested work overlap; never sum them as frame cost.',
                 'Observed lock owners are samples, may be unavailable, and do not identify every owner during a wait. Thread CPU time, when available, covers the full observed interval, not only its overlap with a frame.',
                 'Lock observations use a separate 16.667ms threshold and bounded buffer. No reported drops excludes neither shorter waits nor uninstrumented work.',
                 'Lock samples retain the longest completed intervals when full; completion order and recorder contention can still hide relevant work.',
                 'Unfinished waits and work completing after capture are absent even with zero drops. Missing or empty observations do not prove that a probe was enabled or that its target was reached.',
                 'Save candidates are filename-classified, not proof of autosave; their handle windows include idle time and exclude earlier serialization and later durability.',
                 'Save phases partition a written handle window at the last observed write start and entry to close. The last write can still be in flight at close. Older logs have only the overall window.',
                 'Display and GPU durations use the Metal media clock. Long presented intervals and completed GPU command intervals can be mapped to the host clock. GPU overlaps refer to execution intervals, not callback delivery or GPU occupancy.',
                 'A null sampled_gpu_command_overlap_union_ms means no timed GPU buffer sample overlapped the gap. Older logs, short buffers, unavailable clock mapping and recorder drops can all leave it null.',
                 'gpu_frame_busy and gpu_frame_span group command buffers by the presented callback they completed before, not by the drawable they built. gpu_frame_span includes idle gaps between buffers. Neither is a CPU measurement.',
                 'Older logs have no display or GPU kinds; the display block is then absent, not zero.',
                 'Use a separate log for each launch; anonymous thread ordinals restart per process.'])
    if gaps is not None:
        if image_conflict:
            raise RuntimeError('image table changed within one launch; use one unmodified launch log')
        scoped = session_scoped or (launch_origin is not None and not evidence_before_launch)
        result['cpu_gap_correlation'] = correlate_cpu_gaps(
            gaps, images, spans, frames, correlations, scoped, launch_origin)
    return result


def bounded_lines(path):
    with path.open('rb') as source:
        consumed = 0
        while True:
            line = source.readline(MAX_LINE+1)
            if not line:
                return
            consumed += len(line)
            if len(line)>MAX_LINE or consumed>MAX_BYTES:
                raise RuntimeError('input exceeds local analysis bound')
            yield line.decode('utf-8',errors='replace')


def summarize_input(path, slot):
    if slot is None:
        return summarize(bounded_lines(path))
    from receive_private_diagnostics import read_diagnostic_session
    session = read_diagnostic_session(path, slot)
    report = summarize(session['lines'], session_scoped=True)
    report['session'] = dict(slot=slot, build=session['build'], capture=session['capture'])
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log',type=Path,help='one locally collected launch log; read only')
    parser.add_argument('--session', choices=('current', 'previous'), help='select one launch from an iPhone diagnostic JSON')
    parser.add_argument('--compare', type=Path, help='compare completed benchmarks against a second launch')
    parser.add_argument('--compare-session', choices=('current', 'previous'), help='select the second launch from an iPhone JSON')
    args = parser.parse_args()
    if args.compare_session and not args.compare:
        parser.error('--compare-session requires --compare')
    try:
        result = summarize_input(args.log, args.session)
        if args.compare:
            other = summarize_input(args.compare, args.compare_session)
            comparison = compare_benchmarks(result, other)
            comparison['sessions'] = [r.get('session') for r in (result, other)]
            print(json.dumps(comparison, indent=2, allow_nan=False))
            return 0 if comparison['matched'] else 1
    except (OSError,RuntimeError) as error:
        # Do not echo raw lines or file names in generated reports.
        parser.exit(2, 'Unable to analyze this local log: '+
                    (str(error) if isinstance(error,RuntimeError) else 'file could not be read')+'\n')
    print(json.dumps(result,indent=2,allow_nan=False))
    cpu_only = result.get('cpu_gap_correlation', {}).get('cpu_only_by_status', {})
    return 0 if result['benchmark_runs'] or result['timing_records'] or result['stall_records'] or result['lock_records'] or \
        result['shader_lead']['observations'] or result['shader_lead']['drop_records'] or \
        cpu_only.get('complete') or cpu_only.get('partial') else 1


if __name__ == '__main__':
    sys.exit(main())
