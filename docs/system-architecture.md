# fbme in the fbmcp-suite System Architecture

`fbme` is a Layer 1 native C++20 engine in `fbmcp-suite`. It provides archive inspection and extraction for the suite's ingestion agent (`fbmcp-w`), the control plane's workflow sandbox (`fbmcp-c`), and the local archive MCP server (`fbme-mcp`).

## Suite Position

```text
Layer 5: daph (Angular SPA) | fbmcp-docker (Compose, Caddy, Dockerfiles)
Layer 4: fbmcp-ai (fbmcp-assist, fbmcp-query, fbmcp-admin, fbmcp-houses-mcp, fbme-mcp, ...)
Layer 3: fbmcp-a (Auth/Keycloak) | fbmcp-c (Control Plane API) | fbmcp-crud | fbmcp-ml
Layer 2: fbmcp-w (NativeAOT Ingestion Agent) | fbmcp-plugs | fbmcp-l (Licensing & Integrity)
Layer 1: [ fbme ]  fbmp  fbma  fbmq  fbmdr   (Native C/C++ shared libraries)
```

`fbme` has no network stack and no database dependencies. It operates strictly on local archive files or in-memory buffers passed by its host process.

## Integration with `fbmcp-w`

`fbmcp-w` is a .NET 10 NativeAOT ingestion and workflow execution agent (`fbmcp`). It loads `fbme` through the `Fbmcp.Native` project (`fbmcp-w/src/Fbmcp.Native`):

1. **C# binding reference**: `Fbmcp.Native.csproj` directly references `$(FbmcpSrc)/fbme/bindings/csharp/Fbme/Fbme.csproj`.
2. **Startup loading**: `NativeLibraries.Initialize` (`Fbmcp.Native/NativeLibraries.cs`) loads `libfbme` (`libfbme.so`, `libfbme.dylib`, or `fbme.dll`) from `runtimes/<rid>/native/` or an explicit configured path, then sets `FBME_LIBRARY` so `Fbme.FbmeLibrary`'s `DllImportResolver` binds to the exact same handle.
3. **Version verification**: `Fbmcp.Native` embeds `versions.json` recorded at native build time and compares it against `fbme_version()`. A mismatch fails startup.
4. **Runtime attestation**: `Fbmcp.Native.csproj` passes `fbme/src/license/pubkeys.generated.h` as an `AdditionalFiles` input to `Fbmcp.Config.Integrity.Generators`. At startup, `NativeLibraries.Initialize` generates a 32-byte random nonce, calls `fbme_attest(nonce, out_mac)`, and verifies the returned SHA-512 MAC against the compiled-in public key and library version.
5. **Pipeline usage**: `fbmcp-w` workflows use `fbme` to scan ZIP/CAB archives (including nested archives), filter matched entries, and extract or stream bytes into `fbmp` (log/text parser) and `fbmdr` (rule/report engine) before pushing ingest segments over HTTP(S) to `fbmcp-c`.

## Integration with `fbmcp-c` Workflow Sandbox

`fbmcp-c` embeds the published `fbmcp-w` binary and its `runtimes/<rid>/native/` libraries (including `libfbme.so`) at `/app/fbmcp-w/fbmcp` inside the `fbmcp-c` container to execute workflow sandbox runs against uploaded or sample archive inputs.

## Integration with `fbme-mcp`

`fbmcp-ai/mcp/fbme-mcp` (`Fbmcp.FbmeMcp`) is a local MCP server that wraps `fbme` via its C# binding and exposes archive inspection and extraction tools (`Tools/ArchiveTools.cs`, `FbmeEngine.cs`) with path sandboxing (`PathGuard.cs`).

## Licensing and Integrity via `fbmcp-l`

- `fbmcp-l` (`Fbmcp.LicenseTool`) manages the Ed25519 keypairs, generates `src/license/pubkeys.generated.h`, and issues signed `FBM1` license files (`fbme.lic`).
- At runtime, `fbme` checks explicit `ContextOptions` (`license_text` / `license_path`), then `FBME_LICENSE`, then `FBME_LICENSE_FILE`, then standard `fbme.lic` paths (current working directory, directory next to `libfbme`, executable directory on macOS, `/etc/fbm/fbme.lic` on POSIX, or `%ProgramData%\fbm\fbme.lic` on Windows).
- Release packages can be signed and verified with `scripts/sign-manifest.mjs` and `scripts/verify-manifest.mjs`, which produce and validate Ed25519-signed `FBMINT1` `integrity.json` manifests over SHA-512 file digests.

## Packaging in `fbmcp-docker`

`fbmcp-docker/fbmcp-w/Dockerfile` builds `fbme` as part of the multi-architecture (`linux-x64` and `linux-arm64`) `fbmcp-w` image:

1. Copies the `fbme`, `fbmp`, `fbma`, `fbmq`, `fbmdr`, and `fbmcp-w` source trees into `/src` inside the `.NET 10 SDK` build stage (`mcr.microsoft.com/dotnet/sdk:10.0-noble`).
2. Runs `fbmcp-w/scripts/build-native.sh` to compile `libfbme.so` and the sibling native engines using CMake, Ninja, and Clang.
3. Publishes `Fbmcp.Cli` with `-p:FbmcpAot=true`, bundling `libfbme.so` into `/opt/fbmcp/runtimes/<rid>/native/libfbme.so`.
4. Copies `/opt/fbmcp/fbmcp` and `/opt/fbmcp/runtimes` into the `mcr.microsoft.com/dotnet/runtime-deps:10.0-noble` runtime stage and runs `/opt/fbmcp/fbmcp version --config /opt/fbmcp/smoke.json` to verify that all native libraries load cleanly.
5. In `docker-compose.yml`, the `fbmcp-w` container runs with `network_mode: "service:fbmcp-c"` and pushes ingested data to `http://127.0.0.1:5080`.
