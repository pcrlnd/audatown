# Local control host for Windows x64

The CMake option `AU_BUILD_CONTROL_BRIDGE` defaults to `OFF`. The host requires a trusted companion DLL with a matching digest and an explicit access setting. A fresh manifest can default to off, read only or transport. Only the operator can grant editing. See the [companion build and test instructions](https://github.com/HauteIO/audatown-bridge#build).

## Discover capabilities

Call `session.get` with an empty parameter object. Pass the returned decimal session ID to `bridge.capabilities` even when no project is open.

```json
{"method":"bridge.capabilities","params":{"sessionId":"123"}}
```

- `abi` identifies the DLL boundary. `version` identifies this discovery response. `services` maps each advertised service to its own protocol version. Ignore unknown services, feature bits and optional fields.
- `methods` lists implemented core requests. `allowed` lists the subset authorized in the current project scope. Runtime checks such as playback state, revision and local confirmation still apply. A command in `commands.list` is descriptive and does not grant execution.
- `limits` reports the message, pagination, event retention and clock capacities. `bridge.info` provides live counters. If an event sequence has a gap, reread state. Read the clock independently of control traffic.
- After closing the authorized project, start a new trusted session. Do not retry a write with an unknown outcome. Keep session descriptors private.

The C structures use a fixed 0.1 prefix. Both sides validate sizes, version and required callbacks. Larger tables keep the existing prefix. New JSON services can use the existing queues. A change to native layouts or semantics requires separate negotiation. All project operations run on the editor thread. The audio callback never invokes the DLL.

## Verify the ABI

From a Visual Studio x64 developer prompt at the editor root, run

```powershell
cl /std:c11 /W4 /WX /I src/controlbridge tools/tests/control_abi.c
.\control_abi.exe
```

This test requires no DLL, Qt or audio device. The companion repository exercises actual load, quiesce, unload, clock discontinuities and project permissions using isolated sessions.
