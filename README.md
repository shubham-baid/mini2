# Mini2: Installation and Build Guide

C++17 distributed shared-memory library. The current build supports **local and remote create/open, put/get, and atomic counters** through `Node` and `Region`. Every node starts its own gRPC listener. Async operations and fair scheduling are the later focus stage.

## 1. Install dependencies

| Dependency | Purpose |
|---|---|
| C++17 compiler and build tools | Apple Clang/Make, GCC/Make, or MSVC/Visual Studio |
| CMake 3.16+ | Configure, compile, and run CTest |
| gRPC C++ and Protobuf | RPC runtime, `grpc_cpp_plugin`, and `protoc` |
| Python 3 | Standard-library driver for the two-process integration test; not a library runtime dependency |

Install gRPC and Protobuf together using the same package manager. CMake generates protocol sources in the build directory; do not copy generated files from `play/`.

### macOS

Install Apple's command-line tools if needed, then dependencies using [Homebrew](https://brew.sh/):

```sh
xcode-select --install
brew install cmake grpc protobuf python
```

### Windows (x64)

Install [Visual Studio/Build Tools](https://learn.microsoft.com/en-us/cpp/build/vscpp-step-0-installation) with **Desktop development with C++**, a Windows SDK, CMake, Git, and Python 3. Open Developer PowerShell for Visual Studio.

Install dependencies using [vcpkg](https://learn.microsoft.com/en-us/vcpkg/get_started/get-started), or use an existing vcpkg installation:

```powershell
git clone https://github.com/microsoft/vcpkg.git "$env:USERPROFILE\vcpkg"
& "$env:USERPROFILE\vcpkg\bootstrap-vcpkg.bat"
& "$env:USERPROFILE\vcpkg\vcpkg.exe" install grpc:x64-windows
```

The gRPC package brings matching Protobuf tools and libraries. See the Windows configure command below.

### Ubuntu / Debian

```sh
sudo apt update
sudo apt install build-essential cmake libgrpc++-dev libprotobuf-dev protobuf-compiler protobuf-compiler-grpc python3
```

## 2. Configure and compile

Run from the project root containing `CMakeLists.txt`.

macOS/Linux:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug --parallel 4
```

Windows with vcpkg, from the project root:

```powershell
cmake -S . -B build "-DCMAKE_TOOLCHAIN_FILE=$env:USERPROFILE/vcpkg/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows
cmake --build build --config Debug --parallel 4
```

Visual Studio selects Debug through `--config Debug`. Use a fresh build directory when changing the compiler, generator, or dependency toolchain.

## 3. Run the tests

```sh
ctest --test-dir build -C Debug --output-on-failure
```

Expected: all four suites pass.

- `region_registry`: local bounds, snapshots, and concurrent memory access.
- `node`: config validation, deterministic ownership, handles, listener conflicts, and protocol/config rejection.
- `failure_handling`: lost/delayed replies after real mutations, malformed replies, no automatic replay, and shutdown with calls in progress (including expired shutdown grace).
- `network_two_process`: starts two real peers on temporary loopback ports; checks bidirectional remote access, 400 concurrent increments with unique results, a 5 MiB transfer, remote errors, an abruptly killed owner, and a stalled endpoint's deadline.

Tests need permission to listen on loopback. They clean up their peer processes automatically. To build without Python/tests, configure with `-DBUILD_TESTING=OFF`.

To run only the failure checks:

```sh
ctest --test-dir build -C Debug -R '^failure_handling$' --output-on-failure
```

## 4. Run two local peers

Open two terminals in the project root.

**Terminal A:**

```sh
./build/peer_demo examples/peer0.conf
```

**Terminal B:**

```sh
./build/peer_demo examples/peer1.conf
```

Wait for `READY 0` and `READY 1`. On Windows with Visual Studio, use `.\build\Debug\peer_demo.exe` with the same config argument.

Enter these commands in order:

| Terminal | Command | Expected reply |
|---|---|---|
| B | `create shared.data 16` | `OK 0 16` (owner 0, size 16) |
| B | `put shared.data 0 1 2 3 4` | `OK` |
| A | `get shared.data 0 4` | `OK 1 2 3 4` |
| A | `create counter 8` | `OK 1 8` (owner 1, size 8) |
| A | `add counter 0 1` | `OK 0` (old value) |
| B | `add counter 0 1` | `OK 1` (old value) |
| A | `get counter 0 8` | `OK 2 0 0 0 0 0 0 0` |

This exercises remote operations in both directions. The console uses the same public APIs as an application and opens handles as needed. `put` accepts decimal bytes, not C++ objects. Type `help` for commands, `open NAME` to inspect a region, and `quit` in each terminal to stop cleanly. Errors are printed as `ERR <code> <message>`.

Memory lives in the owner process. Restarting a peer loses its regions. Calls are blocking, with a two-second remote deadline and no automatic retries. A failed RPC after sending a mutation can leave its outcome unknown. The transport currently uses trusted-network communication without TLS or authentication.

For example, `add counter 0 1` can increment the counter even if its reply is lost. An error does not undo that increment; blindly retrying can increment twice. Validation errors such as an invalid range reject the operation before modifying memory. API callers inspect `status().code()` on a failed `Result`, or `code()` on a `Status`.

Destroying a `Node` closes its listener and makes new calls through its existing region handles return `node_closed`. Calls already in progress retain their internal state until they return. Incoming handlers get a two-second shutdown grace period, then RPC cancellation; shutdown still joins handlers before freeing storage. No extra shutdown API or mode is required.

### Config files

```text
self=0
peer=0,127.0.0.1,50051
peer=1,127.0.0.1,50052
```

Each config has a different `self` ID and the **same complete peer list**. IDs are unsigned 32-bit integers, ports are 1-65535, and self must appear in the list. Duplicate IDs/endpoints, empty hosts, and unknown keys are rejected. Spaces, `#` comments, and Windows line endings are accepted.

Owner lookup uses a stable hash of the name over peers sorted by ID; file order does not matter. Requests carry the peer list and protocol version, which the owner checks before accessing memory. Startup does not wait for all other peers to be online.

For two computers, replace loopback addresses with their LAN addresses in both configs and allow the configured TCP ports. This milestone was tested with two processes on one computer; two-computer verification remains ahead.

## 5. Other examples and outputs

```sh
./build/local_core_demo
```

Expected: `Local counter: 0 -> 42`.

With no other process occupying peer 0's port:

```sh
./build/node_demo examples/peer0.conf
```

This starts peer 0, exercises its locally owned `shared.data` region, prints `Counter: 42 -> 43`, and exits. A remotely owned name needs its owner running.

| Output | macOS/Linux | Windows with Visual Studio |
|---|---|---|
| Library | `build/libdsm.a` | `build/Debug/dsm.lib` |
| Examples | `build/local_core_demo`, `build/node_demo`, `build/peer_demo` | Same names under `build/Debug`, ending in `.exe` |
| C++ tests | `build/region_registry_test`, `build/node_test`, `build/failure_test` | Same names under `build/Debug`, ending in `.exe` |

Single-configuration Windows generators place outputs directly under `build`.

For another CMake application, after defining its executable:

```cmake
add_subdirectory("/path/to/mini2" mini2-build)
target_link_libraries(my_app PRIVATE dsm::dsm)
```

Include `dsm/node.h`. Generated protocol code is included in the DSM archive; the target supplies required include paths and gRPC/Protobuf link dependencies. System-wide install/export packaging is not implemented yet.

## 6. Rebuild and troubleshoot

After source changes:

```sh
cmake --build build --config Debug --parallel 4
ctest --test-dir build -C Debug --output-on-failure
```

Rerun configuration after changing dependencies or build options. For Release, use a separate `build-release` directory with `-DCMAKE_BUILD_TYPE=Release` on macOS/Linux, and `--config Release` when building/testing. Windows needs the same vcpkg toolchain configuration in its new build directory.

| Problem | Check |
|---|---|
| CMake/compiler not found | Install tools, check PATH, reopen the terminal |
| gRPC/Protobuf not found | Use matching packages; pass their prefix through `CMAKE_PREFIX_PATH` or the vcpkg toolchain |
| `could not listen` | Another process may own that port; quit the old peer or change the port in every config |
| `peer_unavailable` / deadline error | Start the owner; check addresses, ports, and firewall |
| `node_closed` | Keep the owning `Node` alive while starting calls through its handles |
| Mutation outcome unknown | A create/write/increment may have applied; inspect application state before deciding whether to retry |
| `resource_exhausted` | Check the 64 MiB region limit and available memory; an RPC allocation failure after sending a mutation may still leave its outcome unknown |
| `configuration_mismatch` | Both peers need identical members/endpoints and the same library protocol version |
| Duplicate region | Use `open` for existing memory, or restart the owner for fresh memory |
| Tests missing | Reconfigure with `-DBUILD_TESTING=ON`, then rebuild |

Verified on macOS with Apple Clang 21, gRPC 1.86.0, Protobuf 36.2, and CMake 4.4.2. Windows/Linux instructions still need execution on those systems.

For ASan/UBSan checks against the prebuilt Homebrew Protobuf 36 runtime, the verified compiler flags are `-fsanitize=address,undefined -fno-omit-frame-pointer -DPROTOBUF_MESSAGE_GLOBALS_TEMPORARY_OPTOUT`, with linker flags `-fsanitize=address,undefined`. The Protobuf define keeps generated-message layout compatible with the uninstrumented runtime. Use a separate build directory; the normal Debug build does not need this flag.

## Design documents

[V1 design](mini_2_design_plan.md) -> [Focus options](mini_2_focus_options.md) -> [Chosen focus](mini_2_scheduling_plan.md).

`play/` remains a separate Ping experiment, outside the main build. Keep this README updated with implemented dependencies, build/test commands, and runnable examples; keep proposed architecture in the design plans.
