# Prebuilt static library

`libdsm.a` is a Release library for macOS ARM64. It contains Mach-O object files;
it is not a Linux x86-64 archive or a standalone executable.

It was built with Apple Clang 21 and requires compatible gRPC, Protobuf, and
thread libraries. External dependencies are not bundled into the archive.
Use the root CMake project to build and link against the installed dependencies.
Rebuild from source for another OS, architecture, or incompatible toolchain.

This archive accompanies the source, public headers, examples, and tests to
satisfy the assignment's compiled-library deliverable. The root README gives
the build and library-use commands.
