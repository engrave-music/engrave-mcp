"""Verify tool registry regeneration, large UTF-8 descriptions and Bazel incremental builds."""

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

from engrave_mcp_testing.lane_runner import BUILD_PROFILES, build_profile
from engrave_mcp_testing.paths import REPO_ROOT


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--assets", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--profile", choices=BUILD_PROFILES)
    args = parser.parse_args()
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    binary = args.binary.resolve()
    build_dir = binary.parent
    profile = build_profile(REPO_ROOT, build_dir, args.profile or "release")
    if args.profile is not None and profile != args.profile:
        parser.error(f"--profile {args.profile} conflicts with the {profile} build directory")
    dump = build_dir / ("registry_dump.exe" if os.name == "nt" else "registry_dump")
    source = REPO_ROOT / "engrave_mcp/schema_defs.cpp"
    original = source.read_bytes()
    schema = REPO_ROOT / "engrave_mcp/tools.json"

    def description(tools):
        return next(tool["description"] for tool in tools if tool["name"] == "score_open")

    marker = "bazel schema regeneration 乐谱 " * 800
    expected = marker + description(json.loads(schema.read_bytes()))
    # Adjacent string literals keep the ToolDef initializer constexpr. Match the tool identity
    # so editorial changes to its description or position in the registry are harmless.
    changed_source, matches = re.subn(
        rb'(\{\s*"score_open"\s*,\s*)(?=")', lambda m: m[0] + b'"' + marker.encode() + b'" ', original
    )
    if matches != 1:
        raise RuntimeError("score_open ToolDef initializer is missing or ambiguous")
    environment = dict(os.environ)

    def run(name, command, expected=0, **kwargs):
        result = subprocess.run(
            command,
            cwd=REPO_ROOT,
            env=environment,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=240,
            **kwargs,
        )
        combined = result.stdout + result.stderr
        (output / f"{name}.log").write_text(combined, encoding="utf-8")
        if result.returncode != expected:
            raise AssertionError(f"{name}: exit {result.returncode}, expected {expected}: {result.stderr}")
        return combined

    def build(name):
        return run(
            name,
            [
                sys.executable,
                str(REPO_ROOT / "scripts/bbuild.py"),
                "--profile",
                profile,
                "--build-directory",
                str(build_dir),
                "-j",
                "4",
                "build",
                "registry_dump",
                "engrave_mcp",
            ],
        )

    generator = [
        sys.executable,
        str(REPO_ROOT / "tests/engrave_mcp_testing/generate_tool_schema.py"),
        "--dump",
        str(dump),
    ]

    try:
        source.write_bytes(changed_source)
        build("changed")
        run(
            "original-schema-rejected",
            [*generator, "--schema", str(schema), "--check"],
            expected=1,
        )
        generated = output / "regenerated.json"
        run("generate", [*generator, "--schema", str(generated), "--write"])
        run(
            "generated-schema-check",
            [*generator, "--schema", str(generated), "--check"],
        )
        registry = json.loads(generated.read_text(encoding="utf-8"))
        assert description(registry) == expected
        requests = [
            {
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2025-11-25",
                    "capabilities": {},
                    "clientInfo": {"name": "schema-test", "version": "1"},
                },
            },
            {"jsonrpc": "2.0", "method": "notifications/initialized"},
            {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
        ]
        live_res = subprocess.run(
            [str(binary), "--resources", str(args.assets.resolve())],
            cwd=REPO_ROOT,
            env=environment,
            input="".join(json.dumps(r) + "\n" for r in requests),
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=60,
        )
        (output / "live-list.log").write_text(live_res.stdout + live_res.stderr, encoding="utf-8")
        assert live_res.returncode == 0, live_res.stderr
        response = next(json.loads(line) for line in live_res.stdout.splitlines() if json.loads(line).get("id") == 2)
        assert description(response["result"]["tools"]) == expected
    finally:
        if source.read_bytes() != changed_source:
            raise RuntimeError("registry source changed during the test; refusing to overwrite it")
        source.write_bytes(original)
        build("restored")
    run("restored-schema-check", [*generator, "--schema", str(schema), "--check"])
    mtime_before = binary.stat().st_mtime_ns
    build("unchanged")
    assert binary.stat().st_mtime_ns == mtime_before, "no-op build restaged binary"
    report = {
        "registry_regenerated": True,
        "large_utf8_schema_roundtrip": True,
        "noop_build": True,
        "source_restored": True,
    }
    (output / "evidence.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
