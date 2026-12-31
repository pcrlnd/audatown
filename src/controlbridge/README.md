# Local control for Windows x64

The CMake option `AU_BUILD_CONTROL_BRIDGE` defaults to `OFF`. Add `-DAU_BUILD_CONTROL_BRIDGE=ON` to a Windows x64 editor build with `au3-audio-io` to include the host. A viewer, AI model, Python runtime and network server are all optional external clients. The editor has no dependency on their builds.

## Installation and access

Use the [companion build instructions](https://github.com/HauteIO/audatown-bridge#build) to stage a test copy. For desktop startup, place a trusted `AudioControlBridge.dll` and `AudioControl.json` beside `Audatown4.exe`. The manifest contains `format` 1, `bridgeSha256` with the expected DLL digest and `defaultAccess`. Keep the installation directory trusted. A digest only pins the library to the supplied manifest.

On a fresh profile the manifest can enable at most `transport`. The supplied staging script defaults to `off`. Select access in **Preferences > General > AudioControl** and restart the editor. `AudioControl/ExtendedStartup` is separate from the earlier rename-only preference. These grants are cumulative for clients trusted with that session.

| Access | What a client can do |
| --- | --- |
| `read` | Inspect tracks, clips, effects, command descriptions, transport, mix, meters, visible time and timeline events. Read the playback clock. |
| `transport` | Seek, pause, resume, stop, change a selection, loop or visible range. |
| `edit` | Bind persistent track keys, set RGB, mute and solo, import and render CAF, inspect or cancel transfers, save projects and preview, apply or undo splits. Renaming a clip requires local confirmation. |
| `audio` | Read mono or stereo sample windows, upload replacements and preview, apply, discard or undo a batch. This grant also allows file operations. |

Keep session descriptors private. Grant only the access needed. A trusted local launcher can also start a dedicated session with an explicit access level. After the authorized project closes, establish a new session. Reconnect using the project identity and unique track keys, never track order. The `meta3duid` project attribute preserves keys from earlier projects.

## Client contract

1. Call `session.get` with an empty parameter object. Pass the decimal session ID to `bridge.capabilities` even before a project opens.
2. Check `abi`, protocol versions in `services`, `limits` and the effective `allowed` list. The 22 core methods include three available before opening a project. With a project, pass both IDs to `control.capabilities` and `audio.capabilities`. Their method lists and permissions are independent of the legacy core grants. Ignore unknown optional fields, services and feature bits.
3. Use the [13 track and file operations](https://github.com/HauteIO/audatown-bridge/blob/main/CONTROL.md) and [seven audio operations](https://github.com/HauteIO/audatown-bridge/blob/main/AUDIO.md) only within their advertised limits. Stop playback before PCM transfers and edits. The host checks session, project and revision. Use a fresh request key per intent. Never automatically repeat a write after losing a response.
4. Start `timeline.events` without a cursor, take a snapshot, then page from the returned cursor to the head. Refresh the snapshot on reset. These coalesced events are independent of the playback clock. Check stream, project, epoch, validity and gap flags when following playback. The clock estimates output time. Device and display latency need separate measurement.
5. For PCM edits, review the target and sample range before applying the immutable plan. The client must enforce human approval for AI actions. A batch produces one native undo step. Targeted undo requires the matching latest history entry. One transfer holds at most 1,048,576 frames. Buffers and plans share a 64 MiB retained storage limit. Up to eight plans of at most 128 operations expire after five minutes.

## Extending a client

The [C ABI](ac_abi_01.h) exposes `ac_bridge_open_0` with a fixed 0.1 prefix. Both sides validate sizes, version and callbacks. Larger tables keep the existing prefix. Project operations run on the editor thread. The audio callback never invokes the DLL.

A new viewer, transport protocol or AI workflow can reuse existing services via `post` and `read_next`. To replace a compatible DLL, close Audatown and update its pinned digest. Native layout changes require negotiation. A new editor operation outside the services requires an editor change. `commands.list` is descriptive and grants no arbitrary execution.

## Verify the native contract

From a Visual Studio x64 developer prompt at the editor root, run

```powershell
cmake -S tools/tests/controlbridge -B build/control-checks -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/control-checks
ctest --test-dir build/control-checks --output-on-failure
```

These tests cover ABI compatibility, partial buffers, loops, seeks, project changes and PCM24 conversion without Qt, a DLL or an audio device. The [companion checks](https://github.com/HauteIO/audatown-bridge#verify) exercise real editor sessions with disposable projects.
