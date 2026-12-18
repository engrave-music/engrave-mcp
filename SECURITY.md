# Security Policy

## Supported Versions

Security fixes are applied to the latest `0.1.x` release on `main`.

| Version | Supported |
| ------- | --------- |
| `0.1.x` | Yes       |

## Reporting a Vulnerability

Please **do not** report security vulnerabilities in public GitHub issues.

Use [GitHub Security Advisories](https://github.com/engrave-music/engrave-mcp/security/advisories/new)
for `engrave-music/engrave-mcp` to submit a private report. Include:

- A description of the issue and its impact (crash, memory corruption, arbitrary
  file access, denial of service, etc.).
- Minimal reproduction steps or a proof-of-concept input file (MSCZ, MusicXML,
  MIDI, Guitar Pro, MNX, or JSON-RPC payload).
- The `engrave-mcp --version` output and host OS/architecture.

We aim to acknowledge reports within 5 business days and coordinate disclosure
once a fix is available.

## Threat Model & Trust Boundaries

`engrave-mcp` is a native C++23 server intended to run locally under an MCP
client (Claude Desktop, Claude Code, Cursor, Codex, etc.). Keep the following
boundaries in mind when deploying it:

### 1. Native Parsers and Untrusted Score Files

`score_open` parses complex binary and XML formats (MSCZ/ZIP, MusicXML/MXL,
MIDI, Guitar Pro GP1–GP7/GPX/PTB, and MNX) in native C++ code. Although the
host and `engrave` engine enforce strict input size limits (8 MiB decoded /
64 MiB uncompressed local XML), structural quotas (64 parts, 128 staves,
4,096 measures, 64 MiB checkpoints per document), reject embedded images in
MSCZ/MusicXML, and are continuously tested under AddressSanitizer,
LeakSanitizer, UndefinedBehaviorSanitizer, and ThreadSanitizer in CI, native
parsers should still be treated as an attack surface when processing untrusted
files.

### 2. Filesystem Trust Boundary

`engrave-mcp` does **not** implement an in-server filesystem sandbox or enforce
deprecated MCP `roots`. It reads input files (`score_open`, `runtime`
`add_font`/`soundfonts`) and writes export outputs (`score_export`) at paths
requested by the MCP client using the operating-system permissions of the user
running the server.

When using `engrave-mcp` with untrusted prompts or untrusted score files:

- Rely on client-side tool approval prompts and OS-level sandboxing (containers,
  restricted user accounts, filesystem namespaces, or AppContainer/Job objects).
- Do not expose `engrave-mcp` directly over an unauthenticated network bridge.

### 3. Resource Quotas & Denial-of-Service Mitigation

The server enforces explicit bounds to contain runaway requests:

- 4 MiB JSON-RPC request line, 16 MiB response line, and 64 in-flight calls.
- Up to 16 open documents, 64 MiB of checkpoints per document, and 1,024 edit
  operations / insertions per batch.
- 1 GiB single-export staging limit, 2 GiB batch staging limit, and a 120 s
  default export deadline with cooperative cancellation and a 5 s watchdog.
