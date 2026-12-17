"""Live audio parity, reuse, cancellation and watchdog acceptance probe."""

import argparse
import concurrent.futures
import hashlib
import json
import time
from pathlib import Path

from engrave_mcp_testing.paths import REPO_ROOT
from engrave_mcp_testing.process_client import Client, rss_bytes, summary


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("binary", "resources", "soundfont", "output"):
        p.add_argument("--" + name, type=Path, required=True)
    p.add_argument("--test-binary", type=Path, default=None)
    p.add_argument(
        "--phase",
        choices=("all", "parity", "timing"),
        default="all",
        help="phase to run: parity (hash comparison), timing (reuse/cancel/watchdog), or all",
    )
    p.add_argument(
        "--reuse-iterations",
        type=int,
        default=21,
        help="exports in one live session for reuse timing and RSS (minimum 5)",
    )
    a = p.parse_args()
    if a.phase != "parity" and a.test_binary is None:
        p.error("--test-binary is required unless --phase parity")
    if a.reuse_iterations < 5:
        p.error("--reuse-iterations must be at least 5")
    a.output = a.output.resolve()
    a.output.mkdir(parents=True, exist_ok=True)
    results = {"parity": [], "cancellation": [], "reuse": []}

    def client(mode, label, test=False, extra_env=None):
        return Client(
            a.test_binary if test else a.binary,
            a.resources,
            a.output / label,
            mode,
            a.soundfont,
            extra_env=extra_env,
        )

    def opened(c):
        return c.tool("score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx")})[
            "document"
        ]

    def args(doc, kind, fmt, path, overrides=None):
        return {"document": doc, "format": fmt, "path": str(path), "options": {**(overrides or {})}}

    def wait_marker(c, marker, offset):
        until = time.monotonic() + 20
        while marker not in c.log_path.read_text(errors="replace")[offset:]:
            if time.monotonic() > until:
                raise AssertionError("missing " + marker)
            time.sleep(0.001)

    def parity(fmt, label, mix_op):
        hashes = {}
        for mode in ("fresh", "live"):
            c = client(mode, f"parity-{fmt}-{label}-{mode}")
            try:
                doc = opened(c)
                if mix_op is not None:
                    c.tool("score_edit", {"document": doc, "ops": [mix_op]})
                path = a.output / f"{fmt}-{label}-{mode}"
                c.tool("score_export", args(doc, "audio", fmt, path))
                hashes[mode] = hashlib.sha256(path.read_bytes()).hexdigest()
                if mode == "live":
                    # Changing per-export audio options must not contaminate a later render.
                    c.tool(
                        "score_export",
                        args(doc, "audio", fmt, path, {"reverb": True, "reverb_send": 0.8}),
                    )
                    c.tool("score_export", args(doc, "audio", fmt, path))
                    assert hashlib.sha256(path.read_bytes()).hexdigest() == hashes[mode]
            finally:
                c.close()
        return dict(
            format=fmt,
            mix=label,
            hashes=hashes,
            identical=len(set(hashes.values())) == 1,
        )

    if a.phase in ("all", "parity"):
        mixes = [
            ("default", None),
            (
                "mix",
                {
                    "op": "set_mix",
                    "master": {"volume_db": -6, "balance": 0.3},
                    "tracks": [{"part": 1, "volume_db": -3}],
                },
            ),
        ]
        cases = [(fmt, label, mix) for fmt in ("wav", "flac", "opus", "mp3") for label, mix in mixes]
        # Parity compares output hashes only, so its sessions may overlap; it
        # finishes before the timing and RSS sections below start.
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            results["parity"] = list(pool.map(lambda case: parity(*case), cases))

    if a.phase in ("all", "timing"):
        c = client("live", "reuse")
        try:
            doc = opened(c)
            # Remove and restore selection on the same Engine. A second distinct
            # SoundFont is not part of the pinned test assets.
            selected_path = a.output / "selection.wav"
            selection_args = args(doc, "audio", "wav", selected_path)
            c.tool("score_export", selection_args)
            selected_hash = hashlib.sha256(selected_path.read_bytes()).hexdigest()
            c.tool("runtime", {"soundfonts": []})
            assert c.tool("score_export", selection_args, False)["error"]["code"] == "Unsupported"
            c.tool(
                "runtime",
                {"soundfonts": [str(a.soundfont.resolve())]},
            )
            c.tool("score_export", selection_args)
            assert hashlib.sha256(selected_path.read_bytes()).hexdigest() == selected_hash
            results["selection_restore"] = "A / disabled / A: identical WAV"
            c.tool(
                "score_export",
                args(doc, "audio", "wav", a.output / "release.test-live-noncooperative.wav"),
            )
            results["release_hook_inert"] = True
            # A fresh session below retains a meaningful first-export measurement.
        finally:
            c.close()
        c = client("live", "reuse-first")
        try:
            doc = opened(c)
            for i in range(a.reuse_iterations):
                start = time.perf_counter()
                c.tool("score_export", args(doc, "audio", "wav", a.output / "reuse.wav"))
                results["reuse"].append(dict(ms=(time.perf_counter() - start) * 1000, rss=rss_bytes(c.p.pid)))
        finally:
            c.close()
        # One cold export, then the warm exports split into halves.
        mid = 1 + (len(results["reuse"]) - 1) // 2
        results["reuse_summary"] = dict(
            first_ms=results["reuse"][0]["ms"],
            warm_ms=summary([r["ms"] for r in results["reuse"][1:]]),
            first_half_rss=summary([r["rss"] for r in results["reuse"][1:mid]]),
            last_half_rss=summary([r["rss"] for r in results["reuse"][mid:]]),
        )
        for kind, fmt in [("audio", "wav"), ("render", "pdf"), ("score", "mscx")]:
            c = client("live", "cancel-" + kind, True)
            samples = []
            try:
                doc = opened(c)
                for i in range(30):
                    path = a.output / f"{kind}.test-live-cancel"
                    offset = len(c.log_path.read_text(errors="replace"))
                    ident = c.send(
                        "tools/call",
                        dict(name="score_export", arguments=args(doc, kind, fmt, path)),
                    )
                    wait_marker(c, "LIVE_CANCEL_POLL", offset)
                    start = time.perf_counter()
                    c.send("notifications/cancelled", dict(requestId=ident), True)
                    c.cancelled(ident, doc)
                    samples.append((time.perf_counter() - start) * 1000)

                    assert not path.exists()
                c.tool(
                    "score_export",
                    args(doc, "audio", "wav", a.output / f"recovery-{kind}.wav"),
                )
            finally:
                c.close()
            results["cancellation"].append(
                dict(
                    kind=kind,
                    phase="owner engine callback: poll 2 render / poll 8 audio or writer",
                    method="test-only hold at callback; notification write through cancellation response",
                    ms=summary(samples),
                    samples_ms=samples,
                )
            )
        # Audio keeps the production 5 s watchdog end to end; the others only
        # need the claim path, so they use the test-hook duration. Running the
        # three independent watchdog processes concurrently overlaps the 5 s
        # audio wait with the short render/score claims.
        short_watchdog = dict(
            ENGRAVE_MCP_TEST_WATCHDOG_MS="200",
            ENGRAVE_MCP_TEST_WATCHDOG_SETTLE_MS="40",
        )

        def run_watchdog(spec: tuple[str, str]) -> dict:
            kind, fmt = spec
            env = None if kind == "audio" else short_watchdog
            c = client("live", "watchdog-" + kind, True, extra_env=env)
            try:
                doc = opened(c)
                path = a.output / f"{kind}.test-live-noncooperative"
                ident = c.send(
                    "tools/call",
                    dict(name="score_export", arguments=args(doc, kind, fmt, path)),
                )
                wait_marker(c, "LIVE_NONCOOPERATIVE", 0)
                start = time.perf_counter()
                c.send("notifications/cancelled", dict(requestId=ident), True)
                response = c.receive(ident)
                elapsed = time.perf_counter() - start
                assert response.get("error", {}).get("code") == -32603, response
                if kind == "audio":
                    assert 4.9 <= elapsed < 6.5, elapsed
                else:
                    assert 0.18 <= elapsed < 2.0, elapsed
                assert c.p.wait(timeout=2) == 70
                assert not path.exists()
                return dict(kind=kind, seconds=elapsed, exit=70, response=response)
            finally:
                if c.p.poll() is None:
                    c.p.kill()
                    c.p.wait()
                c.log.close()

        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
            results["watchdog"] = list(pool.map(run_watchdog, [("audio", "wav"), ("render", "pdf"), ("score", "mscx")]))

    (a.output / "results.json").write_text(json.dumps(results, indent=2))
    if a.phase in ("all", "parity"):
        assert all(r["identical"] for r in results["parity"]), (
            "parity drift: inspect recorded hashes; do not regenerate pins"
        )
    if a.phase in ("all", "timing"):
        assert all(r["ms"]["p95"] <= 50 and r["ms"]["max"] <= 100 for r in results["cancellation"])
    if a.phase == "parity":
        print(json.dumps({"phase": "parity", "cases": len(results["parity"]), "identical": True}, indent=2))
    else:
        print(json.dumps({k: v for k, v in results.items() if k not in ("reuse", "parity")}, indent=2))


if __name__ == "__main__":
    main()
