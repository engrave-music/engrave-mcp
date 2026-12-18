"""Background audio lane: owner concurrency, serialization, cancellation and teardown.

Requires the engrave-mcp-test binary: a destination containing ".test-audio-hold"
holds the running render on the audio lane (never its owner-thread setup) until
"<destination>.release" exists or the export is cancelled.
"""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import queue
import subprocess
import tempfile
import threading
import time
from pathlib import Path
from unittest.mock import patch

from engrave_mcp_testing.mcp_client import Client
from engrave_mcp_testing.paths import REPO_ROOT
from engrave_testing.make_sine_soundfont import generate_sine_soundfont

SOURCE = REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx"
SINE = REPO_ROOT / "vendor/engrave/tests/data/engine_audio/sine.sf2"
WATCHDOG_MS = 1000


def wav(doc, path):
    return {"document": doc, "format": "wav", "path": str(path)}


def staging_left(directory):
    return list(directory.glob(".engrave-stage-*"))


class Lane:
    def __init__(self, client, out):
        self.client, self.out = client, out
        self.log = out / "stderr.log"

    def count(self, marker):
        return self.log.read_bytes().count(marker.encode())

    async def marker(self, marker, count=1):
        deadline = time.monotonic() + 30
        while self.count(marker) < count:
            assert self.client.proc.returncode is None, (marker, self.client.proc.returncode)
            assert time.monotonic() < deadline, marker
            await asyncio.sleep(0.005)

    async def open(self):
        return (await self.client.tool("score_open", {"path": str(SOURCE)}))["document"]

    async def revision(self, doc):
        return (await self.client.tool("score_read", {"document": doc, "mode": "outline"}))["revision"]

    async def held(self, doc, name):
        """Start an audio export and return once its render holds on the lane."""
        path = self.out / f"{name}.test-audio-hold.wav"
        path.unlink(missing_ok=True)
        Path(str(path) + ".release").unlink(missing_ok=True)
        identity, future = self.client.begin("tools/call", {"name": "score_export", "arguments": wav(doc, path)})
        await self.client.proc.stdin.drain()
        await self.marker(f"AUDIO_LANE_HOLD {path.name}")
        return identity, future, path

    @staticmethod
    def release(path):
        Path(str(path) + ".release").touch()

    @staticmethod
    def result(response):
        assert "result" in response, response
        return response["result"]["structuredContent"]

    async def cancel_silently(self, identity, future):
        """Legacy cancellation sends no response: the ping proves none arrived first."""
        await self.client.notify("notifications/cancelled", {"requestId": identity})
        await self.client.call("ping", {})
        assert not future.done(), future.result()
        self.client.pending.pop(identity)


async def multi_audio_batch(lane, other, reference_bytes):
    client = lane.client
    for cancel in (True, False):
        doc = await lane.open()
        paths = [lane.out / f"batch-{cancel}.test-audio-hold.{fmt}" for fmt in ("wav", "flac")]
        for path in paths:
            path.unlink(missing_ok=True)
            Path(str(path) + ".release").unlink(missing_ok=True)
        outputs = [{"format": path.suffix[1:], "path": str(path)} for path in paths]
        identity, future = client.begin(
            "tools/call", {"name": "score_export", "arguments": {"document": doc, "outputs": outputs}}
        )
        await client.proc.stdin.drain()
        for i, path in enumerate(paths):
            await lane.marker(f"AUDIO_LANE_HOLD {path.name}")
            await asyncio.wait_for(lane.revision(other), 5)
            if i == 0:
                # Even the second plan must already be independent of this document.
                await asyncio.wait_for(client.tool("score_close", {"document": doc}), 5)
            assert not future.done() and not any(p.exists() for p in paths)
            if cancel and i == 1:
                await lane.cancel_silently(identity, future)
            else:
                lane.release(path)
        if cancel:
            # A subsequent audio request fences cancellation and staging cleanup.
            await client.tool("score_export", wav(await lane.open(), lane.out / "retry.wav"))
            assert not any(p.exists() for p in paths)
        else:
            result = lane.result(await asyncio.wait_for(future, 60))
            assert result["ok"] and [item["format"] for item in result["outputs"]] == ["wav", "flac"], result
            assert paths[0].read_bytes() == reference_bytes
            assert paths[1].read_bytes().startswith(b"fLaC")
        assert not staging_left(lane.out)


async def batch_staging_limit(args, out, wav_bytes):
    out.mkdir(parents=True, exist_ok=True)
    with patch.dict(os.environ, ENGRAVE_MCP_TEST_BATCH_OUTPUT_BYTES=str(wav_bytes + 1)):
        async with Client(args, out) as client:
            lane = Lane(client, out)
            doc = await lane.open()
            paths = [out / "first.wav", out / "second.wav"]
            for path in paths:
                path.write_bytes(b"original")
            outputs = [{"format": "wav", "path": str(path)} for path in paths]
            midi = out / "score.mid"
            for items in (outputs, [outputs[0], {"format": "midi", "path": str(midi)}]):
                error = await client.tool("score_export", {"document": doc, "outputs": items}, error=True)
                assert error["error"]["code"] == "ResourceLimit", error
                assert all(p.read_bytes() == b"original" for p in paths)
                assert not midi.exists() and not staging_left(out)
            await client.tool("score_export", {"document": doc, "outputs": outputs[:1]})
            assert paths[0].stat().st_size == wav_bytes
    return True


async def scenarios(args, out):
    evidence = {}
    # Both host and engine stage under the child process's temporary directory.
    # Count the files on disk independently of what runtime reports.
    temp = Path(tempfile.mkdtemp(prefix="runtime-", dir=out))

    def staged_soundfonts():
        return {p for p in temp.rglob("*") if p.suffix.lower() in {".sf2", ".sf3"} and p.is_file()}

    env = dict.fromkeys(("TMPDIR", "TEMP", "TMP"), str(temp))
    env["ENGRAVE_MCP_TEST_WATCHDOG_MS"] = str(WATCHDOG_MS)
    with patch.dict(os.environ, env):
        client = await Client(args, out).__aenter__()
    try:
        lane = Lane(client, out)
        startup = await client.tool("runtime", {})
        (original,) = map(Path, startup["capabilities"]["soundfonts"])
        assert staged_soundfonts() == {original}
        assert original.read_bytes() == args.soundfont.read_bytes()
        doc = await lane.open()
        base = await lane.revision(doc)
        reference_path = out / "reference.wav"
        reference = await client.tool("score_export", wav(doc, reference_path))
        assert reference["source_revision"] == base, reference
        reference_bytes = reference_path.read_bytes()

        # 1. Query and edit the exporting document while its render runs: the
        # export keeps its setup revision and pre-edit audio.
        identity, future, path = await lane.held(doc, "same-doc")
        note = (await client.tool("score_read", {"document": doc, "mode": "elements", "query": {"types": ["Note"]}}))[
            "elements"
        ][0]["id"]
        edited = await client.tool(
            "score_edit",
            {"document": doc, "expected_revision": base, "ops": [{"op": "set_pitch", "note": note, "pitch": 30}]},
        )
        assert edited["revision"] != base and not future.done()
        lane.release(path)
        held = lane.result(await asyncio.wait_for(future, 60))
        assert held["ok"] and held["source_revision"] == base, held
        assert path.read_bytes() == reference_bytes
        after_path = out / "after-edit.wav"
        after = await client.tool("score_export", wav(doc, after_path))
        assert after["source_revision"] == edited["revision"], after
        assert after_path.read_bytes() != reference_bytes
        evidence["same_document_edit"] = {"export_revision": base, "edited_revision": edited["revision"]}

        # 2. Another document is edited and queried meanwhile.
        other = (await client.tool("score_create", {"template_id": "Treble_Clef"}))["document"]
        fresh = await lane.open()
        identity, future, path = await lane.held(fresh, "other-doc")
        other_edit = await client.tool(
            "score_edit", {"document": other, "ops": [{"op": "insert_measures", "count": 2}]}
        )
        await client.tool("score_read", {"document": other, "mode": "elements", "query": {"limit": 2}})
        assert other_edit["ok"] and not future.done()
        lane.release(path)
        assert lane.result(await asyncio.wait_for(future, 60))["ok"]
        assert path.read_bytes() == reference_bytes
        evidence["other_document_edit"] = True
        await multi_audio_batch(lane, other, reference_bytes)
        evidence["multi_audio_batch"] = True

        # 3. Closing the exporting document succeeds at once; the render does not need it.
        closing = await lane.open()
        closing_revision = await lane.revision(closing)
        identity, future, path = await lane.held(closing, "closed-doc")
        await client.tool("score_close", {"document": closing})
        missing = await client.tool("score_read", {"document": closing, "mode": "outline"}, error=True)
        assert missing["error"]["code"] == "NotFound" and not future.done(), missing
        lane.release(path)
        held = lane.result(await asyncio.wait_for(future, 60))
        assert held["ok"] and held["source_revision"] == closing_revision, held
        assert path.read_bytes() == reference_bytes
        evidence["close_during_render"] = True

        # 4. Replacing the SoundFonts mid-render succeeds at once; the running
        # render keeps its fonts and the next export uses the new selection.
        replacement_sf = out / "replacement.sf2"
        if args.soundfont.read_bytes() == SINE.read_bytes():
            generate_sine_soundfont(replacement_sf, cycles=44)
        else:
            replacement_sf.write_bytes(SINE.read_bytes())
        identity, future, path = await lane.held(fresh, "soundfont")
        configured = await client.tool("runtime", {"soundfonts": [str(replacement_sf)]})
        (replacement,) = map(Path, configured["capabilities"]["soundfonts"])
        assert replacement.name == replacement_sf.name and replacement.read_bytes() == replacement_sf.read_bytes()
        replacement_sf.unlink()
        assert staged_soundfonts() == {original, replacement}
        assert not future.done()
        lane.release(path)
        assert lane.result(await asyncio.wait_for(future, 60))["ok"]
        assert path.read_bytes() == reference_bytes
        # The original stays pinned for "default" even after its render finishes.
        current = await client.tool("runtime", {})
        assert current["capabilities"]["soundfonts"] == configured["capabilities"]["soundfonts"]
        assert staged_soundfonts() == {original, replacement}
        sine_path = out / "sine.wav"
        await client.tool("score_export", wav(fresh, sine_path))
        assert sine_path.read_bytes() != reference_bytes
        restored = await client.tool("runtime", {"soundfonts": ["default"]})
        assert restored["capabilities"]["soundfonts"] == startup["capabilities"]["soundfonts"]
        assert staged_soundfonts() == {original}
        evidence["single_managed_copy_and_retirement"] = True
        restored_path = out / "restored.wav"
        await client.tool("score_export", wav(fresh, restored_path))
        assert restored_path.read_bytes() == reference_bytes
        evidence["soundfont_change_during_render"] = True

        # 5. A second audio export waits in the host queue, not ResourceLimit,
        # and starts only after the first has finished.
        first_id, first, first_path = await lane.held(fresh, "serial-1")
        queued = lane.count("AUDIO_LANE_QUEUED")
        second_path = out / "serial-2.test-audio-hold.wav"
        second_path.unlink(missing_ok=True)
        Path(str(second_path) + ".release").unlink(missing_ok=True)
        second_id, second = client.begin("tools/call", {"name": "score_export", "arguments": wav(fresh, second_path)})
        await client.proc.stdin.drain()
        await lane.marker("AUDIO_LANE_QUEUED", queued + 1)
        await client.tool("score_layout", {"document": fresh, "mode": "pages"})
        assert not first.done() and not second.done()
        assert lane.count(f"AUDIO_LANE_HOLD {second_path.name}") == 0
        lane.release(first_path)
        assert lane.result(await asyncio.wait_for(first, 60))["ok"]
        await lane.marker(f"AUDIO_LANE_HOLD {second_path.name}")
        lane.release(second_path)
        assert lane.result(await asyncio.wait_for(second, 60))["ok"]
        assert first_path.read_bytes() == second_path.read_bytes() == reference_bytes

        # Cancelling the queued export drops it without disturbing the running one.
        running_id, running, running_path = await lane.held(fresh, "serial-3")
        queued = lane.count("AUDIO_LANE_QUEUED")
        dropped_path = out / "serial-4.test-audio-hold.wav"
        dropped_path.unlink(missing_ok=True)
        Path(str(dropped_path) + ".release").unlink(missing_ok=True)
        dropped_id, dropped = client.begin(
            "tools/call", {"name": "score_export", "arguments": wav(fresh, dropped_path)}
        )
        await client.proc.stdin.drain()
        await lane.marker("AUDIO_LANE_QUEUED", queued + 1)
        await lane.cancel_silently(dropped_id, dropped)
        assert not running.done()
        lane.release(running_path)
        assert lane.result(await asyncio.wait_for(running, 60))["ok"]
        assert running_path.read_bytes() == reference_bytes
        await client.tool("score_export", wav(fresh, out / "after-drop.wav"))
        assert lane.count(f"AUDIO_LANE_HOLD {dropped_path.name}") == 0 and not dropped_path.exists()
        evidence["serialized_and_queued_cancel"] = True

        # 6. Cancelling a running render frees the lane quickly, leaves nothing
        # staged and never reaches the watchdog's exit 70.
        identity, future, path = await lane.held(fresh, "cancel")
        await lane.cancel_silently(identity, future)
        recovery = out / "after-cancel.wav"
        await client.tool("score_export", wav(fresh, recovery))
        assert recovery.read_bytes() == reference_bytes
        await asyncio.sleep((WATCHDOG_MS + 500) / 1000)
        assert client.proc.returncode is None
        await client.call("ping", {})
        assert not path.exists() and not staging_left(out)
        evidence["running_cancel"] = True

        # 7a. EOF shuts the session down: the held render is cancelled and the
        # owner joins the lane before the Engine goes.
        identity, future, path = await lane.held(fresh, "shutdown")
        client.proc.stdin.close()
        shutdown = lane.result(await asyncio.wait_for(future, 15))
        assert shutdown["error"]["code"] == "Cancelled", shutdown
        assert await asyncio.wait_for(client.proc.wait(), 15) == 0
        await asyncio.wait_for(client.reader, 5)
        assert not path.exists() and not staging_left(out)
        assert not staged_soundfonts()
        evidence["shutdown_during_render"] = True
    finally:
        await client.__aexit__(None, None, None)
    return evidence


class _RawPipeSession:
    """Raw pipe stdio session for tests that close stdout to trigger exit 74."""

    def __init__(self, args, out: Path):
        self.args = args
        self.out = out
        self.log = bytearray()
        self.proc: subprocess.Popen[bytes] | None = None
        self._reader: threading.Thread | None = None

    def __enter__(self) -> _RawPipeSession:
        self.out.mkdir(parents=True, exist_ok=True)
        command = [
            str(self.args.binary.resolve()),
            "--resources",
            str(self.args.resources.resolve()),
            "--soundfont",
            str(self.args.soundfont.resolve()),
        ]
        # terminal_diagnostic writes only to a pipe.
        self.proc = subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=0,
        )

        def drain() -> None:
            assert self.proc is not None and self.proc.stderr is not None
            while data := self.proc.stderr.readline():
                self.log.extend(data)

        self._reader = threading.Thread(target=drain, daemon=True)
        self._reader.start()
        return self

    def send(self, method: str, params: dict, identity: int | None = None) -> None:
        assert self.proc is not None and self.proc.stdin is not None
        message: dict = {"jsonrpc": "2.0", "method": method, "params": params}
        if identity is not None:
            message["id"] = identity
        self.proc.stdin.write((json.dumps(message) + "\n").encode())
        self.proc.stdin.flush()

    def read(self) -> dict:
        assert self.proc is not None and self.proc.stdout is not None
        lines: queue.Queue[bytes] = queue.Queue()
        threading.Thread(target=lambda: lines.put(self.proc.stdout.readline()), daemon=True).start()
        return json.loads(lines.get(timeout=30))

    def wait_marker(self, marker: str, timeout: float = 30.0) -> None:
        assert self.proc is not None
        needle = marker.encode()
        deadline = time.monotonic() + timeout
        while needle not in self.log:
            assert self.proc.poll() is None and time.monotonic() < deadline, bytes(self.log)
            time.sleep(0.005)

    def init_and_open(self) -> str:
        self.send(
            "initialize",
            {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "lane", "version": "1"}},
            1,
        )
        assert self.read()["id"] == 1
        self.send("notifications/initialized", {})
        self.send("tools/call", {"name": "score_open", "arguments": {"path": str(SOURCE)}}, 2)
        return self.read()["result"]["structuredContent"]["document"]

    def finish_reader(self, timeout: float = 5.0) -> None:
        if self._reader is not None:
            self._reader.join(timeout=timeout)

    def __exit__(self, *_exc) -> None:
        if self.proc is not None and self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        (self.out / "stderr.log").write_bytes(self.log)


def write_failure(args, out):
    """7b. A failed stdout write (exit 74) cancels the held render within the 500 ms cleanup window."""
    path = out / "exit74.test-audio-hold.wav"
    path.unlink(missing_ok=True)
    Path(str(path) + ".release").unlink(missing_ok=True)
    with _RawPipeSession(args, out) as session:
        doc = session.init_and_open()
        session.send("tools/call", {"name": "score_export", "arguments": wav(doc, path)}, 3)
        session.wait_marker(f"AUDIO_LANE_HOLD {path.name}")
        assert session.proc is not None and session.proc.stdout is not None
        session.proc.stdout.close()
        session.send("tools/list", {}, 4)
        assert session.proc.wait(timeout=10) == 74
        session.finish_reader()
    assert b"exit 74" in session.log and b"owners cleaned" in session.log, bytes(session.log)
    assert not path.exists() and not staging_left(out)
    return {"exit": 74, "owners_cleaned": True}


async def legacy_gate_wait_cancel(args, out):
    """Legacy cancellation while an audio export blocks on publication_gate must prevent publication."""
    out.mkdir(parents=True, exist_ok=True)
    barrier = out / "write.barrier"
    arm = Path(str(barrier) + ".arm")
    pdf_path = out / "owner.pdf"
    for p in (barrier, arm, pdf_path):
        p.unlink(missing_ok=True)
    os.environ["ENGRAVE_MCP_TEST_WRITE_BARRIER"] = str(barrier)
    try:
        client = await Client(args, out).__aenter__()
    finally:
        os.environ.pop("ENGRAVE_MCP_TEST_WRITE_BARRIER", None)
    try:
        lane = Lane(client, out)
        doc = await lane.open()
        # 1. Start and hold the audio export on the audio lane first so its
        # owner-thread prepare_audio has already finished.
        audio_id, audio_future, audio_path = await lane.held(doc, "cancelled-at-gate")

        # 2. Arm the synchronous report barrier so the owner PDF holds active_publications/stdout_mutex.
        arm.touch()
        _, pdf_future = client.begin(
            "tools/call",
            {"name": "score_export", "arguments": {"document": doc, "format": "pdf", "path": str(pdf_path)}},
        )
        await client.proc.stdin.drain()
        await lane.marker("WRITE_REGISTERED")

        # 3. Release the held audio render so it reaches begin_publication and blocks on the gate.
        lane.release(audio_path)
        await lane.marker("PUBLICATION_LOCK_WAITING")

        # 4. Send legacy cancellation while audio is blocked at the gate, wait for CANCEL_HANDLED,
        # then release the PDF report barrier.
        cancels = lane.count("CANCEL_HANDLED")
        await client.notify("notifications/cancelled", {"requestId": audio_id})
        await lane.marker("CANCEL_HANDLED", cancels + 1)
        barrier.touch()

        pdf_res = lane.result(await asyncio.wait_for(pdf_future, 30))
        assert pdf_res["ok"] and pdf_path.is_file(), pdf_res
        # Run a follow-up audio export on the same serialized lane so the cancelled
        # audio export is guaranteed to have finished unwinding and staging cleanup.
        followup_path = out / "after-gate-cancel.wav"
        followup_path.unlink(missing_ok=True)
        followup = await client.tool("score_export", wav(doc, followup_path))
        assert followup["ok"] and followup_path.is_file(), followup
        assert not audio_future.done(), audio_future.result()
        client.pending.pop(audio_id, None)
        assert not audio_path.exists(), "cancelled audio export published after gate wait"
        assert not staging_left(out), staging_left(out)
    finally:
        barrier.touch()
        await client.__aexit__(None, None, None)
    return {"legacy_gate_wait_cancelled": True}


async def deadline_at_gate(args, out):
    """An audio export whose deadline expires while blocked on publication_gate returns DeadlineExceeded without publishing."""
    out.mkdir(parents=True, exist_ok=True)
    barrier = out / "write.barrier"
    arm = Path(str(barrier) + ".arm")
    pdf_path = out / "owner.pdf"
    for p in (barrier, arm, pdf_path):
        p.unlink(missing_ok=True)
    os.environ["ENGRAVE_MCP_TEST_WRITE_BARRIER"] = str(barrier)
    os.environ["ENGRAVE_MCP_TEST_DEADLINE_MS"] = "3000"
    try:
        client = await Client(args, out).__aenter__()
    finally:
        os.environ.pop("ENGRAVE_MCP_TEST_WRITE_BARRIER", None)
        os.environ.pop("ENGRAVE_MCP_TEST_DEADLINE_MS", None)
    try:
        lane = Lane(client, out)
        doc = await lane.open()
        # 1. Start and hold audio render on the audio lane before the 3 s deadline.
        _, audio_future, audio_path = await lane.held(doc, "deadline-at-gate")

        # 2. Block owner PDF report while holding active_publications/stdout_mutex.
        arm.touch()
        _, pdf_future = client.begin(
            "tools/call",
            {"name": "score_export", "arguments": {"document": doc, "format": "pdf", "path": str(pdf_path)}},
        )
        await client.proc.stdin.drain()
        await lane.marker("WRITE_REGISTERED")

        # 3. Release audio render so it passes its pre-gate check and blocks in begin_publication.
        lane.release(audio_path)
        await lane.marker("PUBLICATION_LOCK_WAITING")

        # 4. Wait past the 3 s deadline while audio stays blocked at the gate, then release PDF.
        await asyncio.sleep(3.2)
        barrier.touch()

        pdf_res = lane.result(await asyncio.wait_for(pdf_future, 30))
        audio_res = lane.result(await asyncio.wait_for(audio_future, 30))
        assert pdf_res["ok"] and pdf_path.is_file(), pdf_res
        assert not audio_res["ok"] and audio_res["error"]["code"] == "DeadlineExceeded", audio_res
        assert not audio_res["error"].get("published_artifacts"), audio_res
        assert not audio_path.exists(), "expired audio export published after gate wait"
        assert not staging_left(out), staging_left(out)
    finally:
        barrier.touch()
        await client.__aexit__(None, None, None)
    return {"deadline_at_gate": True}


def sync_report_failure_with_audio_active(args, out):
    """Synchronous publish_report failure on the owner must still give the active audio lane its 500 ms cleanup."""
    audio_path = out / "sync-fail.test-audio-hold.wav"
    pdf_path = out / "owner-sync-fail.pdf"
    for p in (audio_path, Path(str(audio_path) + ".release"), pdf_path):
        p.unlink(missing_ok=True)
    with _RawPipeSession(args, out) as session:
        doc = session.init_and_open()
        session.send("tools/call", {"name": "score_export", "arguments": wav(doc, audio_path)}, 3)
        session.wait_marker(f"AUDIO_LANE_HOLD {audio_path.name}")
        # Close stdout, then trigger a synchronous owner publish_report write failure while audio is active.
        assert session.proc is not None and session.proc.stdout is not None
        session.proc.stdout.close()
        session.send(
            "tools/call",
            {"name": "score_export", "arguments": {"document": doc, "format": "pdf", "path": str(pdf_path)}},
            4,
        )
        assert session.proc.wait(timeout=10) == 74
        session.finish_reader()
    assert b"exit 74" in session.log and b"owners cleaned" in session.log, bytes(session.log)
    assert not audio_path.exists() and not staging_left(out)
    return {"exit": 74, "owners_cleaned": True}


async def post_failure_recovery(args, out):
    """Failed release_lane post recovers via complete(); failed complete post exits 74 instead of wedging."""
    out.mkdir(parents=True, exist_ok=True)
    release_trigger = out / "fail-release.trigger"
    complete_trigger = out / "fail-complete.trigger"
    first_path = out / "post-first.test-audio-hold.wav"
    second_path = out / "post-second.wav"
    third_path = out / "post-third.wav"
    for p in (
        release_trigger,
        complete_trigger,
        first_path,
        Path(str(first_path) + ".release"),
        second_path,
        third_path,
    ):
        p.unlink(missing_ok=True)

    os.environ["ENGRAVE_MCP_TEST_FAIL_AUDIO_RELEASE_POST"] = str(release_trigger)
    os.environ["ENGRAVE_MCP_TEST_FAIL_AUDIO_COMPLETE_POST"] = str(complete_trigger)
    try:
        client = await Client(args, out).__aenter__()
    finally:
        os.environ.pop("ENGRAVE_MCP_TEST_FAIL_AUDIO_RELEASE_POST", None)
        os.environ.pop("ENGRAVE_MCP_TEST_FAIL_AUDIO_COMPLETE_POST", None)
    try:
        lane = Lane(client, out)
        doc = await lane.open()
        # 1. Inject release_lane post failure while a second audio export is queued.
        _, first_future, held_path = await lane.held(doc, "post-first")
        _, second_future = client.begin("tools/call", {"name": "score_export", "arguments": wav(doc, second_path)})
        await client.proc.stdin.drain()
        await lane.marker("AUDIO_LANE_QUEUED")
        release_trigger.touch()
        lane.release(held_path)
        first_res = lane.result(await asyncio.wait_for(first_future, 60))
        second_res = lane.result(await asyncio.wait_for(second_future, 60))
        assert first_res["ok"] and held_path.is_file(), first_res
        assert second_res["ok"] and second_path.is_file(), second_res
        assert not release_trigger.exists()

        # 2. Inject complete post failure: process must exit 74 explicitly rather than hanging.
        complete_trigger.touch()
        client.begin("tools/call", {"name": "score_export", "arguments": wav(doc, third_path)})
        await client.proc.stdin.drain()
        rc = await asyncio.wait_for(client.proc.wait(), 30)
        assert rc == 74, rc
    finally:
        await client.__aexit__(None, None, None)
    return {"release_post_recovered": True, "complete_post_exit": 74}


async def owner_progress_during_audio_publish(args, out):
    """Owner calls and stdout replies complete while audio publication is held on disk."""
    out.mkdir(parents=True, exist_ok=True)
    barrier = out / "audio-publish.barrier"
    arm = Path(str(barrier) + ".arm")
    ref_path = out / "publish-ref.wav"
    for p in (barrier, arm, ref_path):
        p.unlink(missing_ok=True)
    os.environ["ENGRAVE_MCP_TEST_AUDIO_PUBLISH_BARRIER"] = str(barrier)
    try:
        client = await Client(args, out).__aenter__()
    finally:
        os.environ.pop("ENGRAVE_MCP_TEST_AUDIO_PUBLISH_BARRIER", None)
    try:
        lane = Lane(client, out)
        doc = await lane.open()
        base = await lane.revision(doc)
        ref = await client.tool("score_export", wav(doc, ref_path))
        assert ref["ok"], ref
        ref_bytes = ref_path.read_bytes()

        # Exercise retirement with a non-startup copy. The startup file remains
        # available to "default" for the lifetime of this server.
        transient = out / ("transient-" + args.soundfont.name)
        transient.write_bytes(args.soundfont.read_bytes())
        info = await client.tool("runtime", {"soundfonts": [str(transient.resolve())]})
        (retained,) = map(Path, info["capabilities"]["soundfonts"])
        transient.unlink()
        _, audio_future, audio_path = await lane.held(doc, "held-publish")
        await client.tool("runtime", {"soundfonts": []})
        assert retained.is_file()
        arm.touch()
        lane.release(audio_path)
        await lane.marker("AUDIO_PUBLISH_BLOCKED")

        outline = await asyncio.wait_for(client.tool("score_read", {"document": doc, "mode": "outline"}), 10)
        assert outline["ok"] and outline["revision"] == base, outline
        assert not retained.exists(), "retirement waited for publication"
        edited = await asyncio.wait_for(
            client.tool(
                "score_edit",
                {"document": doc, "expected_revision": base, "ops": [{"op": "insert_measures", "count": 1}]},
            ),
            10,
        )
        assert edited["ok"] and edited["revision"] != base, edited
        assert not audio_future.done(), "audio export completed before publish barrier released"

        barrier.touch()
        audio_res = lane.result(await asyncio.wait_for(audio_future, 30))
        assert audio_res["ok"] and audio_res["source_revision"] == base, audio_res
        assert audio_path.read_bytes() == ref_bytes
        assert not staging_left(out), staging_left(out)
    finally:
        barrier.touch()
        await client.__aexit__(None, None, None)
    return {"owner_progress_during_audio_publish": True}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--resources", type=Path, required=True)
    parser.add_argument("--soundfont", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    session = out / "session"
    session.mkdir(parents=True, exist_ok=True)
    evidence = asyncio.run(scenarios(args, session))
    evidence["batch_staging_limit"] = asyncio.run(
        batch_staging_limit(args, out / "batch-limit", (session / "reference.wav").stat().st_size)
    )
    evidence["write_failure_during_render"] = write_failure(args, out / "exit74")
    evidence["legacy_gate_wait_cancel"] = asyncio.run(legacy_gate_wait_cancel(args, out / "gate_cancel"))
    evidence["deadline_at_gate"] = asyncio.run(deadline_at_gate(args, out / "gate_deadline"))
    evidence["sync_report_failure_with_audio_active"] = sync_report_failure_with_audio_active(args, out / "sync_exit74")
    evidence["post_failure_recovery"] = asyncio.run(post_failure_recovery(args, out / "post_fail"))
    evidence["owner_progress_during_audio_publish"] = asyncio.run(
        owner_progress_during_audio_publish(args, out / "publish_progress")
    )
    (out / "evidence.json").write_text(json.dumps(evidence, indent=2), encoding="utf-8")
    print(json.dumps(evidence))


if __name__ == "__main__":
    main()
