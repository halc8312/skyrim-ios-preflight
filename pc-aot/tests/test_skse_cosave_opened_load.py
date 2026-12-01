"""Require the exact immutable input consumed by an authored load, including its VM return."""
import contextlib
import ctypes as C
import fcntl
import os
from pathlib import Path
import sqlite3
import stat
import sys
import tempfile
import time

import test_skse_cosave_bridge as br
import test_skse_cosave_generation as gen
import test_skse_cosave_snapshot as sn
import test_skse_cosave_history as hist


class OpenedLoadHarness(sn.DeferredHarness):
    def setUp(self):
        super().setUp()
        self.prepare = self.api.lib.skse_bridge_prepare_load_input
        self.prepare.argtypes = [br.PTR, br.P(br.Event), C.c_int, C.c_int, br.P(br.PTR),
                                 br.P(C.c_int), br.P(C.c_int)]
        self.prepare.restype = C.c_int
        self.finish = self.api.lib.skse_bridge_finish_load_input
        self.finish.argtypes = [br.P(br.PTR), br.P(br.Trace), br.P(br.Evidence), br.P(br.PTR),
                                br.P(C.c_size_t), br.P(C.c_int)]
        self.finish.restype = C.c_int
        self.discard = self.api.lib.skse_bridge_drop_load_input
        self.discard.argtypes, self.discard.restype = [br.PTR], None

    @contextlib.contextmanager
    def immutable_test_source(self):
        if hasattr(os, "memfd_create"):
            with self.sealed_input() as (source, _):
                yield source
        else:
            with self.ess.open("rb") as source:
                yield source

    def guest_load(self, source, *, n=10, flags=0, outcome=br.LOADED, before_vm=None, saved=None):
        action = self.action(n, br.LOAD, flags, outcome, source)
        if saved is not None:
            action.saved = saved
        token, view, reason, obs = br.PTR(), C.c_int(-1), C.c_int(-1), br.Observation()
        opened, errors = [], []

        @br.NOTICE
        def observe(_, event, in_vm):
            try:
                if in_vm:
                    if before_vm:
                        before_vm(action.ess_fd)
                    return
                result = self.prepare(self.bridge, event, source, self.scratch_fd, C.byref(token),
                                      C.byref(view), C.byref(reason))
                opened.append((result, reason.value))
                if result == br.OK:
                    # This authored loader consumes the supplied descriptor in guest_vm.
                    action.ess_fd = view.value
            except Exception as error:
                errors.append(error)

        self.assertEqual(self.api.fixture_host_observe_with_notice(self.host, C.byref(action), C.byref(obs),
                                                                   observe, None), 1)
        if view.value >= 0:
            os.close(view.value)  # The loader drops its input; the coordinator duplicated the consumed FD.
        if obs.base.ess_fd >= 0:
            self.addCleanup(os.close, obs.base.ess_fd)
        self.addCleanup(lambda: self.discard(token) if token else None)
        if errors:
            raise errors[0]
        self.assertEqual(len(opened), 1)
        return opened[0], token, obs

    def complete(self, token, obs, evidence=None):
        data, length, detail = br.PTR(1), C.c_size_t(12345), C.c_int(-1)
        owner = obs.base if evidence is None else evidence
        result = self.finish(C.byref(token), C.byref(obs.trace()), C.byref(owner), C.byref(data),
                             C.byref(length), C.byref(detail))
        self.assertFalse(token)
        if result != br.OK:
            self.assertEqual((data.value, length.value), (None, 0))
            return result, detail.value, None
        try:
            return result, detail.value, C.string_at(data, length.value)
        finally:
            self.native.free(data)


class NativeOpenedLoadTests(OpenedLoadHarness):
    def test_real_immutable_file_has_independent_cursor_and_one_verified_result(self):
        self.saved()
        with self.immutable_test_source() as source:
            source.seek(17)
            reads = []

            def consume(fd):
                if fd == source.fileno():
                    return  # The authored game continued using its source after a clone refusal.
                self.assertEqual(os.lseek(fd, 0, os.SEEK_CUR), 0)
                self.assertTrue(fcntl.fcntl(fd, fcntl.F_GETFD) & fcntl.FD_CLOEXEC)
                self.assertEqual(fcntl.fcntl(fd, fcntl.F_GETFL) & os.O_ACCMODE, os.O_RDONLY)
                if sys.platform == "darwin":
                    self.ess.write_bytes(b"authored overwrite during load")
                    self.ess.rename(self.root / "previous.ess")
                    self.ess.write_bytes(self.original)
                reads.append(os.read(fd, 7))

            hashes = self.deferred.hashes()
            start, token, obs = self.guest_load(source.fileno(), before_vm=consume)
            if start == (br.PAIR, gen.UNSUPPORTED) and not hasattr(os, "memfd_create"):
                self.skipTest("this filesystem cannot supply an immutable load input")
            self.assertEqual(start, (br.OK, gen.OK))
            self.assertEqual((reads, source.tell(), self.deferred.hashes()), ([self.original[:7]], 17, hashes))
            expected = gen.image(gen.section(gen.UID, [(11, 2, b"new state")]))
            self.assertEqual(self.complete(token, obs), (br.OK, gen.OK, expected))
            self.assertEqual(self.complete(token, obs), (br.STATE, gen.OK, None))
            self.assertEqual((source.tell(), self.deferred.hashes()), (17, hashes + 1))


class NamedOpenedLoadTests(OpenedLoadHarness):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(prefix="classic-load-clone-double-")
        cls.addClassCleanup(tmp.cleanup)
        implementation = Path(tmp.name) / "clone.c"
        implementation.write_text(sn.NAMED_FIXTURE)
        cls.extra_sources = (*br.BridgeHarness.extra_sources, gen.SOURCE / "copy_pair.c",
                             "-DSKSE_TEST_NAMED_CLONE", implementation)
        super().setUpClass()

    def open_readonly(self, directory):
        open_reader = self.api.lib.skse_bridge_open_readonly
        open_reader.argtypes, open_reader.restype = self.api.open.argtypes, self.api.open.restype
        reader, detail = br.PTR(), C.c_int(-1)
        status = open_reader(os.fsencode(directory), C.byref(self.running), C.byref(reader), C.byref(detail))
        if reader:
            self.addCleanup(self.api.close, reader)
        return status, detail.value, reader

    def test_named_copy_is_consumed_by_a_fresh_profile_and_restores_its_paired_records(self):
        donor_private = self.root / "donor-private"
        donor_private.mkdir(mode=0o700)
        donor_saves = self.root / "donor-saves"
        donor_saves.mkdir(mode=0o700)
        donor_file = donor_saves / self.ess.name
        donor_file.write_bytes(self.original)
        leaf = os.fsencode(donor_file.name)
        donor_scope = br.scope(launch=212, profile=2)
        status, detail, donor = self.api.open_at(donor_private, donor_scope)
        self.assertEqual((status, detail), (br.OK, gen.OK))
        self.addCleanup(self.api.close, donor)
        status, records = self.native.store(donor_private / "text-en-voice-en")
        self.assertEqual(status, gen.OK)
        self.addCleanup(self.native.close, records)

        root = os.open(self.root, os.O_RDONLY | os.O_DIRECTORY)
        self.addCleanup(os.close, root)
        source_dir = os.open(donor_saves, os.O_RDONLY | os.O_DIRECTORY)
        self.addCleanup(os.close, source_dir)
        detail = C.c_int(-1)
        requested = br.Event()
        expected = gen.image(gen.section(0, [(7, 1, b"catalogue")]), gen.section(gen.UID, [(23, 1, b"setting")]))
        with donor_file.open("rb") as source:
            status = self.api.bind_named_ess(donor, 1, source_dir, leaf, source.fileno(), C.byref(requested),
                                             C.byref(detail))
            self.assertEqual((status, detail.value), (br.OK, gen.OK))
            status, stage = self.native.stage(requested.saved, expected)
            self.assertEqual(status, gen.OK)
            self.addCleanup(self.native.discard, stage)
            generation = gen.Generation(requested.saved, source.fileno())
            self.assertEqual(self.native.commit(records, stage, C.byref(generation)), gen.OK)

        status, reason, donor_reader = self.api.open_at(donor_private, donor_scope, readonly=True)
        self.assertEqual((status, reason), (br.OK, gen.OK))
        self.addCleanup(self.api.close, donor_reader)
        callback = C.CFUNCTYPE(C.c_int, br.PTR, C.c_int, C.c_int, C.c_char_p, C.c_int)
        prepared = []

        @callback
        def prepare(_, directory, original, name, staged):
            result = self.api.prepare_copied_ess(donor_reader, directory, original, self.bridge, staged, name,
                                                 C.byref(detail))
            prepared.append((result, detail.value))
            return int(result != br.OK)

        copy = self.api.lib.skse_copy_named_save_prepared
        copy.argtypes = [C.c_int, C.c_char_p, C.c_char_p, C.c_char_p, callback, br.PTR, br.P(C.c_int)]
        copy.restype = C.c_int
        side = C.c_int(-1)
        result = copy(root, b"donor-saves", b"copy-saves", leaf, prepare, None, C.byref(side))
        self.assertEqual((result, side.value, prepared), (0, 0, [(br.OK, gen.OK)]))

        status, reason, destination_reader = self.open_readonly(self.private)
        self.assertEqual((status, reason), (br.OK, gen.OK))
        destination_dir = os.open(self.root / "copy-saves", os.O_RDONLY | os.O_DIRECTORY)
        self.addCleanup(os.close, destination_dir)
        load = self.api.lib.skse_bridge_prepare_named_load
        load.argtypes = [br.PTR, C.c_uint32, C.c_int, C.c_char_p, C.c_int, C.c_int, br.P(br.Event),
                         br.P(br.PTR), br.P(C.c_int), br.P(C.c_int)]
        load.restype = C.c_int
        named, token, view = br.Event(), br.PTR(), C.c_int(-1)
        self.addCleanup(lambda: self.discard(token) if token else None)
        with (self.root / "copy-saves" / donor_file.name).open("rb") as source:
            result = load(destination_reader, 1, destination_dir, leaf, source.fileno(), self.scratch_fd,
                          C.byref(named), C.byref(token), C.byref(view), C.byref(detail))
        self.assertEqual((result, detail.value), (br.OK, gen.OK))
        self.addCleanup(os.close, view.value)
        action = self.action(site=br.LOAD, fd=view.value)
        action.saved = named.saved
        observed = self.observe(action)
        self.assertEqual(observed.requested.ticket, named.ticket)
        self.assertEqual(self.complete(token, observed), (br.OK, gen.OK, expected))
        self.assertEqual(donor_file.read_bytes(), self.original)

    def test_quicksave_handoff_before_and_after_first_publication(self):
        # Use the same SQLite-free capture, handoff and load-only bridge as the
        # runtime, withholding publication until after an actual guest load.
        class Published(C.Structure):
            _fields_ = [("mods", br.P(hist.Loaded)), ("mod_count", C.c_size_t),
                        ("uid", C.c_uint32), ("records", br.P(gen.Record)), ("count", C.c_size_t)]

        lib = self.api.lib
        def bind(name, args, result):
            fn = getattr(lib, name)
            fn.argtypes, fn.restype = args, result
            return fn

        create = bind("skse_save_handoff_create", [br.P(br.Scope), C.c_int], br.PTR)
        destroy = bind("skse_save_handoff_destroy", [br.PTR], None)
        expect = bind("skse_save_handoff_expect", [br.PTR, C.c_int, C.c_char_p, C.c_int], None)
        track = bind("skse_save_handoff_track", [br.PTR, br.PTR], C.c_int)
        finish = bind("skse_save_handoff_finish", [br.PTR, br.PTR, C.c_bool], None)
        open_load = bind("skse_bridge_open_load",
                         [C.c_char_p, br.P(br.Scope), br.PTR, br.P(br.PTR), br.P(C.c_int)], C.c_int)
        defer = bind("skse_bridge_defer_published_save",
                     [br.P(br.Scope), C.c_int, br.P(br.Trace), C.c_uint32, C.c_int, C.c_char_p,
                      C.c_int, C.c_int, br.P(Published), br.P(br.PTR), br.P(C.c_int)], C.c_int)

        root = self.root / "new-store"
        store_path = root / "text-en-voice-en"
        store_path.mkdir(parents=True)
        store = os.open(store_path, os.O_RDONLY | os.O_DIRECTORY)
        saves = os.open(self.root, os.O_RDONLY | os.O_DIRECTORY)
        self.addCleanup(os.close, store)
        self.addCleanup(os.close, saves)
        journal = create(C.byref(self.running), store)
        self.assertTrue(journal)
        self.addCleanup(destroy, journal)
        reader, detail = br.PTR(), C.c_int(-1)
        for run, path in [(br.scope(profile=2), root), (self.running, self.private)]:
            self.assertEqual(open_load(os.fsencode(path), C.byref(run), journal,
                                       C.byref(reader), C.byref(detail)), br.SCOPE)
            self.assertFalse(reader)
        self.assertEqual(open_load(os.fsencode(root), C.byref(self.running), journal,
                                   C.byref(reader), C.byref(detail)), br.OK)
        self.addCleanup(self.api.close, reader)
        self.bridge = reader

        def capture(leaf, source, value):
            expect(journal, saves, leaf, source)
            observation = self.observe(self.action(fd=source))
            event = br.Event()
            self.assertEqual(self.api.bind_named_ess(reader, 1, saves, leaf, source, C.byref(event),
                                                     C.byref(detail)), br.OK)
            owner = hist.Loaded(b"Skyrim.esm", 10, 0, 0)
            blob = C.create_string_buffer(value)
            row = gen.Record(11, 2, len(value), C.cast(blob, br.PTR))
            content = Published(C.pointer(owner), 1, gen.UID, C.pointer(row), 1)
            job = br.PTR()
            self.assertEqual(defer(C.byref(self.running), store, C.byref(observation.trace()),
                                   observation.requested.ticket, saves, leaf, source, self.scratch_fd,
                                   C.byref(content), C.byref(job), C.byref(detail)), br.OK)
            self.addCleanup(self.deferred.drop, job)
            self.assertEqual(track(journal, job), gen.OK)
            return job, event.saved

        job, key = capture(os.fsencode(self.ess.name), self.fd, b"quicksave-lantern-111")
        second_file = self.root / "Slot2.ess"
        second_file.write_bytes(b"a different base")
        with second_file.open("rb") as second:
            second_job, second_key = capture(b"Slot2.ess", second.fileno(), b"slot-two-222")
            def load(fd, identity, **opts):
                start, token, obs = self.guest_load(fd, saved=identity, **opts)
                self.assertEqual(start, (br.OK, gen.OK))
                return self.complete(token, obs)

            rc, reason, first_image = load(self.fd, key)
            self.assertEqual((rc, reason), (br.OK, gen.OK))
            self.assertIn(b"quicksave-lantern-111", first_image)
            self.assertIn(b"slot-two-222", load(second.fileno(), second_key)[2])
            self.assertEqual(load(self.fd, second_key), (br.PAIR, gen.WRONG, None))
            self.assertEqual(load(self.fd, gen.key(7)), (br.PAIR, gen.MISSING, None))
            self.assertEqual(load(self.fd, key, flags=br.NO_REVERT), (br.TRACE, gen.OK, None))
            self.assertEqual(list(store_path.iterdir()), [])

            # The writer has created the first empty SQLite file, but has
            # not yet initialized its header or schema.
            database = store_path / "classic-generations.sqlite3"
            database.touch()
            self.assertEqual(load(self.fd, key), (br.OK, gen.OK, first_image))
            database.unlink()

            # Failed admission (including queue-full) keeps the exact key
            # unresolved. Ten independent failures must not affect a vanilla
            # slot. A real retry will clear the matched failure.
            for n in range(10):
                refused = self.root / f"Refused{n}.ess"
                refused.write_bytes(b"no durable records")
                with refused.open("rb") as source:
                    leaf = os.fsencode(refused.name)
                    expect(journal, saves, leaf, source.fileno())
                    bound = br.Event()
                    self.assertEqual(self.api.bind_named_ess(reader, 1, saves, leaf, source.fileno(),
                                                             C.byref(bound), C.byref(detail)), br.OK)
                    self.assertEqual(load(source.fileno(), bound.saved), (br.PAIR, gen.STORAGE, None))
            self.assertEqual(load(self.fd, gen.key(97)), (br.PAIR, gen.MISSING, None))

            # The same reader predates the very first database file. The
            # worker commits between input-open and completion.
            start, token, obs = self.guest_load(self.fd, saved=key)
            self.assertEqual(start, (br.OK, gen.OK))
            rc, reason, worker = self.api.open_at(root, self.running)
            self.assertEqual((rc, reason), (br.OK, gen.OK))
            self.addCleanup(self.api.close, worker)
            self.assertEqual(self.deferred.publish(worker, job), (br.OK, gen.OK))
            finish(journal, job, True)
            self.assertEqual(self.complete(token, obs), (br.OK, gen.OK, first_image))
            finish(journal, second_job, False)
            self.assertEqual(load(second.fileno(), second_key), (br.PAIR, gen.STORAGE, None))
            self.assertEqual(load(self.fd, key), (br.OK, gen.OK, first_image))
            conflict, same_key = capture(os.fsencode(self.ess.name), self.fd, b"conflicting payload")
            self.assertEqual(load(self.fd, same_key), (br.OK, gen.OK, first_image))
            self.assertEqual(self.deferred.publish(worker, conflict), (br.PAIR, gen.CONFLICT))
            finish(journal, conflict, False)
            self.assertEqual(load(self.fd, same_key), (br.OK, gen.OK, first_image))
            retry, _ = capture(b"Slot2.ess", second.fileno(), b"second retry succeeded")
            self.assertEqual(self.deferred.publish(worker, retry), (br.OK, gen.OK))
            finish(journal, retry, True)
            self.assertIn(b"second retry succeeded", load(second.fileno(), second_key)[2])

    def test_empty_readonly_store_only_reports_missing_after_authenticated_read(self):
        private = self.root / "readonly-empty"
        directory = private / "text-en-voice-en"
        directory.mkdir(parents=True)
        status, detail, self.bridge = self.open_readonly(private)
        self.assertEqual((status, detail, bool(self.bridge)), (br.OK, gen.OK, True))
        rc, detail, pending, _ = self.api.stage(self.host, self.bridge, self.action(), b"write forbidden")
        self.assertEqual((rc, detail, bool(pending)), (br.STATE, gen.OK, False))
        start, token, obs = self.guest_load(self.fd, flags=br.NO_REVERT)
        self.assertEqual(start, (br.OK, gen.OK))
        self.assertEqual(self.complete(token, obs), (br.TRACE, gen.OK, None))
        _, token, obs = self.guest_load(self.fd)
        os.dup2(self.fd, obs.base.ess_fd)
        self.assertEqual(self.complete(token, obs), (br.PAIR, gen.WRONG, None))
        _, token, obs = self.guest_load(self.fd)
        self.assertEqual(self.complete(token, obs), (br.PAIR, gen.MISSING, None))
        self.assertEqual(list(directory.iterdir()), [])

    def test_readonly_existing_db_has_no_writes_and_returns_busy_immediately(self):
        self.saved()
        directory = self.private / "text-en-voice-en"
        database = directory / self.db.name
        before = (database.read_bytes(), database.stat().st_mtime_ns)
        status, detail, self.bridge = self.open_readonly(self.private)
        self.assertEqual((status, detail, bool(self.bridge)), (br.OK, gen.OK, True))
        start, token, obs = self.guest_load(self.fd)
        self.assertEqual(start, (br.OK, gen.OK))
        self.assertEqual(self.complete(token, obs),
                         (br.OK, gen.OK, gen.image(gen.section(gen.UID, [(11, 2, b"new state")]))))
        with contextlib.closing(sqlite3.connect(database, timeout=0)) as lock:
            lock.execute("BEGIN EXCLUSIVE")
            started = time.monotonic()
            status, detail, blocked = self.open_readonly(self.private)
            self.assertLess(time.monotonic() - started, 1.5)
            self.assertEqual((status, detail, bool(blocked)), (br.PAIR, gen.BUSY, False))
            _, token, obs = self.guest_load(self.fd)
            self.assertEqual(self.complete(token, obs), (br.PAIR, gen.BUSY, None))
        self.assertEqual((database.read_bytes(), database.stat().st_mtime_ns), before)
        self.assertEqual(list(directory.iterdir()), [database])

    def test_readonly_open_rejects_corrupt_linked_and_wal_stores(self):
        private = self.root / "readonly-unsafe"
        directory = private / "text-en-voice-en"
        directory.mkdir(parents=True)
        database = directory / self.db.name

        def rejected(detail):
            rc, outcome, bridge = self.open_readonly(private)
            self.assertEqual((rc, outcome, bool(bridge)), (br.PAIR, detail, False))

        database.write_bytes(b"damaged original")
        rejected(gen.DAMAGED)
        self.assertEqual(database.read_bytes(), b"damaged original")
        database.unlink()
        database.symlink_to(self.db)
        rejected(gen.STORAGE)
        database.unlink()
        os.link(self.db, database)
        rejected(gen.STORAGE)
        database.unlink()
        database.write_bytes(self.db.read_bytes())
        with contextlib.closing(sqlite3.connect(database)) as connection:
            self.assertEqual(connection.execute("PRAGMA journal_mode=WAL").fetchone(), ("wal",))
        self.assertEqual(list(directory.iterdir()), [database])
        rejected(gen.UNSUPPORTED)
        self.assertEqual(list(directory.iterdir()), [database])

    def test_readonly_open_requires_provisioned_unlinked_language_directory(self):
        private = self.root / "readonly-missing-directory"
        private.mkdir()
        rc, _, reader = self.open_readonly(private)
        self.assertEqual((rc, bool(reader), list(private.iterdir())), (br.IO, False, []))
        language = private / "text-en-voice-en"
        language.symlink_to(self.private / language.name, target_is_directory=True)
        rc, _, reader = self.open_readonly(private)
        self.assertEqual((rc, bool(reader)), (br.IO, False))

    def test_guest_read_is_stable_while_original_is_overwritten_and_path_replaced(self):
        self.saved()
        hashes = self.deferred.hashes()
        reads = []

        def rewrite(fd):
            self.ess.write_bytes(b"other" * 100)
            self.ess.rename(self.root / "retired.ess")
            self.ess.write_bytes(self.original)  # Same filename and bytes as the saved generation.
            reads.append(os.pread(fd, len(self.original) + 1, 0))

        start, token, obs = self.guest_load(self.fd, before_vm=rewrite)
        self.assertEqual((start, reads), ((br.OK, gen.OK), [self.original]))
        self.assertEqual(self.complete(token, obs),
                         (br.OK, gen.OK, gen.image(gen.section(gen.UID, [(11, 2, b"new state")]))))
        self.assertEqual(self.deferred.hashes(), hashes + 1)
        self.assertEqual(list(self.scratch.iterdir()), [])

    def test_identical_reopened_path_at_the_same_fd_number_does_not_attest_the_guest_input(self):
        self.saved()
        start, token, obs = self.guest_load(self.fd)
        self.assertEqual(start, (br.OK, gen.OK))
        held = os.fstat(obs.base.ess_fd)
        os.dup2(self.fd, obs.base.ess_fd)
        self.assertNotEqual((held.st_dev, held.st_ino), (os.fstat(self.fd).st_dev, os.fstat(self.fd).st_ino))
        # The older bridge trusts the coordinator's late FD and sees identical bytes.
        self.assertEqual(self.api.restore(self.bridge, obs), (br.OK, gen.OK, [b"new state"]))
        hashes = self.deferred.hashes()
        self.assertEqual(self.complete(token, obs), (br.PAIR, gen.WRONG, None))
        self.assertEqual(self.deferred.hashes(), hashes)

    def test_changed_open_input_rejected_even_with_matching_descriptor_and_bytes(self):
        self.saved()
        hashes = self.deferred.hashes()
        start, token, obs = self.guest_load(self.fd)
        self.assertEqual(start, (br.OK, gen.OK))
        mode = stat.S_IMODE(os.fstat(obs.base.ess_fd).st_mode)
        os.fchmod(obs.base.ess_fd, mode ^ stat.S_IXUSR)
        self.assertEqual(self.complete(token, obs), (br.PAIR, gen.CHANGED, None))
        self.assertEqual(self.deferred.hashes(), hashes)

    def test_terminal_failure_cannot_be_retried_with_a_later_positive_hint(self):
        self.saved()
        hashes = self.deferred.hashes()
        for flags, outcome, expected in ((br.VM_FAIL, br.LOADED, br.REJECTED),
                                         (br.SLOT_FAIL, br.LOADED, br.REJECTED),
                                         (br.NO_REVERT, br.LOADED, br.TRACE),
                                         (0, br.FAILED, br.REJECTED), (0, br.NONE, br.NEEDS_BASE)):
            with self.subTest(flags=flags, outcome=outcome):
                start, token, obs = self.guest_load(self.fd, flags=flags, outcome=outcome)
                self.assertEqual(start, (br.OK, gen.OK))
                self.assertEqual(self.complete(token, obs), (expected, gen.OK, None))
                self.assertEqual(self.complete(token, obs), (br.STATE, gen.OK, None))
        self.assertEqual(self.deferred.hashes(), hashes)

    def test_other_transaction_missing_generation_and_wrong_digest_return_no_image(self):
        self.saved()
        _, one, first = self.guest_load(self.fd)
        _, two, second = self.guest_load(self.fd)
        hashes = self.deferred.hashes()
        self.assertEqual(self.complete(one, first, second.base), (br.EVENT, gen.OK, None))
        self.assertEqual(self.complete(two, second, first.base), (br.EVENT, gen.OK, None))
        _, missing, obs = self.guest_load(self.fd, n=55)
        self.assertEqual(self.complete(missing, obs), (br.PAIR, gen.MISSING, None))
        self.assertEqual(self.deferred.hashes(), hashes)
        self.ess.write_bytes(b"another completed base")
        _, wrong, obs = self.guest_load(self.fd)
        self.assertEqual(self.complete(wrong, obs), (br.PAIR, gen.WRONG, None))
        self.assertEqual(self.deferred.hashes(), hashes + 1)

    def test_capture_refusal_leaves_loader_and_existing_scratch_file_alone(self):
        self.saved()
        reserved = self.scratch / "base.clone"
        reserved.write_bytes(b"keep")
        hashes = self.deferred.hashes()
        read = []
        start, token, obs = self.guest_load(self.fd, before_vm=lambda fd: read.append(os.pread(fd, 3, 0)))
        self.assertEqual((start, bool(token), read), ((br.PAIR, gen.CONFLICT), False, [self.original[:3]]))
        self.assertEqual(self.complete(token, obs), (br.STATE, gen.OK, None))
        self.assertEqual((reserved.read_bytes(), self.ess.read_bytes(), self.deferred.hashes()),
                         (b"keep", self.original, hashes))
