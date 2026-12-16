"""Exercise storage and recovery on disposable databases."""
import random
import sqlite3
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from store import create, export, prune, save


class Snapshots(unittest.TestCase):
    def test_history(self):
        for scheme in ("delta", "chunks"):
            with self.subTest(scheme=scheme), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                source, target = root / "input", root / "output"
                path = root / "history"
                data = random.Random(281).randbytes(500000)
                db = create(path, scheme)
                for i in range(1, 11):
                    source.write_bytes(data + bytes([i]))
                    self.assertEqual(save(db, source), i)
                db.close()
                # Two periodic bases vs one shared copy plus changed tails.
                self.assertLess(path.stat().st_size, 2000000 if scheme == "delta" else 1000000)

                db = sqlite3.connect(path)
                with db:
                    db.execute("""CREATE TRIGGER interrupt BEFORE INSERT ON parts
                                  WHEN NEW.pos = 1 BEGIN
                                  SELECT RAISE(ABORT, 'interrupted'); END""")
                source.write_bytes(data[::-1])
                with self.assertRaisesRegex(sqlite3.IntegrityError, "interrupted"):
                    save(db, source)
                db.close()

                db = sqlite3.connect(path)
                db.execute("DROP TRIGGER interrupt")
                self.assertEqual(db.execute("SELECT count(*) FROM versions").fetchone()[0], 10)
                for i in (6, 1, 10, 2, 9, 4, 3, 8, 7, 5):
                    export(db, i, target)
                    self.assertEqual(target.read_bytes(), data + bytes([i]))
                    target.unlink()
                tail = db.execute("""SELECT piece FROM parts WHERE version = 1
                                     ORDER BY pos DESC LIMIT 1""").fetchone()[0]
                prune(db, [3, 8])
                missing = db.execute("SELECT id FROM pieces WHERE id = ?", (tail,))
                self.assertIsNone(missing.fetchone())
                unused = db.execute("SELECT id FROM pieces EXCEPT SELECT piece FROM parts")
                self.assertEqual(unused.fetchall(), [])
                for i in (3, 8):
                    export(db, i, target)
                    self.assertEqual(target.read_bytes(), data + bytes([i]))
                    target.unlink()
                with self.assertRaises(KeyError):
                    export(db, 1, target)
                self.assertEqual(save(db, source), 11)
                export(db, 11, target)
                self.assertEqual(source.read_bytes(), target.read_bytes())
                with self.assertRaises(FileExistsError):
                    export(db, 3, target)
                target.unlink()
                with db:
                    db.execute("DELETE FROM parts WHERE version = 11 AND pos = 0")
                with self.assertRaisesRegex(ValueError, "checksum"):
                    export(db, 11, target)
                self.assertFalse(target.exists())
                db.close()

    def test_reuse(self):
        first, middle, last = [c * 5000 + b"\x00\x01" for c in (b"a", b"b", b"c")]
        base = first + middle + last
        shifted = first + b"insert" + middle + last
        for scheme in ("delta", "chunks"):
            with self.subTest(scheme=scheme), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                db = create(root / "history", scheme)
                parts = {}
                for value in (base, shifted, shifted, base, base, base, base):
                    (root / "input").write_bytes(value)
                    i = save(db, root / "input")
                    rows = db.execute("SELECT piece FROM parts WHERE version = ? ORDER BY pos", (i,))
                    parts[i] = [row[0] for row in rows]
                    export(db, i, root / str(i))
                    self.assertEqual((root / str(i)).read_bytes(), value)

                self.assertEqual(len(parts[1]), 3)
                self.assertEqual(parts[2][2], parts[1][2])
                self.assertNotEqual(parts[2][1], parts[1][1])
                self.assertEqual(parts[1], parts[5])
                self.assertEqual(parts[6], parts[7])
                if scheme == "delta":
                    self.assertNotEqual(parts[2][1], parts[3][1])
                    self.assertTrue(set(parts[5]).isdisjoint(parts[6]))
                else:
                    self.assertEqual(parts[2], parts[3])
                    self.assertEqual(parts[5], parts[6])
                db.close()

    def test_collision(self):
        with tempfile.TemporaryDirectory() as tmp, patch("store.crc32", return_value=0):
            root = Path(tmp)
            db = create(root / "history", "chunks")
            for value in (b"abc", b"def", b"abc"):
                (root / "input").write_bytes(value)
                save(db, root / "input")
            self.assertEqual(db.execute("SELECT count(*) FROM pieces").fetchone()[0], 2)
            for i, value in enumerate((b"abc", b"def", b"abc"), 1):
                export(db, i, root / "output")
                self.assertEqual((root / "output").read_bytes(), value)
                (root / "output").unlink()
            db.close()


if __name__ == "__main__":
    unittest.main()
