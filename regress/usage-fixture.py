import json
from pathlib import Path
import select
import socket
import sys
import threading
import time


def send(conn, event, **payload):
    conn.sendall((json.dumps(dict(event=event, **payload)) + "\n").encode())


def percent(phase, minutes, used):
    if phase == "narrow":
        return 100
    if phase == "near-full":
        return 9 if minutes == 43200 else 50
    return used


def todo(conn, project, phase_file):
    if json.loads(conn.makefile("rb").readline()).get("op") != "subscribe":
        conn.sendall(b'{"ok":true}\n')
        return
    send(conn, "projects", projects=[dict(id=1, name=project.name, dir=str(project))])
    send(conn, "open_windows", windows=[])
    limits = {
        "codex": [(300, 7, 3.5), (10080, 92, 84)],
        "claude": [(300, 17, 3.5), (10080, 40, 60)],
        "agy": [(300, 13, 2.5), (10080, 3, 156)],
        "opencode": [(300, 1, 4.5), (10080, 74, 36), (43200, 90, 324)],
    }
    now = int(time.time())
    last_phase = None
    while True:
        phase = phase_file.read_text().strip()
        if phase != last_phase:
            services = [dict(
                name=name,
                failed=phase == "failed" and name in ("agy", "opencode"),
                windows=[dict(minutes=minutes, used=percent(phase, minutes, used),
                              resets_at=now + int(hours * 3600))
                         for minutes, used, hours in windows],
            ) for name, windows in limits.items()]
            send(conn, "usage", services=services)
            last_phase = phase
        ready, _, _ = select.select([conn], [], [], 0.05)
        if ready and not conn.recv(65536):
            return


def github(conn):
    for line in conn.makefile("rb"):
        if b'"subscribe"' not in line:
            conn.sendall(b'{"ok":true}\n')


def handle(conn, serve):
    with conn:
        try:
            serve(conn)
        except (BrokenPipeError, ConnectionResetError):
            pass


def listen(path, serve):
    path.parent.mkdir(mode=0o700, exist_ok=True)
    with socket.socket(socket.AF_UNIX) as server:
        server.bind(str(path))
        server.listen()
        while True:
            conn, _ = server.accept()
            threading.Thread(target=handle, args=(conn, serve), daemon=True).start()


if __name__ == "__main__":
    todo_socket, github_socket, project, phase_file = map(Path, sys.argv[1:])
    threading.Thread(target=listen, args=(github_socket, github), daemon=True).start()
    listen(todo_socket, lambda conn: todo(conn, project, phase_file))
