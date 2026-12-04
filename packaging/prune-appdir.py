"""Drop libraries deployed only for GTK modules absent from this AppDir."""
from pathlib import Path
import re
import subprocess

root = Path("AppDir/usr")
lib = root / "lib"
executable = root / "bin/MorseSkimmer"
pending = [executable]
retained = set()
while pending:
    binary = pending.pop()
    entries = subprocess.check_output(["readelf", "-d", binary], text=True)
    for name in re.findall(r"\(NEEDED\).*?\[(.*?)\]", entries):
        path = lib / name
        if path.exists() and path not in retained:
            # A loader needs both the SONAME and the target of any symlinks.
            while path.is_symlink():
                retained.add(path)
                path = path.parent / path.readlink()
            retained.add(path)
            pending.append(path)

for path in lib.glob("*.so*"):
    if path not in retained:
        path.unlink()

# linuxdeploy skips some ELF files whose existing RUNPATH starts with $ORIGIN.
binaries = sorted(path for path in retained if not path.is_symlink())
subprocess.run(["strip", "--strip-unneeded", executable, *binaries], check=True)
