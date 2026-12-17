"""Deterministic publication lock, visible-artifact and terminal resource regressions."""

import argparse
import concurrent.futures
import functools
import json
import os
import queue
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

import psutil
from engrave_mcp_testing.paths import REPO_ROOT
from engrave_mcp_testing.process_client import export_args


class Host:
    def __init__(self, a, out, env=None, drain=True, regular=False, bufsize=0):
        self.out = out
        out.mkdir(parents=True)
        self.regular = open(out / "regular-stderr.log", "wb") if regular else None
        self.p = subprocess.Popen(
            [str(a.binary.resolve()), "--resources", str(a.resources.resolve())],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=self.regular or subprocess.PIPE,
            env=dict(os.environ, **(env or {})),
            bufsize=bufsize,
        )
        self.lines = queue.Queue()
        self.log = bytearray()
        if drain and not regular:

            def read_log():
                while data := self.p.stderr.readline():
                    self.log.extend(data)

            self.reader = threading.Thread(target=read_log, daemon=True)
            self.reader.start()
        self.send(
            "initialize",
            dict(
                protocolVersion="2025-11-25",
                capabilities={},
                clientInfo=dict(name="terminal-contract", version="1"),
            ),
            1,
        )
        assert self.read()["id"] == 1
        self.send("notifications/initialized", {})
        self.send(
            "tools/call",
            dict(
                name="score_open",
                arguments=dict(path=str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx")),
            ),
            2,
        )
        self.doc = self.read()["result"]["structuredContent"]["document"]

    def send(self, method, params, ident=None):
        value = dict(jsonrpc="2.0", method=method, params=params)
        if ident is not None:
            value["id"] = ident
        self.p.stdin.write((json.dumps(value) + "\n").encode())
        self.p.stdin.flush()

    def read(self):
        q = queue.Queue()
        threading.Thread(target=lambda: q.put(self.p.stdout.readline()), daemon=True).start()
        return json.loads(q.get(timeout=20))

    def wait(self, predicate, label):
        end = time.monotonic() + 20
        while not predicate():
            assert self.p.poll() is None, (label, self.p.returncode, bytes(self.log))
            assert time.monotonic() < end, (label, bytes(self.log))
            time.sleep(0.005)

    def marker(self, label):
        self.wait(lambda: label.encode() in self.log, label)

    def pages(self):
        self.send(
            "tools/call",
            dict(name="score_read", arguments=dict(document=self.doc, mode="outline", include_ids=True)),
            3,
        )
        measure = self.read()["result"]["structuredContent"]["outline"]["measures"][0]["id"]
        self.send(
            "tools/call",
            dict(
                name="score_edit",
                arguments=dict(
                    document=self.doc,
                    ops=[
                        dict(
                            op="set_break",
                            measure=measure,
                            kind="page",
                            on=True,
                        )
                    ],
                ),
            ),
            4,
        )
        assert self.read()["result"]["structuredContent"]["ok"]
        pages = self.out / "pages"
        pages.mkdir()
        return pages

    def export(self, pages, ident=30, modern=False):
        params = dict(name="score_export", arguments=export_args(self.doc, "svg", pages, True))
        if modern:
            params["_meta"] = {
                "io.modelcontextprotocol/protocolVersion": "2026-07-28",
                "io.modelcontextprotocol/clientCapabilities": {},
            }
        self.send("tools/call", params, ident)

    def close(self):
        if self.p.poll() is None:
            self.p.stdin.close()
            try:
                assert self.p.wait(timeout=10) == 0
            finally:
                if self.p.poll() is None:
                    self.p.kill()
                    self.p.wait()
        if hasattr(self, "reader"):
            self.reader.join(timeout=2)
        elif self.regular:
            self.regular.close()
        else:
            self.log.extend(self.p.stderr.read())
        (self.out / "stderr.log").write_bytes(self.log)
        self.p.stdout.close()
        if self.p.stderr:
            self.p.stderr.close()


def artifact_fault(a, after=None, partial=False, wrapper=False, boundary=None, modern=False):
    env = {}
    if after:
        env["ENGRAVE_MCP_TEST_THROW_AFTER_RENAME"] = str(after)
    if wrapper:
        env["ENGRAVE_MCP_TEST_THROW_WRAPPER"] = "1"
    if boundary:
        env["ENGRAVE_MCP_TEST_THROW_" + boundary] = "1"
    # A control-heavy id needs six wire bytes per character. Exercise the actual
    # id budget on the pre-reserved, post-rename fallback path.
    ident = "\x01" * (96 * 1024) if modern else 30
    h = Host(a, a.output / f"fault-{after}-{partial}-{wrapper}-{boundary}-{int(modern)}", env, bufsize=65536)
    try:
        pages = h.pages()
        if partial:
            (pages / "page-0002.svg").mkdir()
        h.export(pages, ident=ident, modern=modern)
        response = h.read()
        assert response["id"] == ident
        envelope = response["result"]
        if modern:
            assert envelope["resultType"] == "complete", envelope
            assert envelope["_meta"]["io.modelcontextprotocol/serverInfo"]["name"] == "engrave-mcp", envelope
        result = envelope["structuredContent"]
        assert result["error"]["code"] == ("Io" if after and not boundary else "EngineFailure"), result
        visible = sorted(p.as_posix() for p in pages.glob("*.svg") if p.is_file())
        assert visible == sorted(result["error"]["published_artifacts"]) and visible, result
        assert len(visible) == (after if after else (1 if partial else 2))
        assert not list(pages.glob(".engrave-stage-*"))
        return dict(after=after, partial=partial, wrapper=wrapper, modern=modern, visible=visible)
    finally:
        h.close()


def barrier(a, dead, report=True):
    out = a.output / f"barrier-{dead}-{report}"
    release = out / "release"
    h = Host(a, out, dict(ENGRAVE_MCP_TEST_WRITE_BARRIER=str(release)))
    try:
        pages = h.pages()
        queued = out / "queued"
        queued.mkdir()
        Path(str(release) + ".arm").touch()
        if report:
            h.export(pages)
        else:
            h.send("tools/list", {}, 10)
        h.marker("WRITE_REGISTERED")
        enqueued = h.log.count(b"OWNER_ENQUEUED")
        h.export(queued, 31)
        h.wait(lambda: h.log.count(b"OWNER_ENQUEUED") > enqueued, "queued owner admitted")
        if not dead:
            h.send("notifications/cancelled", dict(requestId=31))
        h.send("tools/list", {}, 12)
        # When report=True the owner thread is busy on export 30; when report=False
        # writer_loop holds only stdout_mutex so export 31 may stage on the owner
        # thread while still blocked before publishing any visible artifact.
        if report:
            assert not list(queued.iterdir())
        else:
            assert not list(queued.glob("*.svg"))
        if dead:
            h.p.stdout.close()
        release.touch()
        if dead:
            assert h.p.wait(timeout=5) == 74
            h.reader.join(timeout=2)
            assert b"exit 74" in h.log, bytes(h.log)
            assert not list(queued.iterdir())
            assert not list(out.rglob(".engrave-stage-*"))
        else:
            seen = {}
            while not {30, 12} <= seen.keys():
                r = h.read()
                seen[r["id"]] = r
            assert seen[30]["result"]["structuredContent"]["ok"]
            assert 31 not in seen
        return dict(dead=dead, report=report, exit=h.p.returncode)
    finally:
        h.close()


def watchdog_barrier(a):
    out = a.output / "watchdog-barrier"
    release = out / "release"
    h = Host(
        a,
        out,
        dict(
            ENGRAVE_MCP_TEST_WRITE_BARRIER=str(release),
            ENGRAVE_MCP_TEST_NONCOOPERATIVE_MS="60000",
            ENGRAVE_MCP_TEST_OWNER_UNTIL_WRITE_FAILURE="1",
            # The held report write keeps the lock busy, so a short settle still
            # reaches WATCHDOG_LOCK_WAITING.
            ENGRAVE_MCP_TEST_WATCHDOG_MS="150",
            ENGRAVE_MCP_TEST_WATCHDOG_SETTLE_MS="30",
        ),
    )
    try:
        pages = out / ".test-live-noncooperative"
        pages.mkdir()
        h.export(pages)
        h.marker("LIVE_NONCOOPERATIVE")
        Path(str(release) + ".arm").touch()
        h.send("tools/list", {}, 10)
        h.marker("WRITE_REGISTERED")
        h.send("notifications/cancelled", dict(requestId=30))
        h.marker("WATCHDOG_CLAIMED")
        h.marker("WATCHDOG_LOCK_WAITING")
        assert h.p.poll() is None
        h.p.stdout.close()
        release.touch()
        assert h.p.wait(timeout=5) == 74
        assert not list(out.rglob(".engrave-stage-*"))
        return dict(watchdog_barrier=True, exit=74)
    finally:
        h.close()


def diagnostic_cycles(a):
    h = Host(
        a,
        a.output / "diagnostics",
        dict(ENGRAVE_MCP_TEST_FAIL_CLEANUP="1"),
        drain=False,
    )
    try:
        if os.name == "posix":
            import fcntl

            fcntl.fcntl(h.p.stderr, fcntl.F_SETPIPE_SZ, 4096)
        pages = h.out / ("p" * 90)
        pages.mkdir()
        proc = psutil.Process(h.p.pid)
        base = proc.num_threads()
        samples = []
        for i in range(80):
            args = {
                "document": h.doc,
                "format": "svg",
                "path": str(pages),
                "options": {"first_page": 1000, "last_page": 1000},
            }
            h.send("tools/call", dict(name="score_export", arguments=args), i + 100)
            result = h.read()["result"]["structuredContent"]
            assert result["error"]["code"] == "InvalidArgument", result
            samples.append(proc.num_threads())
        if os.name == "posix":
            import array
            import termios

            pending = array.array("i", [0])
            fcntl.ioctl(h.p.stderr, termios.FIONREAD, pending)
            capacity = fcntl.fcntl(h.p.stderr, fcntl.F_GETPIPE_SZ)
            assert pending[0] > capacity - 1024, (pending[0], capacity)
        assert max(samples) <= base, (base, samples)
        assert len(list(pages.glob(".engrave-stage-*"))) == 80
        h.p.stdout.close()
        h.send("tools/list", {}, 999)
        assert h.p.wait(timeout=5) == 74
        return dict(
            cycles=80,
            base_threads=base,
            max_threads=max(samples),
            exit=74,
            pipe_bytes=pending[0] if os.name == "posix" else None,
            pipe_capacity=capacity if os.name == "posix" else None,
        )
    finally:
        h.close()


def after_closing(a, timeout=False):
    out = a.output / f"after-closing-{timeout}"
    release = out / "release"
    h = Host(
        a,
        out,
        dict(
            ENGRAVE_MCP_TEST_CLOSING_BARRIER=str(release),
            ENGRAVE_MCP_TEST_NONCOOPERATIVE_MS="60000",
        ),
    )
    try:
        queued = out / "queued"
        queued.mkdir()
        if timeout:
            blocked = out / ".test-live-noncooperative"
            blocked.mkdir()
            h.export(blocked, 20)
            h.marker("LIVE_NONCOOPERATIVE")
            h.export(queued, 21)
        h.p.stdout.close()
        h.send("tools/list", {}, 10)
        h.marker("CLOSING_REGISTERED")
        h.export(queued, 22)
        h.marker("ADMISSION_REFUSED_CLOSING")
        start = time.monotonic()
        release.touch()
        assert h.p.wait(timeout=2) == 74
        elapsed = time.monotonic() - start
        assert elapsed < 1.5, elapsed
        if timeout:
            assert elapsed >= 0.45, elapsed
        h.reader.join(timeout=2)
        assert not list(queued.iterdir())
        if timeout:
            assert b"cleanup timed out; staging may remain" in h.log, bytes(h.log)
            assert list(blocked.glob(".engrave-stage-*"))
        else:
            assert not list(out.rglob(".engrave-stage-*"))
        return dict(after_closing=True, cleanup_timeout=timeout, exit=74, elapsed=elapsed)
    finally:
        h.close()


def after_report(a):
    h = Host(a, a.output / "after-report", dict(ENGRAVE_MCP_TEST_THROW_AFTER_REPORT="1"))
    try:
        h.export(h.pages())
        assert h.read()["result"]["structuredContent"]["ok"]
        h.send("tools/list", {}, 99)
        assert h.read()["id"] == 99  # a duplicate response would precede this
        return dict(after_report=True, responses=1)
    finally:
        h.close()


def refused_cleanup(a, watchdog=False):
    out = a.output / f"refused-cleanup-{watchdog}"
    admission, terminal, fence = out / "admit", out / "terminal", out / "watchdog"
    env = dict(
        ENGRAVE_MCP_TEST_ADMISSION_BARRIER=str(admission),
        ENGRAVE_MCP_TEST_CLOSING_BARRIER=str(terminal),
        ENGRAVE_MCP_TEST_CLEANUP_BARRIER=str(out / "never-release"),
    )
    if watchdog:
        # The barrier holds the watchdog's lock attempt until cleanup is blocked;
        # a short settle delay alone could exit before CLEANUP_BLOCKED.
        env.update(
            ENGRAVE_MCP_TEST_WATCHDOG_MS="150",
            ENGRAVE_MCP_TEST_WATCHDOG_BARRIER=str(fence),
        )
    h = Host(a, out, env)
    try:
        pages = h.pages()
        h.export(pages)
        h.marker("PUBLICATION_READY")
        if watchdog:
            h.send("notifications/cancelled", dict(requestId=30))
            h.marker("WATCHDOG_CLAIMED")
            admission.touch()
            h.marker("CLEANUP_BLOCKED")
            # The watchdog must acquire the fence despite blocked cleanup.
            fence.touch()
            assert h.p.wait(timeout=2) == 70
        else:
            queued = out / "queued"
            queued.mkdir()
            enqueued = h.log.count(b"OWNER_ENQUEUED")
            h.export(queued, 31)
            h.wait(
                lambda: h.log.count(b"OWNER_ENQUEUED") > enqueued,
                "queued owner admitted",
            )
            h.p.stdout.close()
            h.send("tools/list", {}, 90)
            h.marker("CLOSING_REGISTERED")
            admission.touch()
            h.marker("CLEANUP_BLOCKED")
            start = time.monotonic()
            terminal.touch()
            assert h.p.wait(timeout=2) == 74
            elapsed = time.monotonic() - start
            assert 0.45 <= elapsed < 1.5, elapsed
            assert not list(queued.iterdir())
        assert list(pages.glob(".engrave-stage-*"))
        assert not list(pages.glob("*.svg"))
        return dict(
            refused_cleanup=True,
            watchdog=watchdog,
            exit=h.p.returncode,
            elapsed=elapsed if not watchdog else None,
        )
    finally:
        h.close()


def regular_diagnostic(a):
    if os.name != "posix":
        return dict(regular_stderr="POSIX only")
    # Interpose the exact POSIX write used by terminal_diagnostic: any stderr
    # write would stall for a minute. Validate the shim before testing the host.
    probe = a.output / "diagnostic-probe"
    probe.mkdir()
    source = probe / "stall.c"
    library = probe / "stall.so"
    gate = probe / "stall.gate"
    source.write_text(
        "#define _GNU_SOURCE\n#include <unistd.h>\n#include <dlfcn.h>\n"
        "ssize_t write(int fd,const void* p,size_t n) {\n"
        f'if(fd==2 && access("{gate.as_posix()}", F_OK)==0) sleep(60);\n'
        'return ((ssize_t(*)(int,const void*,size_t))dlsym(RTLD_NEXT,"write"))(fd,p,n); }\n'
    )
    subprocess.run(
        [
            shutil.which("cc"),
            "-shared",
            "-fPIC",
            str(source),
            "-o",
            str(library),
            "-ldl",
        ],
        check=True,
    )
    env = dict(os.environ, LD_PRELOAD=str(library))
    gate.write_text("armed")
    with open(probe / "probe.log", "wb") as dest:
        try:
            subprocess.run(
                [sys.executable, "-c", 'import os; os.write(2,b"blocked")'],
                env=env,
                stderr=dest,
                timeout=0.25,
                check=True,
            )
            raise AssertionError("stderr write shim did not stall")
        except subprocess.TimeoutExpired:
            pass
    gate.unlink()
    h = Host(a, a.output / "regular-stderr", dict(LD_PRELOAD=str(library)), regular=True)
    try:
        initial = (h.out / "regular-stderr.log").stat().st_size
        gate.write_text("armed")
        h.p.stdout.close()
        start = time.monotonic()
        h.send("tools/list", {}, 90)
        assert h.p.wait(timeout=2) == 74
        elapsed = time.monotonic() - start
        assert elapsed < 1.5, elapsed
        assert (h.out / "regular-stderr.log").stat().st_size == initial
        return dict(regular_stderr="skipped", exit=74, elapsed=elapsed)
    finally:
        gate.unlink(missing_ok=True)
        h.close()


def modern_cancel_before_admission(a):
    out = a.output / "modern-cancel-admission"
    admission = out / "admit"
    h = Host(a, out, dict(ENGRAVE_MCP_TEST_ADMISSION_BARRIER=str(admission)))
    try:
        pages = h.pages()
        h.export(pages, ident=30, modern=True)
        h.marker("PUBLICATION_READY")
        h.send("notifications/cancelled", dict(requestId=30))
        h.marker("CANCEL_HANDLED")
        admission.write_text("go")
        h.send(
            "tools/call",
            dict(
                _meta={
                    "io.modelcontextprotocol/protocolVersion": "2026-07-28",
                    "io.modelcontextprotocol/clientCapabilities": {},
                },
                name="score_read",
                arguments=dict(document=h.doc, mode="outline"),
            ),
            31,
        )
        reply = h.read()
        assert reply["id"] == 31 and reply["result"]["resultType"] == "complete", reply
        assert reply["result"]["structuredContent"]["ok"], reply
        h.p.stdin.close()
        assert h.p.wait(timeout=10) == 0
        assert h.p.stdout.read() == b""
        assert not list(pages.glob("*.svg"))
        assert not list(pages.glob(".engrave-stage-*"))
        return dict(modern_cancel_before_admission=True)
    finally:
        h.close()


def writer_backpressure_owner_progress(a):
    """Owner dispatch and execution continue while writer_loop is stalled on stdout."""
    out = a.output / "writer-backpressure-owner"
    release = out / "release"
    h = Host(a, out, dict(ENGRAVE_MCP_TEST_WRITE_BARRIER=str(release)))
    try:
        h.send(
            "tools/call",
            dict(name="score_read", arguments=dict(document=h.doc, mode="outline", include_ids=True)),
            3,
        )
        outline = h.read()["result"]["structuredContent"]
        base_rev = int(outline["revision"])
        measure = outline["outline"]["measures"][0]["id"]
        pages = out / "pages"
        pages.mkdir()

        Path(str(release) + ".arm").touch()
        h.send("tools/list", {}, 10)
        h.marker("WRITE_REGISTERED")

        # score_export guards on base_rev + 1, so reaching PUBLICATION_LOCK_WAITING
        # proves score_edit already committed on the owner thread and score_export
        # rendered while writer_loop stayed blocked on stdout.
        h.send(
            "tools/call",
            dict(
                name="score_edit",
                arguments=dict(
                    document=h.doc,
                    expected_revision=str(base_rev),
                    ops=[dict(op="set_break", measure=measure, kind="page", on=True)],
                ),
            ),
            11,
        )
        h.send(
            "tools/call",
            dict(
                name="score_export",
                arguments=dict(
                    document=h.doc,
                    expected_revision=str(base_rev + 1),
                    format="svg",
                    path=str(pages),
                ),
            ),
            12,
        )
        h.marker("PUBLICATION_LOCK_WAITING")
        assert not list(pages.glob("*.svg")), list(pages.glob("*.svg"))

        release.touch()
        seen = {}
        while not {10, 11, 12} <= seen.keys():
            r = h.read()
            seen[r["id"]] = r
        assert seen[11]["result"]["structuredContent"]["ok"], seen[11]
        assert seen[11]["result"]["structuredContent"]["revision"] == str(base_rev + 1), seen[11]
        assert seen[12]["result"]["structuredContent"]["ok"], seen[12]
        published = list(pages.glob("*.svg"))
        assert len(published) >= 2, published
        assert not list(pages.glob(".engrave-stage-*"))
        return dict(writer_backpressure_owner_progress=True, published=len(published))
    finally:
        release.touch()
        h.close()


def dispatch_oom(a):
    out = a.output / "dispatch-oom"
    trigger = out / "fail-allocation"
    h = Host(a, out, dict(ENGRAVE_MCP_TEST_DISPATCH_OOM=str(trigger)))
    try:
        trigger.touch()
        h.send("tools/call", dict(name="score_read", arguments=dict(document=h.doc, mode="outline")), 8)
        response = h.read()
        assert response["id"] == 8
        error = response["result"]["structuredContent"]["error"]
        assert error["code"] == "EngineFailure" and error["message"] == "dispatch out of memory", error
        h.send("ping", {}, 8)
        assert h.read() == {"id": 8, "jsonrpc": "2.0", "result": {}}
        h.close()  # Requires graceful EOF with no remaining in-flight slot.
        assert b"DUPLICATE_TOOL_COMPLETION" not in h.log
        return dict(dispatch_oom=True)
    finally:
        if not h.p.stdout.closed:
            h.close()


def discarded_documents(a):
    out = a.output / "discarded-documents"
    arm, release, oversized = (out / name for name in ("arm", "release", "oversized"))
    h = Host(
        a,
        out,
        dict(
            ENGRAVE_MCP_TEST_DOCUMENT_ARM=str(arm),
            ENGRAVE_MCP_TEST_DOCUMENT_BARRIER=str(release),
            ENGRAVE_MCP_TEST_LARGE_DOCUMENT=str(oversized),
        ),
    )
    meta = {"io.modelcontextprotocol/protocolVersion": "2026-07-28", "io.modelcontextprotocol/clientCapabilities": {}}
    try:
        create = dict(name="score_create", arguments=dict(template_id="Treble_Clef"), _meta=meta)
        opened = dict(
            name="score_open",
            arguments=dict(path=str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx")),
            _meta=meta,
        )
        # Host() already holds one document. Leave exactly one slot for every handoff below.
        for ident in range(10, 24):
            h.send("tools/call", create, ident)
            assert h.read()["result"]["structuredContent"]["document"]
        for i, params in enumerate((create, opened)):
            arm.touch()
            release.unlink(missing_ok=True)
            h.send("tools/call", params, 30)
            h.wait(lambda: h.log.count(b"DOCUMENT_PUBLISHED") > i, "document published")
            h.send("notifications/cancelled", dict(requestId=30))
            h.wait(lambda: h.log.count(b"CANCEL_HANDLED") > i, "document cancellation")
            release.touch()
            # FIFO owner work fences the cancelled outcome. Its token must never appear on stdout.
            h.send("tools/call", dict(name="score_read", arguments=dict(document=h.doc, mode="outline")), 31)
            assert h.read()["id"] == 31
            with oversized.open("wb") as padding:
                padding.truncate(16 * 1024 * 1024)
            h.send("tools/call", params, 32)
            response = h.read()
            assert response["id"] == 32
            error = response["result"]["structuredContent"]["error"]
            assert error["code"] == "ResourceLimit" and "16 MiB" in error["message"], error
            oversized.unlink()
        h.send("tools/call", create, 33)
        assert h.read()["result"]["structuredContent"]["document"]
        return dict(discarded_documents=True)
    finally:
        release.touch()
        h.close()


def cancel_with_full_output(a):
    out = a.output / "cancel-with-full-output"
    writer, owner = out / "writer", out / "owner"
    padding = out / "document-padding"
    h = Host(
        a,
        out,
        dict(ENGRAVE_MCP_TEST_WRITE_BARRIER=str(writer), ENGRAVE_MCP_TEST_LARGE_DOCUMENT=str(padding)),
        bufsize=64 * 1024,
    )
    try:
        h.send("tools/call", dict(name="test_owner_sleep", arguments=dict(barrier=str(owner))), 5)
        h.send("tools/call", dict(name="score_close", arguments=dict(document=h.doc)), 6)
        with padding.open("wb") as data:
            data.truncate(10 * 1024 * 1024)
        for ident in (10, 11):
            h.send("tools/call", dict(name="score_create", arguments=dict(template_id="Treble_Clef")), ident)
        Path(str(writer) + ".arm").touch()
        h.send("ping", {}, 7)
        h.marker("WRITE_REGISTERED")
        # Nine 3.75 MiB replies hit the byte watermark well below the 256-message limit.
        ids = [str(i) + "x" * (3840 * 1024) for i in range(9)]
        for ident in ids:
            h.send("ping", {}, ident)
        h.send("ping", {}, 8)
        h.marker("INPUT_WAITING_FOR_OUTPUT")
        h.send("notifications/cancelled", dict(requestId=6))
        h.marker("CANCEL_HANDLED")
        owner.touch()
        # The first 10 MiB result fits. The next one would exceed 48 MiB.
        # Its reserved error reply and owner cleanup must complete with stdout still blocked.
        h.marker("DOCUMENT_DISCARDED")
        writer.touch()
        assert h.read()["id"] == 7
        for ident in ids:
            assert h.read()["id"] == ident
        assert h.read()["id"] == 5
        first = h.read()
        assert first["id"] == 10 and first["result"]["structuredContent"]["document"]
        second = h.read()
        assert second["id"] == 11
        error = second["result"]["structuredContent"]["error"]
        assert error["code"] == "ResourceLimit" and "output budget" in error["message"], error
        assert h.read()["id"] == 8
        h.send("tools/call", dict(name="score_read", arguments=dict(document=h.doc, mode="outline")), 9)
        assert h.read()["result"]["structuredContent"]["ok"]
        return dict(cancel_with_full_output=True)
    finally:
        writer.touch()
        owner.touch()
        h.close()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for k in ("binary", "resources", "output"):
        p.add_argument("--" + k, type=Path, required=True)
    a = p.parse_args()
    a.output = a.output.resolve()
    # Each case owns a distinct output directory and host process and passes
    # its environment to Popen, so cases are independent and can overlap.
    cases = [functools.partial(artifact_fault, a, after=i) for i in (1, 2)]
    cases += [functools.partial(artifact_fault, a, partial=partial, wrapper=True) for partial in (False, True)]
    cases += [functools.partial(artifact_fault, a, wrapper=True, modern=True)]
    cases += [functools.partial(modern_cancel_before_admission, a)]
    cases += [
        functools.partial(artifact_fault, a, after=1, boundary="ERROR_REPORT"),
        functools.partial(artifact_fault, a, boundary="DOCUMENT_CALLBACK"),
        functools.partial(after_report, a),
        functools.partial(dispatch_oom, a),
        functools.partial(discarded_documents, a),
        functools.partial(cancel_with_full_output, a),
    ]
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        results = list(pool.map(lambda case: case(), cases))

    # Process-exit deadlines require the other hosts to have finished.
    timed_cases = [
        functools.partial(barrier, a, dead, report) for dead, report in ((False, True), (True, True), (True, False))
    ]
    timed_cases += [
        functools.partial(writer_backpressure_owner_progress, a),
        functools.partial(refused_cleanup, a),
        functools.partial(refused_cleanup, a, True),
        functools.partial(regular_diagnostic, a),
        functools.partial(watchdog_barrier, a),
        functools.partial(diagnostic_cycles, a),
        functools.partial(after_closing, a),
        functools.partial(after_closing, a, True),
    ]
    results.extend(case() for case in timed_cases)
    (a.output / "results.json").write_text(json.dumps(results, indent=2))
    print("PASS: visible paths, real wrapper faults, queued fencing, publication/watchdog lock, 80 bounded diagnostics")


if __name__ == "__main__":
    main()
