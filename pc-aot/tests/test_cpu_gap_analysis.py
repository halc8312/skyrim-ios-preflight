"""Check split main-thread observations independently of the app or a particular game build."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_cpu_sample import UUID, SYMBOLS, analyzer, native_lines, receiver
from test_private_diagnostics import authored_bundle


def rows(total, start=1_000, duration=600_000_000, main=5, present=9, dropped=3, points=None):
    end = start + duration
    kept = min(total, 100)
    if points is None:
        points = [f'{max(duration - 500_000_000, 0) // 1000 + i}:{1 + i % 3}:0@4004,255@0' for i in range(kept)]
    parts = max(1, (kept + 9) // 10)
    return [f'IOS_CPU_GAP schema=1 start_ns={start} end_ns={end} main_thread={main} present_thread={present} '
            f'sampler_thread={7 if total else 0} eligible={total} kept={kept} dropped={dropped} part={p} parts={parts} '
            f'samples={";".join(points[(p - 1) * 10:p * 10])}' for p in range(1, parts + 1)]


def report(lines, *args):
    return analyzer.summarize(lines, *args)['frame_gaps']


class GapAnalysisTests(unittest.TestCase):
    def test_cli_selects_one_launch_from_an_iphone_export(self):
        bundle = authored_bundle()
        for slot, count in zip(bundle['sessions'], (1, 3)):
            slot['lines'] = rows(count)
            slot['snapshot_bytes'] = sum(len(line) + 1 for line in slot['lines'])
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'diagnostics.json'
            path.write_text(json.dumps(bundle), encoding='utf-8')
            for slot, count in zip(bundle['sessions'], (1, 3)):
                output = subprocess.check_output([sys.executable, '-B', analyzer.__file__, str(path),
                                                  '--session', slot['slot']], text=True)
                parsed = json.loads(output)
                self.assertEqual(parsed['session']['build'], slot['build'])
                gap, = parsed['frame_gaps']['reports']
                self.assertEqual(gap['kept'], count)

    def test_core_output_survives_private_receiver_bundle(self):
        native = [r for r in native_lines() if r.startswith('IOS_CPU_GAP ')]
        self.assertTrue(native)
        payload = authored_bundle()
        session = payload['sessions'][0]
        session['lines'] = native
        session['snapshot_bytes'] = sum(len(v) + 1 for v in native)
        accepted = receiver.Schema().bundle(json.dumps(payload).encode())['sessions'][0]['lines']
        self.assertEqual(accepted, native)
        result = report(accepted)
        self.assertGreater(result['status_counts']['complete'], 0)
        self.assertEqual(result['status_counts']['invalid'], 0)

    def test_existing_sessions_and_exact_marker(self):
        legacy = 'IOS_CPU_SAMPLER schema=1 enabled=1 hz=500'
        expected = analyzer.summarize([legacy])
        self.assertNotIn('frame_gaps', expected)
        self.assertEqual(analyzer.summarize([legacy, rows(1)[0].replace('IOS_CPU_GAP', 'XIOS_CPU_GAP')]), expected)
        mixed = analyzer.summarize([legacy, *rows(1)])
        del mixed['frame_gaps']
        self.assertEqual(mixed, expected)

    def test_receiver_and_reordered_duplicate_parts(self):
        parts = rows(1024)
        schema = receiver.Schema()
        for row in parts:
            schema.line(row)
        result = report([parts[-1], *parts[::-1]])
        detail, = result['reports']
        self.assertEqual((detail['status'], detail['received_samples'], detail['duplicate_parts'],
                          detail['subsampled'], detail['dropped_gaps']), ('complete', 100, 1, 924, 3))
        self.assertEqual(detail['observed'], dict(running=34, waiting=33, other=33))
        self.assertEqual(result['complete_main_states_by_present_thread']['different'], detail['observed'])
        self.assertFalse(detail['main_is_present'])

    def test_partial_same_unknown_and_empty_gap(self):
        parts = rows(24, main=4, present=4)
        result = report([parts[2], parts[0], *rows(0, main=0, present=0)])
        empty, partial = result['reports']
        self.assertEqual((empty['status'], empty['received_samples'], empty['dropped_gaps']), ('complete', 0, 3))
        self.assertIsNone(empty['main_is_present'])
        self.assertTrue(partial['main_is_present'])
        self.assertEqual((partial['status'], partial['missing_parts'], partial['received_samples']), ('partial', [2], 14))
        self.assertFalse(any(result['complete_main_thread_leaves'].values()))

    def test_conflicts_and_time_reversal_across_parts(self):
        parts = rows(11)
        for bad in (parts[0].replace('0@4004', '1@4', 1), parts[1].replace('main_thread=5', 'main_thread=6'),
                    parts[1].replace('100010:', '100000:')):
            with self.subTest(bad=bad[-100:]):
                result = report([parts[0], bad])
                self.assertEqual(result['reports'][0]['status'], 'invalid')
                self.assertFalse(any(result['complete_main_thread_leaves'].values()))
        self.assertEqual(len(report([*rows(1), *rows(1, present=10), *rows(1, start=2_000)])['reports']), 3)

    def test_ranges_and_numeric_only_stacks(self):
        row, = rows(1)
        for old, new in [('255@0', '255@fd'), ('0@4004', '32@0'), ('0@4004', '/private/file'),
                         ('0@4004', '1@100000000'), ('0@4004', ','.join(['1@1'] * 9)),
                         (':1:0@4004', ':4:0@4004'), ('samples=', 'path=/foo samples=')]:
            bad = row.replace(old, new)
            with self.subTest(new=new), self.assertRaises(receiver.Rejected):
                receiver.Schema().line(bad)
            self.assertEqual(report([bad])['invalid_records'], 1)
        for bad in [row.replace('eligible=1', 'eligible=1025'), row.replace('kept=1', 'kept=2'),
                    row.replace('sampler_thread=7', 'sampler_thread=0'), row.replace('100000:', '99999:'),
                    row.replace('100000:', '600000:'), row.replace('parts=1', 'parts=2'),
                    rows(0)[0].replace('sampler_thread=0', 'sampler_thread=1'),
                    *rows(1, duration=50_000_000), row.replace('start_ns=1000', 'start_ns=18446744073709551616')]:
            self.assertEqual(report([bad])['invalid_records'], 1)
        self.assertEqual(report(rows(1, duration=50_000_001))['reports'][0]['status'], 'complete')

    def test_only_verified_images_get_names_and_unknown_frames_remain_anonymous(self):
        image = f'IOS_CPU_IMAGE schema=1 index=0 uuid={UUID} text_size=20480'
        points = ['100000:2:0@4004,255@0', '100001:2:255@0']
        lines = [*rows(2, points=points), image]
        table = analyzer.Symbols(SYMBOLS)
        def leaves(data):
            return {row['leaf'] for row in data['complete_main_thread_leaves']['waiting']}
        self.assertEqual(leaves(report(lines, {UUID: table})), {'_f_401000', '(outside app images)'})
        self.assertEqual(leaves(report(lines, {0: table}, {0: UUID})), {'_f_401000', '(outside app images)'})
        self.assertIn('image0+0x4004', leaves(report(lines, {0: table})))
        with self.assertRaises(RuntimeError):
            report(lines, {0: table}, {0: 'f' * 32})
        self.assertEqual(report([*rows(1), image.replace('20480', '16384')])['reports'][0]['status'], 'invalid')
