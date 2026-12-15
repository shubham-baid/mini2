# Mini2 Build and Run Guide

C++17 distributed shared-memory library with blocking/async operations and FIFO, DRR, and SCRR scheduling.

## 1. Install dependencies

Required: a C++17 compiler, CMake 3.16+, gRPC C++, and Protobuf. Python 3 is needed for tests. Install gRPC and Protobuf together.

**macOS:** install Apple's command-line tools if needed, then:

```sh
xcode-select --install
brew install cmake grpc protobuf python
```

**Ubuntu / Debian:**

```sh
sudo apt update
sudo apt install build-essential cmake libgrpc++-dev libprotobuf-dev protobuf-compiler protobuf-compiler-grpc python3
```

**Windows:** install Visual Studio Build Tools with **Desktop development with C++**, CMake, Git, and Python 3. In Developer PowerShell, set up [vcpkg](https://learn.microsoft.com/en-us/vcpkg/get_started/get-started), or use your existing installation:

```powershell
git clone https://github.com/microsoft/vcpkg.git "$env:USERPROFILE/vcpkg"
& "$env:USERPROFILE/vcpkg/bootstrap-vcpkg.bat"
& "$env:USERPROFILE/vcpkg/vcpkg.exe" install grpc:x64-windows
```

## 2. Configure and compile

Run commands from the project root. **macOS/Linux:**

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel 2
```

**Windows with vcpkg:**

```powershell
cmake -S . -B build "-DCMAKE_TOOLCHAIN_FILE=$env:USERPROFILE/vcpkg/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build --config Release --parallel 2
```

On Windows with Visual Studio, replace `./build/NAME` below with `.\build\Release\NAME.exe`, and `python3` with `python`. CMake generates protocol files automatically. Configure with `-DBUILD_TESTING=OFF` to omit tests and their Python requirement.

The library output is `build/libdsm.a` on macOS/Linux or `build/Release/dsm.lib` with Visual Studio. To build just the library, add `--target dsm` to the build command.

## 3. Run the tests

```sh
ctest --test-dir build -C Release --output-on-failure
```

Tests cover region operations, ownership/configuration, async lifetimes, errors, deadlines, queue limits, metrics, scheduler traces, and real two-process operations under all three policies. They use temporary loopback ports and clean up their processes.

## 4. Run the basic examples

[blocking_basic.cc](examples/blocking_basic.cc) and [async_basic.cc](examples/async_basic.cc) perform the same operations directly in `main`, with error checks and no console wrappers.

Start the owner in **Terminal 1**:

```sh
./build/blocking_demo examples/peer1.conf
```

Wait for `READY 1`. Run either example in **Terminal 2**:

```sh
./build/blocking_basic examples/peer0.conf
# Or, after restarting the owner to clear its memory:
./build/async_basic examples/peer0.conf
```

Both print `Read bytes: 7 8` and `Counter before increment: 42`; the final counter is 43. `counter` hashes to peer 1 for these peer IDs, so the operations are remote. Restart Terminal 1's owner before running the other example because both create the same named region.

Blocking calls return results directly. Async calls return futures: the example waits for the initial write, then submits an independent read and increment before collecting both results. Keep Node alive until pending operations finish. These small programs demonstrate API usage, not performance differences.

## 5. Run the interactive demos

`blocking_demo` is the **blocking interactive console** and can also act as a quiet memory owner. `async_demo` is the **async interactive console**. With a fresh Terminal 1 owner, choose one in Terminal 2:

```sh
./build/blocking_demo examples/peer0.conf
# Or:
./build/async_demo examples/peer0.conf
```

Both accept `help`, `create`, `open`, `put`, `get`, `add`, and `quit`. The async console also accepts `pending`, `wait ID`, and `wait all`. Follow the [blocking class demo](#check-blocking-operations-in-both-directions) and [async class demo](#check-async-submission-and-manual-waiting) below for commands and expected results.

Append `--verbose` to either interactive demo to see received remote operations and results on that process, for example `./build/blocking_demo examples/peer1.conf --verbose`. Logs go to stderr; local operations skip RPC. Owner success confirms execution, not delivery of the reply. Logging is disabled by default.

## 6. Select the owner scheduler

The scheduler runs on the memory owner and applies to both blocking and async requests. For `counter` in the two-peer examples, the owner is peer 1. To switch policies:

1. Type `quit` in both demo consoles, or let the basic example finish and quit the owner.
2. Edit `examples/peer1.conf`. Keep its `self` and `peer` lines unchanged, and use exactly one policy setting below.

**FIFO:**

```ini
scheduler=fifo
```

**DRR with an 8 KiB quantum:**

```ini
scheduler=drr
drr_quantum=8192
```

**SCRR:**

```ini
scheduler=scrr
```

Remove `drr_quantum` when switching from DRR to FIFO or SCRR; it is only valid with DRR. FIFO is the default when no policy is specified. Do not leave duplicate scheduler lines.

3. Restart the owner in Terminal 1:

```sh
./build/blocking_demo examples/peer1.conf
```

4. After `READY 1`, run the same client in Terminal 2:

```sh
./build/async_basic examples/peer0.conf
```

Repeat these steps for each policy. Restarting the owner clears `counter`, allowing the basic example to create it again. There is no live policy switch; changing the file alone does not change a running process. The requesting peer's policy does not select the remote owner's scheduler. For a cross-PC run, edit the owner's actual config instead of the loopback example config.

These few requests from one source check API behaviour, not fairness or performance differences. DRR/SCRR traces and multi-source correctness checks remain in `tests/`.

## 7. Run demos across PCs

For a two-PC class demo, create `config-local/` on both machines. Use actual LAN IPs instead of loopback. On **PC A**, save `config-local/peer0.conf` as follows (replace the sample IPs):

```ini
self=0
scheduler=fifo
peer=0,192.168.1.10,50051
peer=1,192.168.1.20,50052
```

On **PC B**, save the same contents as `config-local/peer1.conf`, changing only `self=0` to `self=1`. Both files must use the same complete LAN peer list, including for their own peer. Allow TCP 50051 on A and 50052 on B through the firewall. Each process binds its own configured IP; the library assumes trusted peers without TLS/authentication.

For rehearsal on one machine, use two terminals and the supplied `examples/peer0.conf` / `examples/peer1.conf` instead. Do not run other demos on the same ports. Scheduler selection remains local to the memory owner; see section 6 for changing policies.

### Check blocking operations in both directions

Start fresh processes so earlier examples have not already created these regions. On **A**:

```sh
./build/blocking_demo config-local/peer0.conf --verbose
```

On **B**:

```sh
./build/blocking_demo config-local/peer1.conf --verbose
```

Wait for `READY 0` on A and `READY 1` on B. Enter these commands one at a time in this order:

| PC | Command | Expected result |
|---|---|---|
| B | `create shared.data 16` | `OK 0 16` |
| B | `put shared.data 0 1 2 3 4` | `OK` |
| A | `get shared.data 0 4` | `OK 1 2 3 4` |
| A | `create counter 16` | `OK 1 16` |
| A | `add counter 0 1` | `OK 0` |
| B | `add counter 0 1` | `OK 1` |
| A | `get counter 0 8` | `OK 2 0 0 0 0 0 0 0` |
| A | `get counter 16 1` | `ERR 4 ...` (out of bounds) |
| A | `add counter 1 1` | `ERR 5 ...` (unaligned counter) |
| A | `get counter 0 8` | `OK 2 0 0 0 0 0 0 0` (unchanged) |

With peer IDs 0 and 1, `shared.data` belongs to A and `counter` belongs to B, regardless of which PC calls `create`. B's write therefore executes on A, and A's increment/read execute on B. `add` returns the old counter value. Verbose output on the receiving PC makes remote operations visible; local calls do not produce incoming-RPC logs. Errors are returned without applying the invalid operation.

### Check async submission and manual waiting

Type `quit` on **both PCs** after the blocking demo. Restart **B** with a fresh owner:

```sh
./build/blocking_demo config-local/peer1.conf --verbose
```

Wait for B's `READY 1`, then start **A**:

```sh
./build/async_demo config-local/peer0.conf
```

After A's `READY 0`, enter on **A**:

```text
create counter 16
add counter 0 1
add counter 0 1
pending
wait all
get counter 0 8
wait 3
quit
```

Expected behaviour:

- Creation returns `OK 1 16`; the adds return `SUBMITTED 1` and `SUBMITTED 2` without requiring a manual wait.
- `pending` lists both IDs as pending or ready. They may already have completed.
- `wait all` prints `RESULT 1 OK ...`, `RESULT 2 OK ...`, then `OK waited 2`. The old values are 0 and 1; which request receives which value can vary.
- The get returns `SUBMITTED 3`. `wait 3` prints `RESULT 3 OK 2 0 0 0 0 0 0 0`.
- A prints `BYE` on quit. Type `quit` on B afterward to release its port.

The requests start at submission; waiting only collects their results. B can show completed operations before A calls `wait`. Wait for both increments before submitting their dependent read, as above. These steps demonstrate async semantics, not a timing comparison.

A timeout can leave a mutation's outcome unknown, so avoid blind retries. Restarting an owner loses its regions. Full contracts and error codes are in [region.h](include/dsm/region.h), [node.h](include/dsm/node.h), and [status.h](include/dsm/status.h).

## 8. Use the library in another CMake project

```cmake
add_subdirectory("/path/to/mini2" mini2-build)
target_link_libraries(my_app PRIVATE dsm::dsm)
```

Include `dsm/node.h`. The target supplies headers and link dependencies, including gRPC, Protobuf, and threads. The supplied [lib/macos-arm64/libdsm.a](lib/macos-arm64/libdsm.a) is a Release archive for macOS ARM64; rebuild for another OS, architecture, or incompatible toolchain. See its [build notes](lib/macos-arm64/README.md).

## 9. Results

Final measured summaries and graphs belong in [results/](results/README.md), with workload settings, machine topology, repetitions, and units. Measurement scripts and the detailed operator procedure are outside this code submission. Example output and short correctness tests are not performance results.

## Troubleshooting

| Problem | Check |
|---|---|
| Dependencies not found | Matching gRPC/Protobuf packages; `CMAKE_PREFIX_PATH` or the vcpkg toolchain |
| Listener cannot start | Correct self IP, free port, no older owner still running |
| Peer unavailable / configuration mismatch | Owner running; identical peer lists; reachable ports; matching code |
| Region already exists | Use `open`, or restart the owner before another basic example |
| `would_block` | Drain outstanding requests and allow cleanup to finish |
