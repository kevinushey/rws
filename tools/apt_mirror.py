"""Lay out downloaded Ubuntu packages as a partial mirror for apt."""

from hashlib import sha256
from pathlib import Path
from shutil import copyfile


def collect(cache, archives, mirror):
    for deb in archives.glob("*.deb"):
        name = deb.name.split("_")[0]
        if name not in cache:
            continue
        version = cache[name].candidate
        if not version or not version.filename.startswith("pool/"):
            continue
        if sha256(deb.read_bytes()).hexdigest() != version.sha256:
            continue
        path = mirror / version.filename
        path.parent.mkdir(parents=True, exist_ok=True)
        copyfile(deb, path)


if __name__ == "__main__":
    import apt

    collect(apt.Cache(), Path("/var/cache/apt/archives"), Path("/tmp/ubuntu-mirror"))
