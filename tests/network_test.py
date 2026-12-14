"""Two real peer processes, using only Python's standard library as a driver."""
import pathlib
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time


class Peer:
    def __init__(self, binary, config, identity):
        self.crashed = False
        self.log = tempfile.TemporaryFile(mode="w+")
        self.lines = queue.Queue()
        self.process = subprocess.Popen(
            [binary, str(config)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=self.log, text=True, bufsize=1,
        )
        def read_output():
            for line in self.process.stdout:
                self.lines.put(line.strip())
            self.lines.put(None)
        threading.Thread(target=read_output, daemon=True).start()
        try:
            assert self.read() == f"READY {identity}"
        except BaseException:
            if self.process.poll() is None:
                self.process.kill()
            self.process.wait(timeout=5)
            self.log.close()
            raise

    def read(self):
        try:
            line = self.lines.get(timeout=10)
        except queue.Empty:
            raise AssertionError("peer response timed out") from None
        if line is None:
            self.log.seek(0)
            raise AssertionError("peer exited: " + self.log.read())
        return line

    def send(self, command):
        self.process.stdin.write(command + "\n")
        self.process.stdin.flush()

    def call(self, command, expected=None):
        self.send(command)
        result = self.read()
        if expected is not None:
            assert result == expected, (command, result, expected)
        return result

    def stop(self):
        if self.process.poll() is None:
            try:
                self.send("quit")
                self.process.wait(timeout=5)
            except (BrokenPipeError, subprocess.TimeoutExpired):
                self.process.kill()
                self.process.wait(timeout=5)
        assert self.crashed or self.process.returncode == 0, self.process.returncode

    def crash(self):
        # Abrupt termination: no application cleanup or graceful gRPC shutdown.
        self.process.kill()
        self.process.wait(timeout=5)
        assert self.process.returncode != 0
        self.crashed = True


def ports(count):
    # Reserve simultaneously so the OS cannot hand out the same port twice.
    sockets = [socket.socket() for _ in range(count)]
    try:
        for item in sockets:
            item.bind(("127.0.0.1", 0))
        return [item.getsockname()[1] for item in sockets]
    finally:
        for item in sockets:
            item.close()


def config(folder, name, identity, endpoints, scheduler="fifo"):
    path = folder / name
    path.write_text(f"self={identity}\nscheduler={scheduler}\n" + "".join(
        f"peer={index},127.0.0.1,{port}\n" for index, port in enumerate(endpoints)
    ))
    return path


def is_error(result, *codes):
    assert result.startswith("ERR "), result
    assert int(result.split()[1]) in codes, result


def owner(name):
    value = 14695981039346656037
    for byte in name.encode():
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return value % 2


def run(binary, folder, scheduler="fifo"):
    endpoints = ports(2)
    configs = [config(folder, f"peer{i}.conf", i, endpoints, scheduler) for i in range(2)]
    peers = []
    try:
        peers = [Peer(binary, configs[0], 0)]
        peers.append(Peer(binary, configs[1], 1))
        a, b = peers
        # A second live node cannot silently share the same listening port.
        collision = subprocess.run([binary, str(configs[0])], input="quit\n",
                                   text=True, capture_output=True, timeout=5)
        assert collision.returncode != 0
        assert "could not listen" in collision.stderr, collision.stderr

        # Create remotely in both directions; local owner sees the same bytes.
        b.call("create shared.data 16", "OK 0 16")
        a.call("open shared.data", "OK 0 16")
        b.call("put shared.data 0 1 2 3 4", "OK")
        a.call("get shared.data 0 4", "OK 1 2 3 4")
        a.call("put shared.data 4 5 6", "OK")
        b.call("get shared.data 0 6", "OK 1 2 3 4 5 6")
        a.call("create counter 16", "OK 1 16")
        a.call("add counter 0 5", "OK 0")
        b.call("add counter 0 7", "OK 5")
        a.call("get counter 0 8", "OK 12 0 0 0 0 0 0 0")

        is_error(b.call("create shared.data 16"), 2)
        is_error(a.call("open missing"), 3)
        is_error(b.call("put shared.data 16 1"), 4)
        is_error(a.call("get counter 18446744073709551615 2"), 4)
        is_error(a.call("add counter 1 1"), 5)
        is_error(a.call("create empty 0"), 1)
        is_error(a.call("create too.large 67108865"), 6)
        b.call("put shared.data 16", "OK")
        b.call("get shared.data 16 0", "OK")

        # Concurrent calls from separate OS processes: no lost/duplicate updates.
        a.call("fill counter 0 8 0", "OK")
        a.send("inc counter 200")
        b.send("inc counter 200")
        old_values = []
        for peer in (a, b):
            reply = peer.read().split()
            assert reply[0] == "OK", reply
            old_values.extend(map(int, reply[1:]))
        assert sorted(old_values) == list(range(400))
        a.call("add counter 0 0", "OK 400")

        # Large regions remain supported; transfers use chunks of at most 1 MiB.
        large = next(f"large{i}" for i in range(100) if owner(f"large{i}") == 1)
        a.call(f"create {large} 5242880", "OK 1 5242880")
        is_error(a.call(f"fill {large} 0 1048577 173"), 6)
        is_error(a.call(f"check {large} 0 1048577 173"), 6)
        for offset in range(0, 5242880, 1048576):
            a.call(f"fill {large} {offset} 1048576 173", "OK")
            a.call(f"check {large} {offset} 1048576 173", "OK")
            b.call(f"check {large} {offset} 1048576 173", "OK")

        a.crash()
        started = time.monotonic()
        is_error(b.call("open shared.data"), 10, 11)
        assert time.monotonic() - started < 4

        # Different membership is rejected before a mutation reaches storage.
        changed = config(folder, "changed.conf", 0, [ports(1)[0], endpoints[1]], scheduler)
        changed_peer = Peer(binary, changed, 0)
        peers.append(changed_peer)
        is_error(changed_peer.call("create counter 16"), 13)
        b.call("add counter 0 0", "OK 400")
    finally:
        already_failing = sys.exc_info()[0] is not None
        cleanup_error = None
        for peer in reversed(peers):
            try:
                peer.stop()
            except Exception as error:
                cleanup_error = cleanup_error or error
        if cleanup_error and not already_failing:
            raise cleanup_error

    # A reachable TCP endpoint that never speaks gRPC must hit a deadline.
    listener = socket.socket()
    listener.bind(("127.0.0.1", 0))
    listener.listen()
    listener.settimeout(5)
    release = threading.Event()
    def stalled_server():
        try:
            connection, _ = listener.accept()
            with connection:
                release.wait(timeout=5)
        except OSError:
            pass
    stalled = threading.Thread(target=stalled_server, daemon=True)
    stalled.start()
    stalled_config = config(folder, "stalled.conf", 0,
                            [ports(1)[0], listener.getsockname()[1]], scheduler)
    client = None
    try:
        client = Peer(binary, stalled_config, 0)
        started = time.monotonic()
        is_error(client.call("open counter"), 11)
        assert time.monotonic() - started < 4
    finally:
        try:
            if client:
                client.stop()
        finally:
            release.set()
            listener.close()
            stalled.join(timeout=5)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="mini2-network-test-") as directory:
        run(str(pathlib.Path(sys.argv[1]).resolve()), pathlib.Path(directory),
            sys.argv[2] if len(sys.argv) > 2 else "fifo")
    print("Two-process remote memory, atomics, errors, and deadlines passed")
