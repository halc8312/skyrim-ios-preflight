"""Run the shipping ARM64 Mach sampler on macOS against real waiting/running threads."""
import os
from pathlib import Path
import platform
import runpy
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
PORT = ROOT / "ios/runtime-port"
ANALYZER = runpy.run_path(str(ROOT / "scripts/analyze-cpu-samples.py"))
APPLE_ARM = sys.platform == "darwin" and platform.machine() == "arm64"


@unittest.skipUnless(APPLE_ARM, "Requires a native Apple Silicon macOS process and the macOS SDK")
class AppleCpuGapTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(prefix="apple-cpu-gap-")
        cls.addClassCleanup(tmp.cleanup)
        path = Path(tmp.name)
        cls.bin = path / "cpu-gap"
        objects = []
        for source in [ROOT / "tests/native/test_cpu_gap_apple.c", PORT / "cpu_sampler.m",
                       PORT / "cpu_sample_core.c", PORT / "performance_metrics.c"]:
            obj = path / (source.stem + ".o")
            flags = ["-fobjc-arc"] if source.suffix == ".m" else []
            subprocess.run(["xcrun", "--sdk", "macosx", "clang", "-arch", "arm64", "-std=gnu11",
                            "-O2", "-fno-omit-frame-pointer", "-Wall", "-Wextra", "-Werror",
                            *flags, "-I", PORT, "-c", source, "-o", obj], check=True, timeout=90)
            objects.append(obj)
        subprocess.run(["xcrun", "--sdk", "macosx", "clang", "-arch", "arm64", *objects,
                        "-framework", "Foundation", "-o", cls.bin], check=True, timeout=90)

    def launch(self, enabled):
        env = dict(os.environ, SKYRIM_IOS_CPU_SAMPLE=str(int(enabled)), SKYRIM_IOS_CPU_SAMPLE_HZ="100")
        result = subprocess.run([self.bin, "on" if enabled else "off"], env=env,
                                text=True, capture_output=True, timeout=40)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.splitlines(), result.stderr.splitlines()

    def test_disabled(self):
        _, lines = self.launch(False)
        self.assertEqual([s for s in lines if s.startswith("IOS_CPU_")],
                         ["IOS_CPU_SAMPLER schema=1 enabled=0 hz=0"])

    def test_main_waits_and_present_thread_affinity(self):
        markers, lines = self.launch(True)
        self.assertIn("IOS_CPU_SAMPLER schema=1 enabled=1 hz=100", lines)
        main = int(next(s.split()[1] for s in markers if s.startswith("MAIN ")))
        expected = {}
        for s in (line for line in markers if line.startswith("EXPECT ")):
            _, role, a, b, thread = s.split()
            start, end, ordinal = map(int, (a, b, thread))
            self.assertNotEqual(ordinal, 0)
            self.assertEqual(ordinal == main, role == "main")
            expected[start, end] = role, ordinal
        self.assertEqual(len(expected), 6)
        self.assertEqual(sum(role == "worker" for role, _ in expected.values()), 3)

        # Find the main sampler ordinal in the independent running-only profile.
        # Anonymous performance ordinals were reserved before the sampler started.
        running = [ANALYZER["parse_window"](s.removeprefix("IOS_CPU_SAMPLE ")) for s in lines
                   if s.startswith("IOS_CPU_SAMPLE ")]
        mains = [stack for window in running for stack in window["stack_list"] if stack["main"]]
        self.assertTrue(any(s["frames"][0][0] < 32 for s in mains), "No app leaf from the busy main thread")
        self.assertEqual(len({s["thread"] for s in mains}), 1)
        sampler = mains[0]["thread"]
        self.assertNotEqual(sampler, main)

        analysis = ANALYZER["summarize"](lines)
        self.assertEqual(analysis["invalid_records"], 0)
        gaps = analysis.get("frame_gaps", {})
        self.assertEqual(gaps.get("invalid_records"), 0, lines)
        observed_roles = set()
        for report in gaps["reports"]:
            self.assertEqual(report["status"], "complete", report)
            key = report["start_ns"], report["end_ns"]
            # Also catches an incorrectly accepted exact 50 ms interval.
            self.assertIn(key, expected)
            role, ordinal = expected[key]
            self.assertEqual(report["main_thread"], main)
            self.assertEqual(report["present_thread"], ordinal)
            self.assertEqual(report["main_is_present"], role == "main")
            if report["observed"]["waiting"]:
                self.assertEqual(report["sampler_thread"], sampler)
                observed_roles.add(role)
        # Scheduling, queue contention and symbol availability vary. Three
        # attempts per role give the sampler time without fixing a sample count.
        self.assertEqual(observed_roles, {"main", "worker"}, gaps)


if __name__ == "__main__":
    unittest.main()
