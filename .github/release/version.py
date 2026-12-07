"""Report the project version only when this push changes it."""
import re
import subprocess
import sys


def version(revision):
    cmake = subprocess.check_output(["git", "show", f"{revision}:CMakeLists.txt"], text=True)
    declaration = re.search(r"^\s*project\(\s*fl_server_patch\s+VERSION\s+(\d+\.\d+\.\d+)\b", cmake, re.M | re.I)
    if not declaration:
        raise ValueError(f"Missing fl_server_patch version at {revision}")
    return declaration[1]


before, after = sys.argv[1:]
current = version(after)
if before != '0' * 40 and current != version(before):
    print(f"release={current}")
