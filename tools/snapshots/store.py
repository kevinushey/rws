"""Single-writer experiment on completed, trusted .rws files."""
import re
import sqlite3
from hashlib import sha256
from zlib import crc32


def create(path, scheme):
    db = sqlite3.connect(path)
    db.executescript("""
        PRAGMA auto_vacuum = FULL;
        CREATE TABLE versions(id INTEGER PRIMARY KEY AUTOINCREMENT, checksum BLOB);
        CREATE TABLE parts(version INTEGER, pos INTEGER, piece INTEGER,
                           PRIMARY KEY(version, pos)) WITHOUT ROWID;
        CREATE TABLE pieces(id INTEGER PRIMARY KEY, scope INTEGER, hash INTEGER, data BLOB);
        CREATE INDEX lookup ON pieces(scope, hash) WHERE scope IS NOT NULL;
    """)
    # Store the base period in the application-defined header field.
    if scheme == "delta":
        db.execute("PRAGMA user_version = 5")
    return db


# Expect a marker every 16 KiB on random bytes. Resynchronize after an
# insertion without parsing version-dependent block headers.
marker = re.compile(rb"\x00[\x00-\x03]")


def split(stream):
    data = b""
    while True:
        data += stream.read(65536 - len(data))
        if not data:
            return
        match = marker.search(data, 4096)
        end = match.end() if match else len(data)
        yield data[:end]
        data = data[end:]


def save(db, source):
    digest = sha256()
    with db, source.open("rb") as stream:
        version = db.execute("INSERT INTO versions DEFAULT VALUES").lastrowid
        # A period of zero indexes all history. Otherwise the scope is the
        # most recent full save. Only that base contributes to the index.
        period = db.execute("PRAGMA user_version").fetchone()[0]
        base = version - (version - 1) % period if period else 0
        scope = base if not period or version == base else None
        for pos, part in enumerate(split(stream)):
            digest.update(part)
            key = crc32(part)
            row = db.execute("""SELECT id FROM pieces
                                WHERE scope = ? AND hash = ? AND data = ? LIMIT 1""",
                             (base, key, part)).fetchone()
            if row is None:
                piece = db.execute("INSERT INTO pieces(scope, hash, data) VALUES (?, ?, ?)",
                                   (scope, key, part)).lastrowid
            else:
                piece = row[0]
            db.execute("INSERT INTO parts VALUES (?, ?, ?)", (version, pos, piece))
        db.execute("UPDATE versions SET checksum = ? WHERE id = ?", (digest.digest(), version))
    return version


def export(db, version, target):
    row = db.execute("SELECT checksum FROM versions WHERE id = ?", (version,)).fetchone()
    if row is None:
        raise KeyError(version)
    rows = db.execute("""SELECT data FROM parts JOIN pieces ON pieces.id = parts.piece
                         WHERE version = ? ORDER BY pos""", (version,))
    digest = sha256()
    out = target.open("xb")
    try:
        with out:
            for (data,) in rows:
                digest.update(data)
                out.write(data)
        if digest.digest() != row[0]:
            raise ValueError("snapshot checksum mismatch")
    except BaseException:
        target.unlink(missing_ok=True)
        raise


def prune(db, keep):
    with db:
        for (version,) in db.execute("SELECT id FROM versions").fetchall():
            if version not in keep:
                db.execute("DELETE FROM versions WHERE id = ?", (version,))
                db.execute("DELETE FROM parts WHERE version = ?", (version,))
        db.execute("DELETE FROM pieces WHERE id NOT IN (SELECT piece FROM parts)")
