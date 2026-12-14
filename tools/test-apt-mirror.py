from hashlib import sha256
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace

from apt_mirror import collect


def package(path):
    version = SimpleNamespace(filename=path, sha256=sha256(b"current").hexdigest())
    return SimpleNamespace(candidate=version)


with TemporaryDirectory() as directory:
    archives = Path(directory)
    mirror = archives / "mirror"
    cache = {
        "current": package("pool/main/c/current.deb"),
        "stale": package("pool/main/s/stale.deb"),
        "other": package("other/file.deb"),
        "removed": SimpleNamespace(candidate=None),
    }
    collect(cache, archives, mirror)
    assert not mirror.exists()

    for name in ("stale", "other", "removed", "unknown"):
        data = b"changed" if name == "stale" else b"current"
        (archives / f"{name}_1_amd64.deb").write_bytes(data)
    collect(cache, archives, mirror)
    assert not mirror.exists()

    (archives / "current_1_amd64.deb").write_bytes(b"current")
    collect(cache, archives, mirror)
    expected = mirror / "pool/main/c/current.deb"
    assert list(mirror.rglob("*.deb")) == [expected]
    assert expected.read_bytes() == b"current"
