"""Compiler and runtime probes shared by host C tests that use sanitizers."""

from functools import cache
from pathlib import Path
import subprocess
import tempfile


@cache
def can_link_sanitizer(cc, flag):
    with tempfile.TemporaryDirectory() as directory:
        binary = Path(directory).resolve() / 'probe.exe'
        try:
            result = subprocess.run([cc, '-Werror', flag, '-x', 'c', '-', '-o', str(binary)],
                                    input=b'int main(void) { return 0; }\n',
                                    capture_output=True, timeout=15)
            if result.returncode != 0:
                return False
            runtime = subprocess.run([str(binary)], capture_output=True, timeout=10)
            return runtime.returncode == 0
        except (OSError, subprocess.TimeoutExpired):
            return False
