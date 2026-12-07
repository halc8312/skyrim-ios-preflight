"""Authored numeric logs and actual public recorder output, no device inputs."""
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('frame_analysis',ROOT/'scripts/analyze-frame-timing.py')
analyzer=importlib.util.module_from_spec(spec);spec.loader.exec_module(analyzer)

def timing(kind='frame_gap',end=5000000000,bins=None):
    bins=bins or [0]*20
    return ('IOS_TIMING schema=1 approximate_window=1 '+f'end_ns={end} window_ns=5000000000 '
            f'kind={kind} samples={sum(bins)} total_ns=123000000 max_ns=100000000 failures_known=0 '
            'failures=0 sleep_calls=0 bins='+','.join(map(str,bins)))

def stalls(items,busy=0,full=0):
    return ('IOS_STALL schema=1 threshold_ns=50000000 '+f'count={len(items)} dropped_busy={busy} '
            f'dropped_full={full} fields=kind,thread,start_ns,end_ns,failed,estimated_end spans='+
            ';'.join(','.join(map(str,item)) for item in items))

def stalls_v3(items, start, end, busy=0, full=0):
    return stalls(items,busy,full).replace('schema=1', 'schema=3').replace(
        ' fields=',f' window_start_ns={start} window_end_ns={end} fields=').replace(
        'estimated_end spans=', 'estimated_end,role,source,result spans=')

def cpu_gap(start, end, present, *, main=5, samples='0:1:0@1;2:2:255@0;3:3:0@2', kept=3,
            part=1, parts=1, dropped=0):
    return (f'IOS_CPU_GAP schema=1 start_ns={start} end_ns={end} main_thread={main} '
            f'present_thread={present} sampler_thread={9 if kept else 0} eligible={kept} kept={kept} '
            f'dropped={dropped} part={part} parts={parts} samples={samples}')


class FrameGapCorrelationTests(unittest.TestCase):
    stage = 'IOS_STAGE sdl-application-entry monotonic=1.000000000'
    start = (1 << 53) + 11   # Adjacent ticks would collide after conversion to a double.
    end = start + 120_000_000

    def frame(self, present=5, estimated=0):
        return stalls([(0, present, self.start, self.end, 0, estimated)])

    def test_exact_integer_identity_keeps_other_present_and_nearby_ticks_separate(self):
        start, end = self.start, self.end
        exact = cpu_gap(start, end, 5, main=7, dropped=2)
        report = analyzer.summarize(iter([self.stage, exact, self.frame(), exact,
                                         cpu_gap(start, end, 4), cpu_gap(start+1, end, 5),
                                         cpu_gap(start, end+1, 5), self.frame(3)]))
        matched, absent = report['longest_sampled_frame_gaps']
        self.assertEqual((matched['start_ns'], matched['end_ns'], matched['present_thread']), (start, end, 5))
        self.assertEqual(matched['main_thread_cpu'], dict(status='matched', main_thread=7, main_is_present=False,
                         sampler_thread=9, eligible=3, kept=3, received_samples=3,
                         observed={'running':1, 'waiting':1, 'other':1}))
        self.assertEqual(absent['main_thread_cpu'], {'status':'stall_only'})
        summary = report['cpu_gap_correlation']
        self.assertEqual(summary['counts'], dict(matched=1, partial=0, invalid=0, unverified=0, stall_only=1, cpu_only=3))
        self.assertEqual(len(summary['longest_cpu_only']), 3)
        self.assertEqual(summary['cpu_reported_other_dropped_gaps'], 2)

    def test_partial_invalid_and_untrusted_records_have_no_attributed_states(self):
        start, end = self.start, self.end
        complete = cpu_gap(start, end, 5)
        partial = cpu_gap(start, end, 5, kept=11, part=2, parts=2, samples='5:2:0@1')
        image = 'IOS_CPU_IMAGE schema=1 index=0 uuid='+'0'*32+' text_size=2'
        def evidence(lines):
            return analyzer.summarize(lines)['longest_sampled_frame_gaps'][0]['main_thread_cpu']
        for lines, status in [
            ([self.frame(), complete], 'unverified_launch'),
            ([self.frame(), self.stage, complete], 'unverified_launch'),
            ([self.stage, self.frame(0), cpu_gap(start, end, 0)], 'unknown_present_thread'),
            ([self.stage, self.frame(estimated=1), complete], 'unverified_stall'),
            ([self.stage, self.frame(), self.frame(estimated=1), complete], 'unverified_stall'),
            ([self.stage, self.frame(), partial], 'partial'),
            ([self.stage, self.frame(), complete, complete.replace('main_thread=5','main_thread=6')], 'invalid'),
            ([self.stage, self.frame(), image, complete], 'invalid')]:
            with self.subTest(status=status, lines=len(lines)):
                result = evidence(lines)
                self.assertEqual(result['status'], status)
                self.assertNotIn('observed',result)
        self.assertEqual(evidence([self.stage, self.frame(), partial])['missing_parts'], [1])
        with self.assertRaisesRegex(RuntimeError, 'multiple launch'):
            evidence([self.stage, complete, self.stage.replace('1.000','2.000'), self.frame()])
        with self.assertRaisesRegex(RuntimeError, 'image table changed'):
            evidence([self.stage, self.frame(), complete, image, image.replace('text_size=2','text_size=3')])

    def test_legacy_output_cpu_only_and_empty_observation(self):
        plain = analyzer.summarize([self.frame()])
        self.assertNotIn('main_thread_cpu', plain['longest_sampled_frame_gaps'][0])
        self.assertNotIn('cpu_gap_correlation', plain)
        self.assertEqual(plain, analyzer.summarize([self.frame(), 'XIOS_CPU_GAP invalid',
                        'IOS_CPU_IMAGE schema=1 index=0 uuid='+'a'*32+' text_size=500']))
        no_samples = cpu_gap(self.start, self.end, 5, samples='', kept=0, dropped=3)
        out = analyzer.summarize([self.stage, no_samples, stalls([], full=1)])
        self.assertEqual(out['dropped_full'], 1)
        self.assertEqual(out['cpu_gap_correlation']['counts']['cpu_only'], 1)
        out = analyzer.summarize([self.stage, no_samples, self.frame()])
        self.assertEqual(out['longest_sampled_frame_gaps'][0]['main_thread_cpu']['received_samples'], 0)
        self.assertEqual(out['cpu_gap_correlation']['cpu_reported_other_dropped_gaps'], 3)

    def test_json_sessions_do_not_supply_each_others_evidence(self):
        def session(slot, lines):
            return dict(slot=slot, build=65, lines=lines, excluded_lines=0,
                        snapshot_bytes=sum(len(line)+1 for line in lines),
                        capture='live_prefix' if slot=='current' else 'closed')
        record = cpu_gap(self.start, self.end, 5)
        bundle = dict(schema=1, app_build=65, report_id='a'*32, sessions=[
            session('current', [self.frame(), record]), session('previous', [self.frame()])])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'authored.json'
            path.write_text(json.dumps(bundle))
            for slot in ('current','previous'):
                out = subprocess.run([sys.executable,'-B',str(ROOT/'scripts/analyze-frame-timing.py'),
                                      str(path),'--session',slot], check=True, capture_output=True, text=True)
                row, = json.loads(out.stdout)['longest_sampled_frame_gaps']
                if slot == 'current':
                    self.assertTrue(row['main_thread_cpu']['main_is_present'])
                else:
                    self.assertNotIn('main_thread_cpu', row)


class FrameTimingAnalysisTests(unittest.TestCase):
    magic_record = ('IOS_BENCHMARK schema=1 run=1 scene=6 status=1 start_ns=1000000000 end_ns=21000000000 '
                    'intervals=1150 total_ns=19990000000 over100=1 max_ns=150000000 p99_ms=24 render=956x440 '
                    'selected_height=720 cap=60,60 thermal=1,1 low_power=0 seen=127 '
                    'phase_ms=6,2010,3302,7004,8305,12004,13309,0')

    def test_benchmark_matches_actual_input_phases_and_measured_present_window(self):
        record = self.magic_record
        def frame(start_ms, duration_ms):
            return (0, 5, start_ms*1000000, (start_ms+duration_ms)*1000000, 0, 0)
        timed = frame(4200, 150)  # 3,200–3,350 ms into the script, across trigger release
        rows = [stalls([frame(1006, 200), timed, frame(20950, 200), frame(8500, 100)]),
                stalls([timed]), record, record]
        result = analyzer.summarize(rows)
        run, = result['benchmark_runs']
        self.assertEqual((result['invalid_records'], result['duplicate_benchmark_records']), (0, 1))
        self.assertEqual((run['scene'], run['over100'], run['sampled_gaps_over_100ms']), (6, 1, 1))
        self.assertEqual(run['longest_sample'], dict(start_ms_from_benchmark=3200, duration_ms=150,
                         thread=5, input_at_start='left_trigger', input_at_end='idle'))
        with self.assertRaises(RuntimeError):
            analyzer.summarize([record, record.replace('956x440', '1564x720')])
        for bad in (record.replace('seen=127', 'seen=31'), record.replace('6,2010', '2310,2010'),
                    record.replace('render=956x440', 'render=956x440x1')):
            self.assertEqual(analyzer.summarize([bad])['invalid_records'], 1)

    def test_benchmark_pair_uses_rendered_size_scene_and_stable_observed_conditions(self):
        record = self.magic_record
        a = analyzer.summarize([record])
        b = analyzer.summarize([record.replace('run=1', 'run=8')])
        same = analyzer.compare_benchmarks(a, b)
        self.assertEqual(same['unmatched_runs'], [0, 0])
        self.assertEqual(same['matched'][0]['second']['runs'], [8])
        self.assertAlmostEqual(same['matched'][0]['first']['gaps_over_100ms_per_minute'], 60/19.99)
        for source, target in (('956x440','1564x720'), ('cap=60,60','cap=60,45'), ('scene=6','scene=4'),
                               ('thermal=1,1','thermal=1,2'), ('low_power=0','low_power=1'), ('status=1','status=4')):
            other = analyzer.summarize([record.replace(source, target)])
            self.assertEqual(analyzer.compare_benchmarks(a, other)['unmatched_runs'], [1, 1])
        empty = analyzer.summarize([timing()])
        self.assertEqual(analyzer.compare_benchmarks(a, empty)['matched'], [])

    def test_read_phone_bundle_sessions_independently(self):
        record = self.magic_record
        def session(slot, build):
            return dict(slot=slot, build=build, lines=[record], excluded_lines=0, snapshot_bytes=len(record) + 1,
                        capture='live_prefix' if slot == 'current' else 'closed')
        bundle = dict(schema=1, app_build=65, report_id='a'*32, sessions=[session('current',65),session('previous',64)])
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'report.json'
            original = json.dumps(bundle)
            path.write_text(original)
            proc = subprocess.run([sys.executable, '-B', str(ROOT/'scripts/analyze-frame-timing.py'),
                                   str(path), '--session', 'previous', '--compare', str(path),
                                   '--compare-session', 'current'], text=True, capture_output=True, check=True)
            comparison = json.loads(proc.stdout)
            self.assertEqual([s['build'] for s in comparison['sessions']], [64, 65])
            self.assertEqual(comparison['matched'][0]['render'], [956, 440])
            self.assertEqual(path.read_text(), original)

    def test_explicit_stall_window_replay_does_not_duplicate_gaps_or_drops(self):
        frame = (0, 1, 1, 150000001, 0, 0, 0, 0, 0)
        row = stalls_v3([frame], 1, 200000001, full=3)
        result = analyzer.summarize([row, row])
        self.assertEqual((result['duplicate_stall_records'], result['stall_records'],
                          result['sampled_spans'], result['dropped_full']), (1, 1, 1, 3))
        with self.assertRaisesRegex(RuntimeError, 'conflicting stall'):
            analyzer.summarize([row, stalls_v3([], 1, 200000001, full=3)])
        with self.assertRaisesRegex(RuntimeError, 'backwards'):
            analyzer.summarize([row, stalls_v3([], 1, 180000001)])
        legacy = stalls([], full=1)
        self.assertEqual(analyzer.summarize([legacy, legacy])['dropped_full'], 2)

    def test_overlapping_gpu_execution_is_unioned_and_separate_from_host_work(self):
        ms = 1_000_000
        frame = (analyzer.KINDS.index('frame_gap'), 1, 300*ms, 600*ms, 0, 0)
        gpu = analyzer.KINDS.index('gpu_command_buffer')
        samples = [(gpu, 1, 250*ms, 400*ms, 0, 0),
                   (gpu, 2, 350*ms, 480*ms, 0, 0),
                   (gpu, 2, 600*ms, 710*ms, 0, 0)]
        gap = analyzer.summarize([stalls([frame, *samples])])['longest_sampled_frame_gaps'][0]
        self.assertEqual(gap['sampled_gpu_command_overlap_union_ms'], 180)
        self.assertEqual(gap['sampled_host_operation_overlap_union_ms'], 0)
        self.assertEqual([s['thread_relation'] for s in gap['overlaps']], ['gpu_execution']*2)
        historic = analyzer.summarize([stalls([frame]), timing('gpu_command_buffer')])
        self.assertIsNone(historic['longest_sampled_frame_gaps'][0]['sampled_gpu_command_overlap_union_ms'])

    def test_all_long_gaps_distinguish_observed_operations_from_context(self):
        ms = 1_000_000
        def row(kind, start, end):
            return (analyzer.KINDS.index(kind), 1, start * ms, end * ms, 0, 0)
        frames = [row('frame_gap', i * 400, i * 400 + 200) for i in range(1, 22)]
        rows = [stalls([f]) for f in frames]
        rows += [stalls([frames[0], row('frame_gap', 9000, 9100)]),
                 stalls([row('display_interval', 400, 600),
                         row('save_candidate_window', 400, 600),
                         row('pacer_overrun', 410, 590)]),
                 stalls([row('texture_load', 350, 400), row('present_host', 600, 660)]),
                 stalls([row('graphics_pipeline', 8400, 8510), row('mvk_msl_wait', 8420, 8480)])]
        rows += [stalls_v3([], 450 * ms, 800 * ms, full=2)]
        result = analyzer.summarize(rows)
        self.assertEqual(result['sampled_frame_gaps_over_100ms'],
                         dict(sampled=21, with_host_operation=1, with_lock_only=0,
                              without_sampled_host_or_lock=20, without_sampled_host_or_lock_in_drop_window=1))
        self.assertEqual(len(result['longest_sampled_frame_gaps']), 20)
        gap = result['longest_sampled_frame_gaps'][0]
        self.assertEqual(gap['sampled_work_overlap_union_ms'], 200)
        self.assertEqual(gap['sampled_host_operation_overlap_union_ms'], 0)
        nested = analyzer.summarize([stalls([frames[-1]]), rows[-2]])
        self.assertEqual(nested['longest_sampled_frame_gaps'][0]['sampled_host_operation_overlap_union_ms'], 110)

    def test_lock_only_summary_includes_nested_and_touching_intervals(self):
        ms = 1_000_000
        spans = [dict(kind='frame_gap', thread=3, start=t*ms, end=(t+150)*ms) for t in (100, 300, 600)]
        spans.append(dict(kind='read_file', thread=4, start=420*ms, end=510*ms))
        locks = [dict(start=90*ms, end=600*ms), dict(start=150*ms, end=200*ms)]
        self.assertEqual(analyzer.sampled_long_gap_summary(spans, locks),
                         dict(sampled=3, with_host_operation=1, with_lock_only=1,
                              without_sampled_host_or_lock=1, without_sampled_host_or_lock_in_drop_window=0))

    def test_public_schema_matches_real_recorder(self):
        source=(ROOT/'ios/runtime-port/performance_metrics.c').read_text()
        bounds=source.split('static const uint64_t upper_ns[SKYRIM_PERF_BUCKET_COUNT] = {',1)[1].split('};',1)[0]
        self.assertEqual(tuple(analyzer.U64 if s.strip()=='UINT64_MAX' else int(s) for s in bounds.split(',')),analyzer.UPPER)
        names=source.split('static const char *const names[SKYRIM_PERF_KIND_COUNT] = {',1)[1].split('};',1)[0]
        self.assertEqual(tuple(re.findall(r'"([a-z0-9_]+)"',names)),analyzer.KINDS)

    def test_percentiles_are_ranges_and_threshold_counts_exclude_exact_boundary(self):
        bins=[0]*20;bins[0]=1;bins[11]=89;bins[12]=5;bins[13]=3;bins[15]=1;bins[19]=1
        result=analyzer.summarize([timing(bins=bins)])['kinds']['frame_gap']
        self.assertEqual(result['samples'],100)
        self.assertEqual(result['p95'],dict(lower_exclusive_ms=50,upper_inclusive_ms=66.666667))
        self.assertEqual(result['p99'],dict(lower_exclusive_ms=166.666667,upper_inclusive_ms=250))
        self.assertEqual((result['over_50ms'],result['over_100ms'],result['over_250ms']),(10,2,1))
        self.assertIsNone(result['failures'])
        self.assertIsNone(analyzer.percentile([0]*20,99))
        self.assertIsNone(analyzer.percentile([0]*19+[1],99)['upper_inclusive_ms'])

    def test_overlaps_keep_threads_estimates_and_incompleteness_without_summing(self):
        spans=[(0,1,100000000,300000000,0,0), (4,1,150000000,280000000,0,0),
               (9,2,200000000,400000000,0,0), (13,0,260000000,360000000,1,1),
               (6,1,400000000,500000000,0,0)]
        r=analyzer.summarize([stalls(spans,3,5)])
        gap=r['longest_sampled_frame_gaps'][0]
        self.assertEqual(gap['duration_ms'],200)
        self.assertEqual([s['overlap_ms'] for s in gap['overlaps']],[130,100,40])
        self.assertEqual([s['thread_relation'] for s in gap['overlaps']],['same','different','unknown'])
        self.assertTrue(gap['overlaps'][-1]['estimated_endpoint'])
        self.assertTrue(gap['overlaps'][-1]['failed'])
        self.assertEqual((r['sampled_spans'],r['dropped_busy'],r['dropped_full']),(5,3,5))
        self.assertNotIn('cause',gap)
        self.assertEqual(gap['sampled_work_overlap_union_ms'],150)
        self.assertEqual(gap['frame_interval_without_sampled_work_ms'],50)
        self.assertEqual(gap['sampling_status'],'drops_reported')

    def test_new_sampling_window_reports_drops_without_fabricating_a_cause(self):
        frame = (0,1,100000000,300000000,0,0,0,0,0)
        compile = (4,2,150000000,280000000,0,0,1,0,0)
        nested = (33,2,160000000,270000000,0,0,1,0,0)
        # The missing work is recorded in a neighboring report whose interval
        # overlaps the frame. Later drops are kept separate because a long
        # operation could finish later while still overlapping this frame.
        rows=[stalls_v3([frame,compile,nested],50000000,250000000),
              stalls_v3([],250000000,400000000,full=2),
              stalls_v3([],500000000,700000000,busy=3)]
        result=analyzer.summarize(rows);gap=result['longest_sampled_frame_gaps'][0]
        self.assertEqual((result['invalid_records'],result['sampling_windows_with_drops']),(0,2))
        self.assertEqual((gap['window_dropped_busy'],gap['window_dropped_full']),(0,2))
        self.assertEqual(gap['later_window_dropped_busy'],3)
        self.assertEqual(gap['sampled_work_overlap_union_ms'],130)
        self.assertEqual(gap['frame_interval_without_sampled_work_ms'],70)
        self.assertEqual(gap['sampling_status'],'drops_reported')
        self.assertIsNone(gap['start_ms_from_first_timing_window'])
        self.assertEqual(analyzer.summarize(rows[:1])['longest_sampled_frame_gaps'][0]['sampling_status'],
                         'no_reported_drops')
        late=analyzer.summarize([rows[0],rows[2]])['longest_sampled_frame_gaps'][0]
        self.assertEqual(late['sampling_status'],'possible_late_drops')
        self.assertEqual((late['window_dropped_busy'],late['later_window_dropped_busy']),(0,3))
        malformed=rows[0].replace('window_start_ns=50000000','window_start_ns=300000000')
        self.assertEqual(analyzer.summarize([malformed])['invalid_records'],1)

    def test_old_sampling_windows_can_be_inferred_without_losing_unknown_coverage(self):
        frame=(0,1,100000000,300000000,0,0)
        unknown=analyzer.summarize([stalls([frame])])['longest_sampled_frame_gaps'][0]
        self.assertEqual(unknown['sampling_status'],'window_unknown')
        result=analyzer.summarize([timing(),stalls([frame],full=1)])
        gap=result['longest_sampled_frame_gaps'][0]
        self.assertEqual(gap['sampling_status'],'drops_reported')
        self.assertEqual(gap['start_ms_from_first_timing_window'],100)

    def test_v3_capacity_and_new_kinds_keep_old_contracts(self):
        frames=[(0,1,1,60000001,0,0,0,0,0)]*8
        work=[(34,1,1,60000001,0,0,0,0,0)]*32
        row=stalls_v3(frames+work,0,70000000)
        self.assertEqual(len(analyzer.stalls(row.split('IOS_STALL ',1)[1])[0]),40)
        self.assertEqual(analyzer.summarize([row])['invalid_records'],0)
        for invalid in (stalls_v3(frames+[frames[0]],0,70000000),
                        stalls_v3(work+[work[0]],0,70000000)):
            self.assertEqual(analyzer.summarize([invalid])['invalid_records'],1)
        # Old versions retain their original 4/12 limits.
        old=stalls([(0,1,1,60000001,0,0)]*5)
        self.assertEqual(analyzer.summarize([old])['invalid_records'],1)

    def test_malformed_unknown_duplicate_and_cross_launch_inputs_are_not_success_samples(self):
        valid=timing(bins=[1]+[0]*19)
        invalid=[valid.replace('schema=1','schema=2'),valid.replace('samples=1','samples=2'),
                 valid+' schema=1',valid.replace('kind=frame_gap','kind=game_private_name'),
                 valid.replace('max_ns=100000000','max_ns=-1'),
                 valid.replace('max_ns=100000000','max_ns=18446744073709551616'),
                 stalls([(99,1,1,60000000,0,0)]),stalls([(0,1,1,10,0,0)]),
                 stalls([(0,1,1,60000000,0,0)]).replace('count=1','count=2')]
        r=analyzer.summarize(['private path /Game/secret.ess',valid,valid,*invalid])
        self.assertEqual(r['timing_records'],1);self.assertEqual(r['invalid_records'],len(invalid))
        self.assertEqual(r['duplicate_timing_records'],1)
        self.assertNotIn('secret',json.dumps(r));self.assertNotIn('game_private_name',json.dumps(r))
        with self.assertRaises(RuntimeError):analyzer.summarize([valid,timing(end=10)])
        self.assertEqual(analyzer.summarize([stalls([],1,2)])['dropped_full'],2)

    def test_context_partitions_and_v1_v2_spans_are_not_double_counted(self):
        bins=[0]*20;bins[14]=2
        root=timing('mvk_msl_wait',bins=bins)
        part=root.replace('IOS_TIMING ','IOS_TIMING_CONTEXT ')+' role=1 source=1 result=0'
        old=stalls([(0,1,100000000,300000000,0,0)])
        new=stalls([(21,2,100000000,300000000,0,0,2,3,0)]).replace('schema=1','schema=2').replace('estimated_end spans=','estimated_end,role,source,result spans=')
        r=analyzer.summarize([root,part,part,old,new])
        self.assertEqual(r['invalid_records'],0)
        self.assertEqual(r['kinds']['mvk_msl_wait']['samples'],2)
        self.assertEqual(len(r['work_contexts']),1)
        self.assertEqual(r['work_contexts'][0]['over_100ms'],2)
        self.assertEqual(r['duplicate_context_records'],1)
        self.assertIsNone(r['work_contexts'][0]['failures'])
        span=r['longest_sampled_frame_gaps'][0]['overlaps'][0]
        self.assertEqual((span['role'],span['source'],span['result']),(2,3,0))
        for bad in (part.replace('role=1','role=99'),new.replace(',2,3,0',',2,9,0')):
            self.assertEqual(analyzer.summarize([bad])['invalid_records'],1)

    def test_exact_state_wait_stays_distinct_from_legacy_wait(self):
        bins = [0] * 20; bins[14] = 1
        old = timing('graphics_compile_wait', bins=bins)
        new = timing('graphics_state_wait', bins=bins)
        context = new.replace('IOS_TIMING ', 'IOS_TIMING_CONTEXT ') + ' role=1 source=0 result=1'
        spans = stalls_v3([(0,1,100000000,300000000,0,0,0,0,0),
                           (38,2,110000000,290000000,0,0,1,0,1)], 1, 5000000000)
        result = analyzer.summarize([old, new, context, spans])
        self.assertEqual(result['invalid_records'], 0)
        for kind in ('graphics_compile_wait', 'graphics_state_wait'):
            self.assertEqual(result['kinds'][kind]['samples'], 1)
        self.assertEqual(result['longest_sampled_frame_gaps'][0]['overlaps'][0]['kind'], 'graphics_state_wait')
        self.assertEqual(result['work_contexts'][0]['result'], 1)
        self.assertEqual(analyzer.summarize([context.replace('source=0', 'source=1')])['invalid_records'], 1)

    def test_pipeline_role_contexts_reject_source_and_wait_result_tags(self):
        for kind in ('graphics_pipeline', 'compute_pipeline', 'mvk_convert'):
            row = timing(kind, bins=[1]+[0]*19).replace('IOS_TIMING ', 'IOS_TIMING_CONTEXT ')
            row += ' role=1 source=0 result=0'
            self.assertEqual(analyzer.summarize([row])['invalid_records'], 0)
            for bad in (row.replace('source=0', 'source=1'), row.replace('result=0', 'result=1')):
                self.assertEqual(analyzer.summarize([bad])['invalid_records'], 1)

    def test_cli_bounds_and_read_only_output(self):
        with tempfile.TemporaryDirectory(prefix='frame-analysis-') as tmp:
            path=Path(tmp)/'authored.log';content=timing(bins=[1]+[0]*19)+'\n'
            path.write_text(content)
            r=analyzer.summarize(analyzer.bounded_lines(path));self.assertEqual(r['timing_records'],1)
            self.assertEqual(path.read_text(),content)
            path.write_bytes(b'x'*(analyzer.MAX_LINE+1))
            with self.assertRaises(RuntimeError):list(analyzer.bounded_lines(path))

    def test_actual_c_recorder_outputs_are_accepted(self):
        cc=shutil.which(os.environ.get('CC','cc'))
        if not cc:self.skipTest('POSIX host C compiler required')
        with tempfile.TemporaryDirectory(prefix='frame-recorder-') as tmp:
            work=Path(tmp);source=work/'emit.c';binary=work/'emit'
            source.write_text('''#include "performance_metrics.h"
int main(int argc,char **argv){
 uint64_t now=skyrim_perf_now_ns();
 (void)argv;
 if(argc>1){
  for(unsigned i=0;i<8;++i)
   skyrim_perf_interval(SKYRIM_PERF_FRAME_GAP,now-200000000+i,now,0,0);
  for(unsigned i=0;i<32;++i)
   skyrim_perf_interval(SKYRIM_PERF_PACER_RUNLOOP,now-150000000+i,now,0,0);
  skyrim_perf_log_window();return 0;
 }
 skyrim_perf_interval(SKYRIM_PERF_FRAME_GAP,now-200000000,now,0,0);
 skyrim_perf_interval(SKYRIM_PERF_GRAPHICS_PIPELINE,now-150000000,now-10000000,0,0);
 for(unsigned k=SKYRIM_PERF_MVK_MSL_WAIT;k<=SKYRIM_PERF_MVK_DISPATCH_BLOCK;++k)
  skyrim_perf_interval(k,now-80000000,now,0,0);
 for(unsigned role=0;role<3;++role){
  SkyrimPerfContext old=skyrim_perf_context_set((SkyrimPerfContext){role,3,2});
  skyrim_perf_interval(SKYRIM_PERF_GRAPHICS_PIPELINE,now-20000000,now,0,0);
  skyrim_perf_interval(SKYRIM_PERF_COMPUTE_PIPELINE,now-20000000,now,role==2,0);
  skyrim_perf_context_set(old);
 }
 skyrim_perf_log_window();return 0;
}''')
            subprocess.run([cc,'-std=c11','-D_POSIX_C_SOURCE=200809L','-O2',
                '-I',str(ROOT/'ios/runtime-port'),str(source),str(ROOT/'ios/runtime-port/performance_metrics.c'),
                '-o',str(binary)],check=True,timeout=45)
            result=subprocess.run([str(binary)],capture_output=True,text=True,check=True,timeout=5)
            r=analyzer.summarize(result.stderr.splitlines())
            self.assertEqual((r['timing_records'],r['stall_records'],r['invalid_records']),(9,1,0))
            self.assertEqual(r['kinds']['frame_gap']['observed_max_ms'],200)
            self.assertEqual(r['longest_sampled_frame_gaps'][0]['overlaps'][0]['overlap_ms'],140)
            contexts = {(c['kind'], c['role']): c for c in r['work_contexts']}
            for kind, expected_samples in (('graphics_pipeline', 4), ('compute_pipeline', 3)):
                parts = [contexts[kind, role] for role in range(3)]
                self.assertEqual(r['kinds'][kind]['samples'], expected_samples)
                self.assertEqual(sum(p['samples'] for p in parts), expected_samples)
                self.assertTrue(all(p['source'] == p['result'] == 0 for p in parts))
                self.assertEqual(sum(p['total_ns'] for p in parts), 200000000 if kind == 'graphics_pipeline' else 60000000)
                self.assertEqual(sum(p['failures'] for p in parts), r['kinds'][kind]['failures'])
            self.assertEqual(contexts['graphics_pipeline', 0]['over_100ms'], 1)
            self.assertEqual(contexts['graphics_pipeline', 1]['over_100ms'], 0)
            self.assertEqual(contexts['compute_pipeline', 2]['failures'], 1)
            for kind in analyzer.KINDS[21:27]:
                self.assertEqual(r['kinds'][kind]['observed_max_ms'],80)
                # NSError may be a warning; these observations do not classify
                # the original API's failure/success or driver cache hits.
                self.assertIsNone(r['kinds'][kind]['failures'])
            burst=subprocess.run([str(binary),'burst'],capture_output=True,text=True,check=True,timeout=5)
            r=analyzer.summarize(burst.stderr.splitlines())
            self.assertEqual((r['invalid_records'],r['sampled_spans'],r['dropped_full']),(0,40,0))
            self.assertEqual(len(r['longest_sampled_frame_gaps']),8)
            self.assertEqual(r['kinds']['pacer_runloop']['samples'],32)
            stall_line=next(line for line in burst.stderr.splitlines() if line.startswith('IOS_STALL '))
            self.assertIn('schema=3 ',stall_line)
            self.assertLess(len(stall_line),8192)

    def test_save_window_is_not_attributed_to_the_closing_thread(self):
        frame = (0, 1, 100000000, 300000000, 0, 0)
        window = (analyzer.KINDS.index('save_candidate_window'), 1, 50000000, 310000000, 0, 0)
        write = (analyzer.KINDS.index('save_candidate_write'), 1, 180000000, 240000000, 1, 0)
        result = analyzer.summarize([stalls([frame, window, write])])
        overlaps = result['longest_sampled_frame_gaps'][0]['overlaps']
        self.assertEqual([x['thread_relation'] for x in overlaps], ['handle_lifetime', 'same'])
        self.assertIn('not proof of autosave', ' '.join(result['caveats']))

    def test_save_phases_keep_cross_thread_boundaries_and_do_not_double_count_the_parent(self):
        intervals = [('frame_gap', 1, 100, 400), ('save_candidate_window', 0, 100, 400),
                     ('save_first_to_last_write_start', 0, 100, 200),
                     ('save_last_write_start_to_close', 0, 200, 340), ('save_close_call', 1, 340, 400)]
        records = [(analyzer.KINDS.index(kind), thread, start*1000000, end*1000000, 0, 0, 0, 0, 0)
                   for kind, thread, start, end in intervals]
        result = analyzer.summarize([stalls_v3(records, 1, 500000000)])
        self.assertEqual(result['invalid_records'], 0)
        gap = result['longest_sampled_frame_gaps'][0]
        self.assertEqual(gap['sampled_work_overlap_union_ms'], 300)
        self.assertEqual({row['kind']:row['thread_relation'] for row in gap['overlaps']},
                         {'save_candidate_window':'handle_lifetime', 'save_first_to_last_write_start':'handle_lifetime',
                          'save_last_write_start_to_close':'handle_lifetime', 'save_close_call':'same'})

if __name__=='__main__':unittest.main()
