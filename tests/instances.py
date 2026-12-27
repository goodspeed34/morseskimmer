# SPDX-License-Identifier: GPL-3.0-or-later
"""Linux smoke test. Run with xvfb-run -a python3 tests/instances.py build."""

from contextlib import ExitStack
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


def wait_for(condition, message):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if condition():
            return
        time.sleep(0.05)
    raise AssertionError(message)


def free_ports(count):
    with ExitStack() as stack:
        sockets = [stack.enter_context(socket.socket()) for _ in range(count)]
        for sock in sockets:
            sock.bind(("127.0.0.1", 0))
        return [sock.getsockname()[1] for sock in sockets]


def command(client, line):
    client.sendall((line + "\r\n").encode("ascii"))
    answer = b""
    while b"MorseSkimmer >" not in answer:
        data = client.recv(4096)
        assert data, "Unexpected disconnect"
        answer += data
    return answer


def test(build, home, stack):
    env = dict(os.environ, HOME=str(home), XDG_CONFIG_HOME=str(home / "config"),
               XDG_DATA_HOME=str(home / "data"), LC_ALL="C.UTF-8", GDK_BACKEND="x11")
    root = home / "config/morseskimmer"
    logs = []
    app = build / "MorseSkimmer"

    def spawn(*args, **options):
        process = subprocess.Popen(args, env=env, **options)
        def stop():
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=5)
        stack.callback(stop)
        return process

    def windows():
        return subprocess.check_output(["xwininfo", "-root", "-tree"], env=env).decode()

    def connect(port):
        client = stack.enter_context(socket.create_connection(("127.0.0.1", port), timeout=4))
        assert b"Welcome" in command(client, "W1AW")
        return client

    ports = free_ports(4)
    names = ["RX1 - 40m", "电台 2"]
    for index, name in enumerate(names):
        directory = root / "profiles" / str(index + 1)
        directory.mkdir(parents=True)
        (directory / "profile.ini").write_text(f"Name={name}\n", encoding="utf-8")
        (directory / "settings.ini").write_text(
            f"[Receiver]\nMode=4\n[TCI]\nPort={ports[index]}\nReceiver={index}\n"
            f"[Network]\nTelnet=1\nCommands=1\nPort={ports[index+2]}\n", encoding="utf-8")
        log = home / f"tci-{index}.txt"
        logs.append(log)
        with log.open("w") as output:
            spawn(build / "test-tci", "--serve", str(ports[index]), stdout=output)
    wait_for(lambda: all("listening" in log.read_text() for log in logs), "TCI servers did not start")

    first = spawn(app, "-c", names[0])
    spawn(app, "--profile", names[1])
    spawn(app)
    wait_for(lambda: all(f"[{name}]" in windows() for name in names + ["Default"]), "Missing window")
    manager = spawn(app)
    wait_for(lambda: "Configuration Manager" in windows(), "Second default launch must open the manager")
    manager.terminate()
    manager.wait(timeout=5)
    assert windows().count("[Default]") == 1

    clients = [connect(port) for port in ports[2:]]
    assert not any("IQ_START" in log.read_text() for log in logs)
    for client in clients:
        command(client, "SKIMMER/START")
    wait_for(lambda: all(f"IQ_START:{i};" in log.read_text() for i, log in enumerate(logs)),
             "Receivers did not start independently")

    def tune(index, khz):
        def tuned():
            command(clients[index], f"SKIMMER/QSY {khz}")
            return f"VFO:{index},0,{khz}000;" in logs[index].read_text()
        wait_for(tuned, "Missing tuning command")
        assert f"{khz}000;" not in logs[1-index].read_text(), "Command reached the wrong receiver"

    tune(0, 7031)
    tune(1, 14032)
    command(clients[0], "SKIMMER/STOP")
    wait_for(lambda: "IQ_STOP:0;" in logs[0].read_text(), "First receiver did not stop")
    first.kill()
    first.wait(timeout=5)
    spawn(app, "--config=" + names[0])
    wait_for(lambda: f"[{names[0]}]" in windows(), "Configuration still locked after exit")
    connect(ports[2])
    tune(1, 14033)
    command(clients[1], "SKIMMER/STOP")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory, ExitStack() as processes:
        test(Path(sys.argv[1]), Path(directory), processes)
