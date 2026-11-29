#!/bin/sh

command -v python3 >/dev/null || exit 101

python3 - <<'PY'
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

with tempfile.TemporaryDirectory(dir=os.environ["HOME"]) as tmp:
    work = Path(tmp)
    marker = work / "directory"
    fixture = work / "failure.sh"
    fixture.write_text(
        "#!/bin/sh\nset +x\nprintf '%s' \"$TMUX_TMPDIR\" > "
        + shlex.quote(str(marker))
        + "\nexit 1\n"
    )
    result = subprocess.run(
        ["make", "-f", "Makefile", "TESTS=" + str(fixture), "LOGDIR=" + str(work / "logs")],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    if result.returncode == 0:
        raise SystemExit("failing test unexpectedly passed")
    directory = Path(marker.read_text())
    try:
        if not directory.is_dir():
            raise SystemExit("failing test directory was removed")
        log = (work / "logs" / "failure.log").read_text()
        if str(directory) not in result.stdout or str(directory) not in log:
            raise SystemExit("failing test directory was not reported")
    finally:
        if directory.is_dir():
            directory.rmdir()
PY
