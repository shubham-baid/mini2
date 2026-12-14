# Mini2: Build and Run Guide

C++17 distributed shared-memory library with blocking/async operations and FIFO, DRR, and SCRR scheduling. Two-PC verification is pending.

## 1. Install dependencies

Required: a C++17 compiler, CMake 3.16+, gRPC C++, and Protobuf. Python 3 is needed for tests and benchmark drivers. Install gRPC and Protobuf together.

**macOS** — install Apple's command-line tools if needed, then:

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

Run all commands from the project root.

**macOS/Linux:**

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug --parallel 2
```

**Windows with vcpkg:**

```powershell
cmake -S . -B build "-DCMAKE_TOOLCHAIN_FILE=$env:USERPROFILE/vcpkg/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build --config Debug --parallel 2
```

On Windows with Visual Studio, replace `./build/NAME` below with `.\build\Debug\NAME.exe`, and `python3` with `python`. Generated protocol files are created by CMake.

## 3. Run the tests

```sh
ctest --test-dir build -C Debug --output-on-failure
```

Tests use temporary loopback ports and clean up their processes. To build only the library/examples without Python, configure with `-DBUILD_TESTING=OFF`.

## 4. Run two local peers

**Terminal 1:**

```sh
./build/peer_demo examples/peer1.conf
```

**Terminal 2:**

```sh
./build/peer_demo examples/peer0.conf
```

Wait for both `READY` lines. In Terminal 2:

```text
create counter 16
put counter 8 7 8
get counter 8 2
add counter 0 1
quit
```

The read returns `OK 7 8`; the increment returns `OK 0` (the old value). `counter` is owned by peer 1, so these are remote operations. Type `help` for commands; `quit` stops each console.

## 5. Run the async demo

Quit both earlier consoles. Start Terminal 1's owner again, then run this in Terminal 2:

```sh
./build/async_demo examples/peer0.conf
```

Enter:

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

The adds return `SUBMITTED 1` and `SUBMITTED 2`. Their collected old values are **0 and 1** in either order. The read is `RESULT 3 OK 2 0 0 0 0 0 0 0`.

Requests start when submitted; `wait` collects results. `pending` may already show ready requests. Wait for a write before submitting a dependent read. Restarting an owner loses its regions. A timeout can leave a write/increment's outcome unknown, so avoid blind retries. See the [API and design guide](TEAM_GUIDE.md#api-rules-everyone-should-know) for contracts and limits.

### Inspect DRR and SCRR traces

The owner config selects `scheduler=fifo` (default), `scheduler=drr`, or `scheduler=scrr`. DRR also accepts `drr_quantum=8192` in bytes; this key is only valid with DRR. Restart the owner after config changes.

```sh
./build/scheduler_trace drr 8192
./build/scheduler_trace scrr
```

These show algorithm decisions without network operations. Algorithm explanations and paper references are in the [chosen focus plan](mini_2_scheduling_plan.md#4-queues-and-schedulers).

## 6. Run the benchmarks

For a short local check using the Debug build:

```sh
python3 -B bench/run_local.py --binary build/dsm_bench --output build/results-smoke --quick
```

On Windows, use `--binary build/Debug/dsm_bench.exe`. Use a new or empty output directory. The driver saves `summary.csv`, `combined.csv`, and run metadata. Quick runs verify operation and accounting; use Release builds for performance measurements.

For Release on macOS/Linux:

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --config Release --parallel 2
```

On Windows, configure `build-release` with the vcpkg toolchain above and build with `--config Release`. The binary is `build-release/Release/dsm_bench.exe`.

See the [benchmark guide](bench/README.md) for comparison commands, repeated runs, metrics, and saved results. Follow [MULTI_PC.md](MULTI_PC.md) for cross-PC checks and measurements.

## Use the library in another CMake project

```cmake
add_subdirectory("/path/to/mini2" mini2-build)
target_link_libraries(my_app PRIVATE dsm::dsm)
```

Include `dsm/node.h`. The target supplies include paths and link dependencies. The static library is `build/libdsm.a` on macOS/Linux or `build/Debug/dsm.lib` with Visual Studio.

## Troubleshooting

| Problem | Check |
|---|---|
| Dependencies not found | Matching gRPC/Protobuf packages; use `CMAKE_PREFIX_PATH` or the vcpkg toolchain |
| Listener cannot start | Port already used by another demo, or wrong self IP |
| Peer unavailable/configuration mismatch | Owner running; same complete peer list, reachable addresses/ports, same code version |
| Region already exists | Use `open NAME`, or restart its owner for fresh memory |
| `would_block` | Drain outstanding requests and allow cleanup to finish |

Verified locally on macOS; Windows/Linux execution and physical two-PC verification remain pending.

## Further reading

- [Team walkthrough and demo](TEAM_GUIDE.md)
- [V1 design](mini_2_design_plan.md) → [focus options](mini_2_focus_options.md) → [chosen focus](mini_2_scheduling_plan.md)
- `play/` is the earlier Ping experiment and is outside the main build.
