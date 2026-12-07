# Local gRPC Client/Server Smoke Test

This directory contains a minimal gRPC client/server test. It verifies that a
client can connect to a server running on the same machine and receive a
response through a protobuf-defined RPC.

## Step 0: Required versions and dependencies

Required software:

| Dependency | Required version | Purpose |
|---|---:|---|
| gRPC | 1.86.0 | RPC runtime and C++ plugin |
| protoc | 36.2 | `.proto` compiler and message types |
| `pkg-config` | Installed | Supplies compiler and linker flags |
| C++ compiler | C++17 support | Builds the client and server |

The project also has modules for CMake 4.4.3 and iperf3 3.22.1, but they are
not required for this small direct-compilation test.

Verify the active toolchain:

```zsh
pkg-config --modversion grpc++ protobuf
g++ --version
```

## Step 1: Enter the test directory

Run the remaining commands from the directory containing `test.proto`:

```zsh
cd play
```

## Step 2: Generate gRPC C++ sources

The following command generates:

- `test.pb.cc` and `test.pb.h` for protobuf messages
- `test.grpc.pb.cc` and `test.grpc.pb.h` for the gRPC service

```zsh
protoc \
  --cpp_out=. \
  --grpc_out=. \
  --plugin=protoc-gen-grpc="$(command -v grpc_cpp_plugin)" \
  test.proto
```

## Step 3: Compile the server

```zsh
g++ -std=c++17 \
  server.cc test.pb.cc test.grpc.pb.cc \
  -o server \
  $(pkg-config --cflags grpc++ protobuf) \
  $(pkg-config --libs grpc++ protobuf)
```

## Step 4: Compile the client

This assumes `client.cc` is present in this directory:

```zsh
g++ -std=c++17 \
  client.cc test.pb.cc test.grpc.pb.cc \
  -o client \
  $(pkg-config --cflags grpc++ protobuf) \
  $(pkg-config --libs grpc++ protobuf)
```

## Step 5: Run the test

Start the server in one terminal:

```zsh
./server
```

Then run the client in a second terminal:

```zsh
./client
```

The server should report that it is listening on `0.0.0.0:50051`, print the
client's request, and return the response:

```text
gRPC connection is working
```

## Cleanup

Remove generated sources and binaries when finished:

```zsh
rm -f server client test.pb.cc test.pb.h test.grpc.pb.cc test.grpc.pb.h
```