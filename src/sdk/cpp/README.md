# Portable C++ SDK

The C++17 SDK implements protocol 0.1 alongside the existing .NET SDK. Linux and
ESP32 compile the **same protocol and executor sources**. This is a native SDK,
not a port of the .NET runtime. Build-time modules and runtime resource budgets
are independent.

| Target | `full` desktop | `executor` desktop | ESP-IDF component |
| --- | --- | --- | --- |
| `nodedeck_protocol` | Yes | Yes | Yes |
| `nodedeck_executor` | Yes | Yes | Yes |
| `nodedeck_client` | Yes | No | No |
| `nodedeck_node` | Yes | No | No |
| TCP development transport | Yes | Yes | Yes, lwIP |
| Platform adapter | Linux/Windows | Linux/Windows | ESP-IDF/FreeRTOS |

The ESP-IDF component has an explicit source list excluding the client, node and
desktop adapter. It does not rely on a runtime role flag or linker dead stripping.
The full build exposes the client and routing-node libraries separately; Linux
applications can link only the executor if that is all they need.

## Desktop build

Requires CMake 3.20+, a C++17 compiler and Git. The initial configure fetches
nlohmann/json 3.11.3. For an offline build, supply its source checkout with
`-DFETCHCONTENT_SOURCE_DIR_NODEDECK_JSON=/absolute/path/to/json-3.11.3`.

```sh
cmake -S src/sdk/cpp -B src/sdk/cpp/build/full -DNODEDECK_PROFILE=full -DCMAKE_BUILD_TYPE=Release
cmake --build src/sdk/cpp/build/full --config Release -j
ctest --test-dir src/sdk/cpp/build/full -C Release --output-on-failure

cmake -S src/sdk/cpp -B src/sdk/cpp/build/executor -DNODEDECK_PROFILE=executor -DCMAKE_BUILD_TYPE=Release
cmake --build src/sdk/cpp/build/executor --config Release -j
ctest --test-dir src/sdk/cpp/build/executor -C Release --output-on-failure
```

Run the example with a nonempty secret supplied by the host:

```sh
export NODEDECK_SECRET='your-development-secret'
src/sdk/cpp/build/full/nodedeck_gateway 127.0.0.1 5050
```

Windows multi-configuration builds place executables in `Release/`. The example
publishes `device.echo({message: string})`, with gateway ID `cpp-executor`.
To accept a phone on a trusted development LAN, explicitly bind `0.0.0.0`.

The full example also supports a node with one configured peer:

```sh
export NODEDECK_PEER_SECRET='peer-development-secret'
src/sdk/cpp/build/full/nodedeck_gateway 127.0.0.1 5051 cpp-executor 127.0.0.1 5050
```

The node ID is `cpp-node`. Library users can register multiple `Peer` instances,
each providing a channel factory. Each upstream session selects its own peer;
requests retain their IDs and device identity, receive a separate downstream
token, and carry the bounded route history. Selection and return commands request
a catalog refresh. There is no automatic command replay or failover.

## ESP32 build

Use ESP-IDF 5.4.x and the project at `src/examples/esp32-executor`:

```sh
cd src/examples/esp32-executor
idf.py set-target esp32
idf.py menuconfig
idf.py build
idf.py -p PORT flash monitor
```

Under **NodeDeck example**, set SSID, Wi-Fi password, gateway secret, a unique
gateway ID, and an SNTP server reachable from the device. `sdkconfig` contains
credentials and is ignored by Git. Do not distribute one shared production
secret in all firmware images. No credentials are printed by the example.
Provisioned strings in the NVS namespace `nodedeck` (`ssid`, `password`, `secret`,
`gateway_id`) override menuconfig defaults. They can be provisioned by the host
application or an NVS partition image. Empty default credentials do not remove
the executor from the firmware: settings are read at runtime before startup.

The sample waits for an IP address and UTC clock synchronization, then starts
port 5050 and publishes `device.ping`. A local SNTP server works without Internet;
an application can instead initialize UTC from an RTC. Token lifetimes and cache
expiry use monotonic time, so later UTC adjustments cannot extend those timers.

For integration into another firmware, add
`src/sdk/cpp/ports/esp-idf/nodedeck` to `EXTRA_COMPONENT_DIRS`, enable
`CONFIG_COMPILER_CXX_EXCEPTIONS=y`, and link the `nodedeck` component. The host
initializes its network and UTC clock before serving requests. The provided random
adapter requires an active Wi-Fi/Bluetooth entropy source; hosts using a different
network setup must supply an appropriate cryptographic token generator.

## Commands and concurrency

```cpp
nodedeck::Executor gateway("my-device", "My device", secret, platform, limits);
nodedeck::Command ping;
ping.id = "device.ping";
ping.title = "Ping";
ping.handler = [](const nodedeck::Json&) { return nodedeck::Json::object(); };
gateway.add(std::move(ping));
nodedeck::serve_tcp(gateway, 5050, "0.0.0.0");
```

Descriptors and values follow NodeDeck's restricted schema, not general JSON
Schema. Both command roots must be objects. Argument validation rejects unknown
properties, null, incorrect types and out-of-range integers. String lengths count
Unicode code points. The parser rejects duplicate keys and invalid UTF-8.

One event loop owns each `Gateway`/`Client`. Call `receive`, `tick`, `add` and
`close` only from that owner. The TCP adapter does this automatically. Do not call
gateway methods from command handlers. Availability policies run on the event
loop and must return promptly. Handlers run on desktop threads or FreeRTOS tasks;
their dependencies must support concurrency and outlive pending work.

Commands return `accepted` after reserving an operation and deduplication record,
then complete through `operation.get`. Even fast handlers use this path. This
keeps networking and heartbeat independent of command execution. A handler should
finish in bounded time; cancellation is not defined by protocol 0.1. Destroying a
gateway does not cancel side effects already dispatched. A weak completion mailbox
prevents workers from accessing a destroyed gateway.

## Resource budgets

`Limits` configures message size, connections, commands, operation slots, cache
entry count, serialized cache byte budget, retention, polling and heartbeat.
ESP32 defaults to 16 KiB messages, and the sample allows one connection, two
operations and eight deduplication records. Desktop applications can raise these
limits without modifying the protocol implementation.

The serialized cache budget is **not a heap-size guarantee**: JSON DOM nodes,
strings, worker stacks, Wi-Fi/lwIP and TLS all require additional memory. Measure
free/minimum heap and task stack watermarks with the intended command schemas and
hardware. Each ESP32 handler task currently has an 8 KiB stack; adjust the platform
adapter for handlers needing more. Large payload workloads may need PSRAM or a
streaming JSON implementation. Parsing depth is bounded at 32 and descriptor depth
at 16. No allocation of a 256 KiB frame is required by this executor profile.

The current .NET client requires at least 16 KiB in `hello`. This SDK advertises
the configured limit and enforces it in both directions. Catalogs must fit one
message; protocol 0.1 has no pagination. Registration checks catalog size, and
oversized responses fail with `message_too_large`.

Deduplication uses `(subject, device ID, request ID)` and structural payload
comparison. Active operations are never evicted by TTL. At capacity, new work is
rejected instead of deleting a still-guaranteed record. Cache and operation state
are volatile; restart may leave an action's outcome unknown. Retention settings
are advertised to clients. Shared-secret login creates the `operator` subject;
multiple independent authorization scopes require a separate auth provider.

## Transport and current scope

TCP matches the existing development profile: UTF-8 JSON plus LF, optional CRLF
on input, fragmented/coalesced reads, no TLS. Use it only for development networks.
For production, implement a secure authenticated transport on both peers. `Gateway`
and `Channel` isolate transport concerns; a BLE adapter can reuse `Framer`, but
**an ESP32 BLE adapter is not included** in this change.

The executor currently supplies an empty declarative UI, commands and operations.
Clients can render command buttons from capabilities. Binary resources and optional
extensions are not embedded in the JSON stream. The portable node connects peers
on selection; desktop .NET additionally has periodic metadata/health discovery
and its existing configuration/logging facilities. The C++ node's synchronous
downstream channel calls have a 15-second timeout and should be hosted separately
from latency-critical control loops. `full` means all portable role modules are
built; it does not mean all .NET convenience APIs have been duplicated.

## Verification

`nodedeck_tests` exercises framing, strict JSON, resource limits, session replacement,
heartbeat during execution, operation retention, idempotency across reconnects,
client handshake and node routing. The .NET interoperability executable uses the
real `NodeDeckClientConnection` and validators against a running C++ gateway:

```sh
NODEDECK_SECRET=interop-secret src/sdk/cpp/build/full/nodedeck_gateway 127.0.0.1 15050
dotnet run --project src/sdk/cpp/tests/dotnet-interop -- 15050
```

For a running node using the same upstream secret, append `--node`. CI builds
both desktop profiles on Linux, runs their tests and TCP interoperability, and
cross-compiles the ESP32 example. Hardware radio behavior and actual ESP32 heap
headroom still require a flashed-device test.

The ESP-IDF 5.4.2 / ESP32 cross-build with these defaults produces a 1,042,432-byte
application image (32% of the 1500 KiB app partition remains free). Its static DRAM
usage is 34,332 bytes and IRAM usage is 96,630 bytes. These linker figures exclude
runtime heap and worker stacks. CI checks the ELF symbols to ensure the executor
is actually linked and the client and routing-node code are absent.
