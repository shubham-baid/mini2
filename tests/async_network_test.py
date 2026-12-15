"""Drive async_demo against a blocking_demo owner and its own local memory."""
import pathlib
import subprocess
import sys
import tempfile
import time

from network_test import Peer, config, is_error, ports


def result(line, identity):
    prefix = f"RESULT {identity} "
    assert line.startswith(prefix), line
    return line[len(prefix):]


with tempfile.TemporaryDirectory(prefix="mini2-async-test-") as directory:
    folder = pathlib.Path(directory)
    endpoints = ports(2)
    scheduler = sys.argv[3] if len(sys.argv) > 3 else "fifo"
    client_config = config(folder, "client.conf", 0, endpoints, scheduler)
    owner_config = config(folder, "owner.conf", 1, endpoints, scheduler)
    owner = Peer(sys.argv[1], owner_config, 1)
    client = None
    try:
        client = Peer(sys.argv[2], client_config, 0)
        client.call("create counter 16", "OK 1 16")
        client.call("put counter 0 0 0 0 0 0 0 0 0", "SUBMITTED 1")
        client.call("wait 1", "RESULT 1 OK")
        is_error(client.call("create counter 16"), 2)
        client.call("open counter", "OK 1 16")

        for identity in range(2, 34):
            client.call("add counter 0 1", f"SUBMITTED {identity}")
        pending = client.call("pending").split()
        assert pending[0] == "OK" and len(pending) == 33, pending
        assert [int(item.split(":")[0]) for item in pending[1:]] == list(range(2, 34))
        assert all(item.split(":")[1] in ("ready", "pending") for item in pending[1:])
        # Collect one out of order, then the rest together. Execution order is unspecified.
        old_values = [int(result(client.call("wait 33"), 33).split()[1])]
        client.send("wait all")
        for identity in range(2, 33):
            reply = result(client.read(), identity).split()
            assert reply[0] == "OK", reply
            old_values.append(int(reply[1]))
        assert client.read() == "OK waited 31"
        assert sorted(old_values) == list(range(32)), old_values
        client.call("pending", "OK")
        client.call("wait all", "OK waited 0")
        is_error(client.call("wait 33"), 3)
        is_error(client.call("wait 999"), 3)
        client.call("get counter 0 8", "SUBMITTED 34")
        client.call("wait 34", "RESULT 34 OK 32 0 0 0 0 0 0 0")
        client.call("get counter 16 1", "SUBMITTED 35")
        is_error(result(client.call("wait 35"), 35), 4)

        for command in ("put counter 0 256", "put counter 0 -1", "add counter 0 -1",
                        "get counter 0 -1", "add counter 0 1 junk", "wait -1", "pending junk"):
            is_error(client.call(command), 1)
        is_error(client.call("get unopened 0 1"), 3)
        client.call("pending", "OK")

        # Submission starts execution immediately, without waiting at the console.
        client.call("put counter 8 9", "SUBMITTED 36")
        end = time.monotonic() + 1
        while owner.call("get counter 8 1") != "OK 9":
            assert time.monotonic() < end, "submitted write did not progress"
        client.call("wait 36", "RESULT 36 OK")

        # Exercise the same console against its local owner too.
        client.call("create shared.data 8", "OK 0 8")
        client.call("put shared.data 0 7 8", "SUBMITTED 37")
        client.call("wait 37", "RESULT 37 OK")
        client.call("get shared.data 0 2", "SUBMITTED 38")
        client.call("wait 38", "RESULT 38 OK 7 8")

        # Completed-but-uncollected results are bounded separately by the demo.
        for identity in range(39, 103):
            client.call("get counter 16 1", f"SUBMITTED {identity}")
        is_error(client.call("add counter 0 1"), 14)
        client.send("wait all")
        for identity in range(39, 103):
            is_error(result(client.read(), identity), 4)
        assert client.read() == "OK waited 64"

        # quit collects outstanding work before destroying Node.
        client.call("add counter 0 1", "SUBMITTED 103")
        client.call("add counter 0 1", "SUBMITTED 104")
        client.send("quit")
        final = [result(client.read(), identity) for identity in (103, 104)]
        assert sorted(int(item.split()[1]) for item in final) == [32, 33], final
        assert client.read() == "BYE"
        client.process.wait(timeout=5)
        assert client.process.returncode == 0
        owner.call("get counter 0 8", "OK 34 0 0 0 0 0 0 0")

        # EOF also drains outstanding work; opening does not reset existing memory.
        ended = subprocess.run([sys.argv[2], str(client_config)],
                               input="open counter\nadd counter 0 1\n",
                               text=True, capture_output=True, timeout=10)
        assert ended.returncode == 0, ended.stderr
        assert ended.stdout.splitlines() == ["READY 0", "OK 1 16", "SUBMITTED 1",
                                             "RESULT 1 OK 34", "BYE"], ended.stdout
        owner.call("get counter 0 8", "OK 35 0 0 0 0 0 0 0")
    finally:
        if client:
            client.stop()
        owner.stop()
print("Interactive async submission, collection, validation, and exit cleanup passed")
