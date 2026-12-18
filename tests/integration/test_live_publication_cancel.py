"""Exercise cancellation during 4.70 capture and during a slow second SVG flush.

Run with the test-hook host on Windows and POSIX; no timing-only phase inference.
"""

import argparse
import hashlib
import json
import os
import queue
import time
from pathlib import Path

from engrave_mcp_testing.paths import REPO_ROOT
from engrave_mcp_testing.process_client import Client, export_args

WATCHDOG_MS = 150
SETTLE_MS = 30


def assert_no_response(c, ident, seconds):
    """Hold the flush barrier for `seconds`; a response or exit in that window fails."""
    end = time.monotonic() + seconds
    while (left := end - time.monotonic()) > 0:
        try:
            msg = c.q.get(timeout=left)
        except queue.Empty:
            return
        assert msg.get("id") != ident and msg.get("error") != "server exited", msg
        if "id" in msg:
            c.pending[msg["id"]] = msg


def check_write470_cancel(binary, resources, output, stage):
    c = Client(binary, resources, output)
    try:
        fixture = REPO_ROOT / "vendor/engrave/engrave/tests/data/write470/minimal.mscx"
        doc = c.tool("score_open", {"path": str(fixture)})["document"]
        target = output / f".test-470-{stage}.mscx"
        target.write_bytes(b"existing destination")
        args = {"document": doc, "format": "mscx", "path": str(target), "options": {"native_version": "4.70"}}
        ident = c.send("tools/call", {"name": "score_export", "arguments": args})
        try:
            marker = f"WRITE470_{stage.upper()} units="
            until = time.monotonic() + 15
            while marker not in c.log_path.read_text(encoding="utf-8"):
                assert c.p.poll() is None and time.monotonic() < until, f"4.70 export did not reach {stage}"
                time.sleep(0.005)
        finally:
            c.send("notifications/cancelled", {"requestId": ident}, True)
        c.cancelled(ident, doc)
        log = c.log_path.read_text(encoding="utf-8")
        units = int(log.split(marker, 1)[1].split()[0])
        assert units >= 2 and f"WRITE470_RETURN units={units} error=Cancelled" in log, log
        assert target.read_bytes() == b"existing destination"
        assert not list(output.glob(".engrave-stage-*"))
        retry = output / "retry.mscx"
        c.tool("score_export", {**args, "path": str(retry)})
        assert b'<museScore version="4.70">' in retry.read_bytes()
        return {"stage": stage, "units": units}
    finally:
        c.close()


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for key in ("binary", "resources", "output"):
        p.add_argument("--" + key, type=Path, required=True)
    a = p.parse_args()
    a.output = a.output.resolve()
    results = []
    for modern, fail in ((False, False), (False, True), (True, False)):
        out = a.output / ("modern" if modern else "partial" if fail else "complete")
        out.mkdir(parents=True, exist_ok=True)
        release = out / "release-second-flush"
        release.unlink(missing_ok=True)
        env = dict(
            ENGRAVE_MCP_TEST_WATCHDOG_MS=str(WATCHDOG_MS),
            ENGRAVE_MCP_TEST_WATCHDOG_SETTLE_MS=str(SETTLE_MS),
            ENGRAVE_MCP_TEST_SECOND_FLUSH_BARRIER=str(release),
        )
        os.environ.update(env)
        try:
            c = Client(a.binary, a.resources, out)
        finally:
            for key in env:
                os.environ.pop(key, None)
        try:
            doc = c.tool(
                "score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx")}
            )["document"]
            measure = c.tool("score_read", {"document": doc, "mode": "outline", "include_ids": True})["outline"][
                "measures"
            ][0]["id"]
            c.tool(
                "score_edit",
                {
                    "document": doc,
                    "ops": [
                        {
                            "op": "set_break",
                            "measure": measure,
                            "kind": "page",
                            "on": True,
                        }
                    ],
                },
            )
            pages = out / "pages"
            pages.mkdir(exist_ok=True)
            if fail:
                (pages / "page-0002.svg").mkdir(exist_ok=True)
            params = {"name": "score_export", "arguments": export_args(doc, "svg", pages, True)}
            if modern:
                params["_meta"] = {
                    "io.modelcontextprotocol/protocolVersion": "2026-07-28",
                    "io.modelcontextprotocol/clientCapabilities": {},
                }
            ident = c.send("tools/call", params)
            deadline = time.monotonic() + 30
            while "PUBLICATION_SECOND_FLUSH" not in c.log_path.read_text():
                assert time.monotonic() < deadline, "flush seam not reached"
                assert c.p.poll() is None
                time.sleep(0.01)
            first = pages / "page-0001.svg"
            before = hashlib.sha256(first.read_bytes()).hexdigest()
            assert list(pages.glob(".engrave-stage-*")), "second artifact must still be staged"
            c.send("notifications/cancelled", {"requestId": ident}, True)
            deadline = time.monotonic() + 30
            while "CANCEL_HANDLED" not in c.log_path.read_text():
                assert time.monotonic() < deadline, "cancellation was not handled while publication held"
                assert c.p.poll() is None
                time.sleep(0.005)
            # Publication has begun, so cancellation must arm no watchdog. Were one
            # armed, it would claim within WATCHDOG_MS while the barrier still holds.
            assert_no_response(c, ident, 2 * (WATCHDOG_MS + SETTLE_MS) / 1000)
            release.touch()
            if modern:
                # The probe must run on the owner after publication and the synchronous report decision.
                c.cancelled(ident, doc)
                response = None
                reported = [first.as_posix(), (pages / "page-0002.svg").as_posix()]
            else:
                response = c.receive(ident)
                result = response["result"]["structuredContent"]
            assert "WATCHDOG_CLAIMED" not in c.log_path.read_text()
            if fail:
                assert result["error"]["code"] == "Io", result
                reported = result["error"]["published_artifacts"]
                assert reported == [first.as_posix()], result
                assert (pages / "page-0002.svg").is_dir()
            elif not modern:
                assert result["ok"], result
                reported = [v["path"] for v in result["artifacts"]]
                assert len(reported) >= 2, result
            assert before == hashlib.sha256(first.read_bytes()).hexdigest()
            visible = sorted(p.as_posix() for p in pages.glob("*.svg") if p.is_file())
            assert visible == sorted(reported), (visible, reported)
            for path in visible:
                data = Path(path).read_bytes()
                assert b"<svg" in data and data.rstrip().endswith(b"</svg>"), path
            assert not list(pages.glob(".engrave-stage-*"))
            assert c.tool("score_read", {"document": doc, "mode": "outline"})["ok"]
            assert ident not in c.pending
            results.append(dict(modern=modern, partial=fail, response=response))
        finally:
            release.touch()
            c.close()
    for stage in ("converting", "serializing"):
        results.append(check_write470_cancel(a.binary, a.resources, a.output / stage, stage))
    (a.output / "results.json").write_text(json.dumps(results, indent=2))
    print("PASS: publication reporting, 4.70 conversion and serialization cancellation, cleanup and retry")


if __name__ == "__main__":
    main()
