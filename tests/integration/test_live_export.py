"""Live routing, revisions, cancellation, atomic publication, multi-page exports.

Use --binary engrave-mcp-test for the deterministic owner-queue cancellation seam.
"""

import argparse
import hashlib
import json
import re
import subprocess
import sys
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from engrave_mcp_testing.paths import REPO_ROOT
from engrave_mcp_testing.process_client import Client, export_args
from engrave_testing.golden import describe_pdf


def check_fail_on_loss(c: Client, out: Path) -> None:
    fixtures = REPO_ROOT / "vendor/engrave/engrave/tests/data/write470"
    doc = c.tool("score_open", {"path": str(fixtures / "four_flutes.mscx")})["document"]
    target = out / "four-flutes.mscz"
    args = export_args(doc, "mscz", target)
    args["options"] = {"native_version": "4.70", "fail_on_loss": False}
    warnings = c.tool("score_export", args)["export_warnings"]
    assert len(warnings) == 4 and all(w["code"] == "B470_INSTRUMENT_GROUP_NAME_DROPPED" for w in warnings)
    assert zipfile.is_zipfile(target)

    args["options"]["fail_on_loss"] = True
    target.write_bytes(b"original")
    for existing in (True, False):
        if not existing:
            target.unlink()
        error = c.tool("score_export", args, False)["error"]
        assert error["code"] == "Unsupported", error
        assert "fail_on_loss" in error["message"] and "export_score_with_warnings" not in error["message"]
        assert error["export_warnings"] == warnings
        assert not error.get("published_artifacts")
        assert target.read_bytes() == b"original" if existing else not target.exists()
        assert not list(out.glob(".engrave-stage-*"))
    c.tool("score_close", {"document": doc})

    # Invalid ties always refuse export, even when loss would otherwise be allowed.
    doc = c.tool("score_open", {"path": str(fixtures / "ties_mismatched.mscx")})["document"]
    args = export_args(doc, "mscz", out / "invalid-ties.mscz")
    args["options"] = {"native_version": "4.70"}
    failure = c.tool("score_export", args, False)["error"]
    assert failure["code"] == "Unsupported" and failure["export_warnings"][0]["code"] == "B470_INVALID_TIE"
    args["options"]["fail_on_loss"] = True
    assert c.tool("score_export", args, False)["error"] == failure
    c.tool("score_close", {"document": doc})


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--binary", type=Path, required=True)
    p.add_argument("--resources", type=Path, required=True)
    p.add_argument("--output", type=Path, required=True)
    p.add_argument("--soundfont", type=Path, default=None)
    p.add_argument(
        "--phase",
        choices=("all", "main", "publication_cancel"),
        default="all",
        help="phase to run: publication_cancel (timing-isolated watchdog check), main, or all",
    )
    a = p.parse_args()
    if a.phase != "publication_cancel" and a.soundfont is None:
        p.error("--soundfont is required unless --phase publication_cancel")
    a.output = a.output.resolve()
    a.output.mkdir(parents=True, exist_ok=True)

    def subscript_cmd(script: str, subdir: str, extra: tuple[str, ...] = ()) -> list[str]:
        return [
            sys.executable,
            str(REPO_ROOT / "tests/integration" / script),
            "--binary",
            str(a.binary),
            "--resources",
            str(a.resources),
            "--output",
            str(a.output / subdir),
            *extra,
        ]

    if a.phase in ("all", "publication_cancel"):
        # Run cancellation timing sub-script alone so its watchdog window stays uncontended.
        subprocess.run(subscript_cmd("test_live_publication_cancel.py", "publication-cancel"), check=True)
        if a.phase == "publication_cancel":
            return

    parallel_scripts = (
        ("test_live_publication_limits.py", "publication-limits", ()),
        ("test_destination_errors.py", "destination-errors", ("--soundfont", str(a.soundfont.resolve()))),
        ("test_live_path_utf8.py", "path-utf8", ()),
        ("test_live_report_delivery.py", "report-delivery", ()),
    )

    def run_subscript(spec: tuple[str, str, tuple[str, ...]]) -> subprocess.CompletedProcess[str]:
        return subprocess.run(subscript_cmd(*spec), capture_output=True, text=True)

    with ThreadPoolExecutor(max_workers=4) as pool:
        completed = list(pool.map(run_subscript, parallel_scripts))
    failed: subprocess.CompletedProcess[str] | None = None
    for res in completed:
        if res.stdout:
            sys.stdout.write(res.stdout)
        if res.stderr:
            sys.stderr.write(res.stderr)
        if res.returncode != 0 and failed is None:
            failed = res
    if failed is not None:
        raise subprocess.CalledProcessError(failed.returncode, failed.args, output=failed.stdout, stderr=failed.stderr)
    results = {}
    for mode in (None,):
        out = a.output / (mode or "default")
        c = Client(a.binary, a.resources, out, mode)
        doc = c.tool("score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx")})[
            "document"
        ]
        for fmt, dest in [
            ("pdf", out / "missing-parent" / "out.pdf"),
            ("svg", out / "missing-directory"),
        ]:
            created = c.tool("score_export", export_args(doc, fmt, dest))
            assert all(Path(item["path"]).is_file() for item in created["artifacts"]), created
        hashes = {}
        for fmt in ("mscz", "mscx", "musicxml", "mxl", "midi", "pdf", "svg", "png"):
            path = out / fmt
            if fmt in ("svg", "png"):
                path.mkdir(exist_ok=True)
            args = export_args(doc, "svg" if fmt == "png" else fmt, path)
            args["format"] = fmt
            if fmt in ("mscx", "musicxml", "mxl", "midi"):
                args["options"] = {}
            r = c.tool("score_export", args)
            artifact = Path(r["artifacts"][0]["path"])
            content = artifact.read_bytes()
            if fmt == "mscx":
                assert b'<museScore version="4.70">' in content
            if fmt in ("mscz", "mxl"):
                with zipfile.ZipFile(artifact) as archive:
                    content = b"".join(name.encode() + archive.read(name) for name in sorted(archive.namelist()))
            if fmt == "pdf":
                content = re.sub(
                    rb"/(CreationDate|ModDate) \(D:[^)]*\)",
                    rb"/\1 (D:normalized)",
                    content,
                )
            hashes[fmt] = hashlib.sha256(content).hexdigest()
            args["expected_revision"] = "999"
            assert c.tool("score_export", args, False)["error"]["code"] == "RevisionConflict"
        refused = export_args(doc, "mscz", out / "refused.mscz")
        refused["options"]["native_version"] = "4.90"
        failure = c.tool("score_export", refused, False)
        assert failure["error"]["code"] == "Unsupported", failure
        assert "export_warnings" in failure["error"]
        assert not (out / "refused.mscz").exists()
        check_fail_on_loss(c, out)
        positions = out / "positions.json"
        c.tool(
            "score_export",
            {"document": doc, "format": ("measure" + "_positions"), "path": str(positions)},
        )
        hashes["positions"] = hashlib.sha256(positions.read_bytes()).hexdigest()
        outline = c.tool("score_read", {"document": doc, "mode": "outline", "include_ids": True})["outline"]
        measure = outline["measures"][0]["id"]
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
        r = c.tool("score_export", export_args(doc, "svg", pages, True))
        assert len(r["artifacts"]) >= 2
        # Failure on page 2 preserves page 1 and reports it, no staged leftovers.
        partial = out / "partial"
        partial.mkdir(exist_ok=True)
        (partial / "page-0002.svg").mkdir(exist_ok=True)
        r = c.tool("score_export", export_args(doc, "svg", partial, True), False)
        assert r["error"]["code"] == "Io", r
        assert r["error"]["published_artifacts"] == [str((partial / "page-0001.svg").resolve()).replace("\\", "/")], r
        assert not list(partial.glob(".engrave-stage-*"))
        c.tool("score_export", export_args(doc, "pdf", out / "multi.pdf", True))
        assert describe_pdf(out / "multi.pdf")["pages"] >= 2
        # Queue an export behind a barrier-held owner task, cancel before engine use.
        owner_barrier = out / "release-owner"
        owner_barrier.unlink(missing_ok=True)
        sleeper = c.send("tools/call", {"name": "test_owner_sleep", "arguments": {"barrier": str(owner_barrier)}})
        try:
            deadline = time.monotonic() + 30
            while not c.tool("test_owner_state", {})["busy"]:
                assert time.monotonic() < deadline, "owner sleep did not start"
                time.sleep(0.001)
            dest = out / "cancel.pdf"
            ident = c.send(
                "tools/call",
                {"name": "score_export", "arguments": export_args(doc, "pdf", dest)},
            )
            c.send("notifications/cancelled", {"requestId": ident}, True)
            deadline = time.monotonic() + 30
            while "CANCEL_HANDLED" not in c.log_path.read_text(encoding="utf-8", errors="replace"):
                assert time.monotonic() < deadline, "queued export cancellation not handled"
                time.sleep(0.001)
            c.cancelled(ident)
        finally:
            owner_barrier.touch()
        sleeper_msg = c.receive(sleeper)
        assert "result" in sleeper_msg, sleeper_msg
        assert sleeper_msg["result"]["structuredContent"] == {"ok": True, "barrier": str(owner_barrier)}, sleeper_msg
        assert not dest.exists()
        # PNG renders up to 16 pages per engine call; crossing a batch boundary
        # must give the same bytes as one call per page.
        c.tool("score_edit", {"document": doc, "ops": [{"op": "insert_measures", "count": 20}]})
        measures = c.tool("score_read", {"document": doc, "mode": "outline", "include_ids": True})["outline"][
            "measures"
        ]
        breaks = [{"op": "set_break", "measure": m["id"], "kind": "page", "on": True} for m in measures[:20]]
        c.tool("score_edit", {"document": doc, "ops": breaks})
        page_count = c.tool("score_layout", {"document": doc, "mode": "pages"})["page_count"]
        assert page_count > 16, page_count
        batched = out / "png-batched"
        batched.mkdir(exist_ok=True)
        r = c.tool(
            "score_export",
            {"document": doc, "format": "png", "path": str(batched), "options": {"dpi": 36}},
        )
        assert [Path(a["path"]).name for a in r["artifacts"]] == [f"page-{i:04d}.png" for i in range(1, page_count + 1)]
        for page in range(page_count):
            single = out / f"png-single-{page}"
            single.mkdir(exist_ok=True)
            c.tool(
                "score_export",
                {
                    "document": doc,
                    "format": "png",
                    "path": str(single),
                    "options": {"dpi": 36, "first_page": page + 1, "last_page": page + 1},
                },
            )
            name = f"page-{page + 1:04d}.png"
            assert (single / name).read_bytes() == (batched / name).read_bytes(), name
        phases = c.close()
        modes = {x["mode"] for x in phases}
        assert modes == {"live"}, modes
        results[mode or "default"] = hashes
    # Test-only binary: fail the shared pre-rename flush in both callers.
    for mode in ("live",):
        for seam in ("FILE_FLUSH", "STAGING") if mode == "live" else ("FILE_FLUSH",):
            key = "ENGRAVE_MCP_TEST_FAIL_" + seam
            c = Client(a.binary, a.resources, a.output / (mode + "-" + seam), mode, extra_env={key: "1"})
            doc = c.tool(
                "score_open", {"path": str(REPO_ROOT / "vendor/engrave/tests/data/inputs/golden/repeat70.mscx")}
            )["document"]
            dest = a.output / (mode + "-" + seam) / "old.pdf"
            for existing in (False, True):
                if existing:
                    dest.write_bytes(b"old destination")
                else:
                    dest.unlink(missing_ok=True)
                failure = c.tool("score_export", export_args(doc, "pdf", dest), False)
                assert failure["error"]["code"] == "Io", failure
                assert not failure["error"].get("published_artifacts"), failure
                assert dest.read_bytes() == b"old destination" if existing else not dest.exists()
                assert not list(dest.parent.glob(".engrave-stage-*"))
            c.close()
    (a.output / "comparison.json").write_text(json.dumps(results, indent=2))
    print("complete: live export passed; render hash differences retained in comparison.json")


if __name__ == "__main__":
    main()
