<!-- Copyright (c) 2026 Ioannis Brant-Ioannidis. SPDX-License-Identifier: MIT -->

# The fbmcp system, and where fbme fits

fbmcp finds files inside archives, parses the logs in them, and reports the records. It is built from seven repositories.

| Repository | What it is | Language |
|---|---|---|
| **fbme** (this one) | Extracts only the wanted files from ZIP and CAB archives, including archives inside archives. | C++20 library with a C API |
| **fbmp** | Parses log files of any format into one record shape (a timestamp plus key-value attributes) and filters them. | C++20 library with a C API |
| **fbmdr** | Turns JSON or NDJSON records into typed columns and reports them to CSV, JSON, XLSX, SQLite, DuckDB or HTTP APIs. | C++17 library with a C API |
| **fbmcp-w** | The agent. It runs workflows: fbme extracts, fbmp parses, fbmdr reports. It has a CLI, a hash-chained audit trail, and a remote mode. | .NET 10 |
| **fbmcp-c** | The server. It gives agents their config and work, receives run events and results, stores rows and summaries in PostgreSQL, and serves the portal. | ASP.NET Core, .NET 10 |
| **daph** | The portal: graphs of rows and summaries, and the settings (workflows, agents). | Angular single-page app |
| **fbmcp-ai** | AI access: the MCP server fbmcp-query answers questions such as "errors per terminal last week" from fbmcp-c's data. Read-only, keeps no data. | ASP.NET Core, .NET 10 |

## How they connect

```
  archives ──▶ fbme ──bytes or byte ranges──▶ fbmp ──records──▶ fbmdr ──▶ CSV, SQLite, ...
               ▲  C API (P/Invoke)              ▲                  ▲  └──HTTP ingest──┐
               └───────────────── fbmcp-w (agent) ─────────────────┘                 ▼
                                      │  agent API (HTTPS): config, work leases,  fbmcp-c ◀── operator API ── daph
                                      └─ run events, audit trail ───────────────▶  (PostgreSQL)    (/api/v1/)
                                                                                     ▲
                                                       AI assistants ── MCP ──▶ fbmcp-query (fbmcp-ai, read-only)
```

- **fbme, fbmp and fbmdr are libraries.** They have no network code of their own, except fbmdr's HTTP reporter. They do not depend on each other.
- **fbmcp-w loads the three libraries** through their C APIs with P/Invoke (`fbmcp-w/src/Fbmcp.Native/Fbme/FbmeInterop.cs` mirrors `include/fbme/fbme_c.h` field by field).
- **fbmcp-w talks to fbmcp-c** over its agent API (`fbmcp-c/docs/api/agent.openapi.json`).
- **fbmdr's HTTP reporter** can send rows and summaries to fbmcp-c's ingest API.
- **daph** reads and writes only through fbmcp-c's operator API (`/api/v1/`).
- **fbmcp-query**, the MCP server in fbmcp-ai, only reads that same API. It keeps no data, never talks to agents, and calls fbmcp-c as the signed-in user: Keycloak exchanges the user's token for one meant for fbmcp-c, so fbmcp-c still decides what each user may read. See [fbmcp-query](../../fbmcp-ai/mcp/fbmcp-query).
- A separate repository, **fbmcp-l**, defines the `FBM1` license tokens and issues them. fbme, fbmp, fbmcp-w, fbmcp-c and daph check them. See [features/licensing.md](features/licensing.md).

## fbme's place

fbme is the first stage of every workflow. fbmcp-w sends it one request per run step: the archives, the archive kind, a folder inside the archives, and a file pattern. fbme answers with a Manifest (one record per matching file) and, depending on the output mode, the files' bytes.

fbmcp-w picks one of four extraction strategies (`fbmcp-w/src/Fbmcp.Pipeline/Extraction.cs`):

| fbmcp-w strategy | fbme output mode | How fbmp reads the file |
|---|---|---|
| `locations` | Locations | fbmp reads the byte ranges itself: stored data in place, Deflate data with its own decoder. |
| `auto` (default) | Locations first, then Callback for the rest | Like `locations`; files fbmp cannot read in place (MSZIP, LZX, Deflate64, nested) are fetched with one Callback request. |
| `callback` | Callback, in pieces | Each file is streamed into fbmp piece by piece. fbmp's "stop" answers map onto fbme's `CallbackAction`. |
| `folder` | Folder | fbmp parses the files fbme wrote to disk. |

fbmp was designed to take every fbme output directly: byte ranges, deflate ranges, and pieces fed one at a time (`fbmp/include/fbmp/fbmp.h`). fbmp's callback actions map one to one onto fbme's (`kSkipRestOfInput` is fbme's `kSkipRestOfFile`, and so on).

For how fbme is built inside, see [architecture.md](architecture.md).
