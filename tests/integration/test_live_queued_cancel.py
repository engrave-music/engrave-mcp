"""Real long audio export plus queued cancellation must not kill its owner.

Requires the engrave-mcp-test binary so stderr markers (OWNER_ENQUEUED /
AUDIO_LANE_QUEUED) coordinate enqueue ordering deterministically without sleeps.
"""

import argparse
import hashlib
import json
import time
from pathlib import Path

import numpy as np
import soundfile as sf
from engrave_mcp_testing.process_client import Client
from engrave_testing.cancel_score import generate_cancel_score


def _count_marker(log_path: Path, marker: str) -> int:
    return log_path.read_bytes().count(marker.encode())


def _wait_marker(client: Client, marker: str, count: int, timeout: float = 30.0) -> None:
    deadline = time.monotonic() + timeout
    while _count_marker(client.log_path, marker) < count:
        assert client.p.poll() is None, (
            marker,
            client.p.returncode,
            client.log_path.read_text(encoding="utf-8", errors="replace"),
        )
        if time.monotonic() >= deadline:
            raise TimeoutError(
                f"timed out waiting for stderr marker {marker!r} (count={count}); "
                "ensure --binary points to engrave-mcp-test"
            )
        time.sleep(0.005)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("binary", "resources", "soundfont", "output"):
        p.add_argument("--" + name, type=Path, required=True)
    p.add_argument(
        "--tempo",
        type=int,
        choices=(75, 150, 300),
        default=75,
        help="Lower tempo lengthens the score; parallel synthesis needs 75 to keep real rendering past the watchdog window",
    )
    a = p.parse_args()
    out = a.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    score = out / "dense.musicxml"
    generate_cancel_score(score, a.tempo)
    c = Client(a.binary, a.resources, out / "server", "live", a.soundfont)
    result = {}
    try:
        doc = c.tool("score_open", {"path": str(score)})["document"]

        def args(path):
            return dict(
                name="score_export",
                arguments={"document": doc, "format": "wav", "path": str(path)},
            )

        running_path, queued_path = out / "running.wav", out / "queued.wav"
        enqueued = _count_marker(c.log_path, "OWNER_ENQUEUED")
        started = time.perf_counter()
        running = c.send("tools/call", args(running_path))
        _wait_marker(c, "OWNER_ENQUEUED", enqueued + 1)
        audio_queued = _count_marker(c.log_path, "AUDIO_LANE_QUEUED")
        queued = c.send("tools/call", args(queued_path))
        _wait_marker(c, "AUDIO_LANE_QUEUED", audio_queued + 1)
        cancel_start = time.perf_counter()
        c.send("notifications/cancelled", {"requestId": queued}, True)
        c.cancelled(queued)
        result["cancel_seconds"] = time.perf_counter() - cancel_start
        assert result["cancel_seconds"] < 1, result
        assert not queued_path.exists()
        # Flood more queued cancellations beyond queue capacity. This tests
        # immediate capacity release while the real owner remains busy.
        for _ in range(80):
            audio_queued = _count_marker(c.log_path, "AUDIO_LANE_QUEUED")
            ident = c.send("tools/call", args(queued_path))
            _wait_marker(c, "AUDIO_LANE_QUEUED", audio_queued + 1)
            c.send("notifications/cancelled", {"requestId": ident}, True)
            c.cancelled(ident)
        response = c.receive(running)
        assert response.get("id") == running and response.get("result", {}).get("structuredContent", {}).get("ok"), (
            response
        )
        result["running_seconds"] = time.perf_counter() - started
        assert result["running_seconds"] > 5.0, result
        samples, rate = sf.read(running_path, always_2d=True)
        assert rate == 44100 and samples.shape[1] == 2 and np.isfinite(samples).all()
        assert len(samples) > 0 and np.max(np.abs(samples)) > 0.01
        result["frames"] = len(samples)
        result["sha256"] = hashlib.sha256(running_path.read_bytes()).hexdigest()
        assert not queued_path.exists()
        assert not list(out.rglob(".engrave-stage-*"))
        reference = out / "reference.wav"
        c.tool("score_export", args(reference)["arguments"])
        assert hashlib.sha256(reference.read_bytes()).hexdigest() == result["sha256"]
        result["matches_uncancelled_reference"] = True
        # Reusing exactly the cancelled destination proves no reservation remains.
        retry = args(queued_path)["arguments"]
        retry.update(format="mscx")
        c.tool("score_export", retry)
        assert queued_path.stat().st_size > 0
        # Exercise success/cancel races on quick operations and require exactly
        # one terminal response, including with repeated notifications.
        for i in range(20):
            enqueued = _count_marker(c.log_path, "OWNER_ENQUEUED")
            ident = c.send("tools/call", dict(name="score_export", arguments=retry))
            if i % 2:
                _wait_marker(c, "OWNER_ENQUEUED", enqueued + 1)
            for _ in range(2):
                c.send("notifications/cancelled", {"requestId": ident}, True)
            c.tool("score_read", {"document": doc, "mode": "outline"})
            reply = c.pending.pop(ident, None)
            assert reply is None or reply["result"]["structuredContent"]["ok"], reply
        c.tool("score_read", {"document": doc, "mode": "outline"})
        assert c.q.empty() and not c.pending, "duplicate response"
        assert not list(out.rglob(".engrave-stage-*"))
        result["passed"] = True
    finally:
        if c.p.poll() is None:
            c.close()
        else:
            c.log.close()
        (out / "results.json").write_text(json.dumps(result, indent=2))
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
