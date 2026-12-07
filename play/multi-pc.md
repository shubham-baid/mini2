# gRPC over a Local Network: Practical Setup

## Network layout

```text
PC A (client) ── Ethernet ── D-Link switch ── Ethernet ── PC B (server)
```

The D-Link DGS-1005G is a 5-port Gigabit Ethernet switch. It forwards local Ethernet traffic but does not normally assign IP addresses.

## IP setup - Ours is switch-only setup, no router

### Router/DHCP setup

If the switch is connected to a router, the router may assign addresses automatically:

```text
PC A: 192.168.1.10
PC B: 192.168.1.20
```

Find addresses with:

```bash
# macOS/Linux
ifconfig
ip addr

# Windows
ipconfig
```

### Switch-only setup

Assign static addresses manually:

```text
PC A:
IP address:  192.168.10.1
Subnet mask: 255.255.255.0

PC B:
IP address:  192.168.10.2
Subnet mask: 255.255.255.0
```

## Verify the network before gRPC

From PC A, test PC B:

```bash
ping 192.168.10.2
```

If ping fails, fix the cable, switch, IP address, subnet, or firewall before testing gRPC.

After starting the server, test the TCP port from PC A:

```bash
nc -vz 192.168.10.2 50051
```

Expected result:

```text
Connection to 192.168.10.2 port 50051 succeeded!
```

## Server configuration

On PC B, use:

```cpp
const std::string server_address = "0.0.0.0:50051";
```

`0.0.0.0` means the server listens on all local IPv4 interfaces.

Start the server:

```bash
./server
```

Expected output:

```text
Server listening on 0.0.0.0:50051
```

## Client configuration

On PC A, use PC B's actual IP address:

```cpp
const std::string server_address = "192.168.10.2:50051";
```

Do not use these for a different PC:

```text
127.0.0.1:50051  # means this same PC
0.0.0.0:50051    # server-side wildcard, not a destination
```

## Compile the server

From the project directory:

```bash
g++ -std=c++17 \
  server.cc test.pb.cc test.grpc.pb.cc \
  -o server \
  $(pkg-config --cflags grpc++ protobuf) \
  $(pkg-config --libs grpc++ protobuf)
```

## Compile the client

On the client PC:

```bash
g++ -std=c++17 \
  client.cc test.pb.cc test.grpc.pb.cc \
  -o client \
  $(pkg-config --cflags grpc++ protobuf) \
  $(pkg-config --libs grpc++ protobuf)
```

## Run the test

On PC B:

```bash
./server
```

On PC A:

```bash
./client
```

Expected client output:

```text
Server replied: gRPC connection is working
```

## Troubleshooting order

Check each layer in this order:

1. Ethernet cables are connected.
2. Switch port LEDs show an active link.
3. Both PCs have IP addresses.
4. Both PCs are in the same subnet.
5. `ping` succeeds.
6. The server is running.
7. The server listens on `0.0.0.0:50051`.
8. `nc -vz SERVER_IP 50051` succeeds.
9. The firewall allows inbound TCP port `50051`.
10. The client uses the server's actual IP address.
11. The client and server use compatible generated `.proto` code.