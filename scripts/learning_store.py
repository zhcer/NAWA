"""Local SQLite-based learning event and audio sample store (stdlib only)."""

import hashlib
import json
import math
import os
import re
import shutil
import sqlite3
import tempfile
import wave
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path

LABELS = ("positive", "negative")
SPLITS = ("train", "test", "enroll")
SKILL_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,63}$")
ID_RE = re.compile(r"^[A-Za-z0-9_-]{1,128}$")
HASH_RE = re.compile(r"^[0-9a-fA-F]{64}$")
SOURCE_MAX = 128

SCHEMA = """
CREATE TABLE IF NOT EXISTS samples (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    skill TEXT NOT NULL,
    digest TEXT NOT NULL,
    label TEXT NOT NULL,
    split TEXT NOT NULL,
    relpath TEXT NOT NULL UNIQUE,
    source TEXT NOT NULL,
    confidence REAL,
    created_at TEXT NOT NULL,
    UNIQUE (skill, digest)
);
CREATE INDEX IF NOT EXISTS idx_samples_skill_split
    ON samples (skill, split);
CREATE TABLE IF NOT EXISTS history (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    skill TEXT NOT NULL,
    state TEXT NOT NULL,
    detail TEXT NOT NULL,
    created_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_history_skill_id
    ON history (skill, id DESC);
"""


def _now():
    return (
        datetime.now(timezone.utc)
        .isoformat(timespec="seconds")
        .replace("+00:00", "Z")
    )


def _skill(value):
    if not isinstance(value, str) or not SKILL_RE.fullmatch(value):
        raise ValueError("invalid skill")
    return value


def _source(value):
    if not isinstance(value, str) or not value.strip() or len(value) > SOURCE_MAX:
        raise ValueError("invalid source")
    return value


def _confidence(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError("invalid confidence")
    try:
        confidence = float(value)
    except (OverflowError, ValueError) as exc:
        raise ValueError("invalid confidence") from exc
    if not math.isfinite(confidence) or confidence < 0.9 or confidence > 1.0:
        raise ValueError("confidence must be between 0.9 and 1.0")
    return confidence


def _inside(path, base):
    try:
        Path(path).resolve().relative_to(Path(base).resolve())
        return True
    except (ValueError, OSError):
        return False


def _pcm_digest(path):
    """Validate a 16 kHz mono PCM16 WAV and hash its raw PCM payload."""
    wav_path = Path(path)
    if not wav_path.is_file():
        raise ValueError("wav file missing")
    try:
        reader = wave.open(str(wav_path), "rb")
    except Exception as exc:
        raise ValueError("invalid wav") from exc
    try:
        if reader.getcomptype() != "NONE":
            raise ValueError("wav must be PCM")
        if (
            reader.getnchannels() != 1
            or reader.getsampwidth() != 2
            or reader.getframerate() != 16000
        ):
            raise ValueError("wav must be 16k mono PCM16")
        frame_count = reader.getnframes()
        if frame_count <= 0:
            raise ValueError("wav is empty")
        pcm = reader.readframes(frame_count)
        expected = frame_count * reader.getnchannels() * reader.getsampwidth()
        if len(pcm) != expected:
            raise ValueError("invalid wav data length")
        return hashlib.sha256(pcm).hexdigest()
    except ValueError:
        raise
    except Exception as exc:
        raise ValueError("invalid wav") from exc
    finally:
        try:
            reader.close()
        except Exception:
            pass


class Store:
    def __init__(self, root):
        self.root = Path(root).expanduser().resolve()
        self.inbox = self.root / "inbox"
        self.samples = self.root / "samples"
        self.db_path = self.root / "store.db"
        self.root.mkdir(parents=True, exist_ok=True)
        self.inbox.mkdir(parents=True, exist_ok=True)
        self.samples.mkdir(parents=True, exist_ok=True)
        with self._db() as conn:
            conn.executescript(SCHEMA)

    def _connect(self):
        conn = sqlite3.connect(str(self.db_path), timeout=10.0)
        conn.row_factory = sqlite3.Row
        return conn

    @contextmanager
    def _db(self):
        conn = self._connect()
        try:
            yield conn
            conn.commit()
        except BaseException:
            conn.rollback()
            raise
        finally:
            conn.close()

    def _dest_path(self, skill, split, label, digest):
        path = self.samples / skill / split / label / f"{digest}.wav"
        if not _inside(path, self.samples):
            raise ValueError("unsafe sample path")
        return path

    def _relpath(self, path):
        return path.relative_to(self.root).as_posix()

    @staticmethod
    def _save_wav(src, dest):
        dest.parent.mkdir(parents=True, exist_ok=True)
        if src.resolve() == dest.resolve():
            return
        fd, tmp = tempfile.mkstemp(
            prefix=".tmp-", suffix=".wav", dir=str(dest.parent)
        )
        os.close(fd)
        try:
            shutil.copyfile(str(src), tmp)
            os.replace(tmp, str(dest))
        finally:
            if os.path.exists(tmp):
                try:
                    os.unlink(tmp)
                except OSError:
                    pass

    def _quarantine(self, meta_path):
        """Rename a bad inbox JSON to .rejected without leaving the inbox."""
        meta_path = Path(meta_path)
        if meta_path.parent != self.inbox or meta_path.suffix != ".json":
            return None
        if meta_path.is_symlink() or not meta_path.is_file():
            return None
        if not _inside(meta_path, self.inbox):
            return None
        dest = meta_path.with_suffix(".rejected")
        index = 1
        while dest.exists() or dest.is_symlink():
            dest = meta_path.with_name(f"{meta_path.stem}.{index}.rejected")
            index += 1
        if (
            dest.parent != self.inbox
            or dest.suffix != ".rejected"
            or dest.is_symlink()
            or not _inside(dest, self.inbox)
        ):
            return None
        os.replace(str(meta_path), str(dest))
        return dest

    def _remove_pair(self, meta_path, wav_path):
        """Delete only a verified, non-symlink JSON/WAV pair in the inbox."""
        meta_path = Path(meta_path)
        wav_path = Path(wav_path)
        if meta_path.parent != self.inbox or wav_path.parent != self.inbox:
            return False
        if meta_path.suffix != ".json" or wav_path.suffix != ".wav":
            return False
        sid = meta_path.stem
        if not ID_RE.fullmatch(sid) or wav_path.stem != sid:
            return False
        if (
            meta_path.name != f"{sid}.json"
            or wav_path.name != f"{sid}.wav"
        ):
            return False
        if meta_path.is_symlink() or wav_path.is_symlink():
            return False
        if not meta_path.is_file() or not wav_path.is_file():
            return False
        if not (_inside(meta_path, self.inbox) and _inside(wav_path, self.inbox)):
            return False
        meta_path.unlink()
        wav_path.unlink()
        return True

    def ingest(self):
        """Scan inbox JSON/WAV pairs without letting one bad item block others."""
        summary = {
            "accepted": 0,
            "ingested": 0,
            "duplicates": 0,
            "rejected": 0,
            "results": [],
        }
        if self.inbox.is_symlink() or not self.inbox.is_dir():
            return summary
        try:
            files = sorted(
                (
                    p
                    for p in self.inbox.iterdir()
                    if p.suffix == ".json" and (p.is_symlink() or p.is_file())
                ),
                key=lambda p: p.name,
            )
        except OSError as exc:
            summary["rejected"] += 1
            summary["results"].append(
                {"id": "", "status": "rejected", "detail": str(exc)}
            )
            return summary

        for meta_path in files:
            sid = meta_path.stem
            try:
                if meta_path.is_symlink():
                    raise ValueError("symlink json rejected")
                if meta_path.parent != self.inbox or not meta_path.is_file():
                    raise ValueError("invalid inbox json entry")
                if not ID_RE.fullmatch(sid):
                    raise ValueError("unsafe event id")
                raw = json.loads(meta_path.read_text(encoding="utf-8"))
                if not isinstance(raw, dict):
                    raise ValueError("metadata must be a JSON object")
                if raw.get("id") != sid:
                    raise ValueError("id does not match filename")
                skill = _skill(raw.get("skill"))
                label = raw.get("label")
                if label not in LABELS:
                    raise ValueError("invalid label")
                source = _source(raw.get("source"))
                confidence = _confidence(raw.get("confidence"))

                wav_path = self.inbox / f"{sid}.wav"
                if wav_path.is_symlink():
                    raise ValueError("symlink wav rejected")
                if wav_path.parent != self.inbox or not wav_path.is_file():
                    raise ValueError("matching wav is missing")
                if meta_path.name != f"{sid}.json" or wav_path.name != f"{sid}.wav":
                    raise ValueError("json/wav pair mismatch")
                digest = _pcm_digest(wav_path)

                with self._db() as conn:
                    existing = conn.execute(
                        "SELECT label, split FROM samples "
                        "WHERE skill=? AND digest=?",
                        (skill, digest),
                    ).fetchone()
                if existing is not None:
                    if existing["label"] == label and existing["split"] == "train":
                        if not self._remove_pair(meta_path, wav_path):
                            raise ValueError("cannot safely remove duplicate pair")
                        summary["duplicates"] += 1
                        summary["results"].append(
                            {"id": sid, "status": "duplicate", "digest": digest}
                        )
                        continue
                    raise ValueError("digest conflict or cross-split leakage")

                dest = self._dest_path(skill, "train", label, digest)
                self._save_wav(wav_path, dest)
                try:
                    with self._db() as conn:
                        conn.execute(
                            "INSERT INTO samples "
                            "(skill, digest, label, split, relpath, source, "
                            "confidence, created_at) VALUES (?,?,?,?,?,?,?,?)",
                            (
                                skill,
                                digest,
                                label,
                                "train",
                                self._relpath(dest),
                                source,
                                confidence,
                                _now(),
                            ),
                        )
                except Exception:
                    try:
                        dest.unlink()
                    except OSError:
                        pass
                    raise

                # The transaction above has committed; now clear the inbox pair.
                cleanup_detail = None
                try:
                    if not self._remove_pair(meta_path, wav_path):
                        cleanup_detail = "inbox cleanup skipped"
                except OSError as exc:
                    cleanup_detail = f"inbox cleanup failed: {exc}"
                summary["accepted"] += 1
                summary["ingested"] += 1
                result = {"id": sid, "status": "accepted", "digest": digest}
                if cleanup_detail:
                    result["detail"] = cleanup_detail
                summary["results"].append(result)
            except Exception as exc:
                summary["rejected"] += 1
                quarantined = None
                try:
                    quarantined = self._quarantine(meta_path)
                except OSError:
                    quarantined = None
                result = {"id": sid, "status": "rejected", "detail": str(exc)}
                if quarantined is not None:
                    result["quarantined"] = quarantined.name
                summary["results"].append(result)
        return summary

    def add(self, skill, label, split, path):
        """Manually import a validated WAV, rejecting cross-split leakage."""
        skill = _skill(skill)
        if label not in LABELS:
            raise ValueError("invalid label")
        if split not in SPLITS:
            raise ValueError("invalid split")
        try:
            src = Path(path)
        except TypeError as exc:
            raise ValueError("invalid path") from exc
        if src.is_symlink():
            raise ValueError("symlink source rejected")
        if not src.is_file():
            raise ValueError("source wav missing")
        digest = _pcm_digest(src)

        with self._db() as conn:
            row = conn.execute(
                "SELECT label, split FROM samples WHERE skill=? AND digest=?",
                (skill, digest),
            ).fetchone()
        if row is not None:
            if row["split"] != split:
                raise ValueError("cross-split leakage rejected")
            if row["label"] != label:
                raise ValueError("digest label conflict rejected")
            dest = self._dest_path(skill, split, label, digest)
            if not dest.exists():
                self._save_wav(src, dest)
            return digest

        dest = self._dest_path(skill, split, label, digest)
        self._save_wav(src, dest)
        try:
            with self._db() as conn:
                conn.execute(
                    "INSERT INTO samples "
                    "(skill, digest, label, split, relpath, source, "
                    "confidence, created_at) VALUES (?,?,?,?,?,?,?,?)",
                    (
                        skill,
                        digest,
                        label,
                        split,
                        self._relpath(dest),
                        "manual",
                        None,
                        _now(),
                    ),
                )
        except Exception:
            try:
                dest.unlink()
            except OSError:
                pass
            raise
        return digest

    def counts(self, skill):
        """Return split -> label -> count for one skill."""
        skill = _skill(skill)
        out = {split: {label: 0 for label in LABELS} for split in SPLITS}
        with self._db() as conn:
            rows = conn.execute(
                "SELECT split, label, COUNT(*) AS n FROM samples "
                "WHERE skill=? GROUP BY split, label",
                (skill,),
            ).fetchall()
        for row in rows:
            if row["split"] in out and row["label"] in LABELS:
                out[row["split"]][row["label"]] = row["n"]
        return out

    def fingerprint(self, skill):
        """Return a deterministic digest of the skill's training set."""
        skill = _skill(skill)
        with self._db() as conn:
            rows = conn.execute(
                "SELECT digest, label FROM samples "
                "WHERE skill=? AND split='train' ORDER BY digest",
                (skill,),
            ).fetchall()
        digest = hashlib.sha256()
        for row in rows:
            digest.update(row["label"].encode("ascii"))
            digest.update(b":")
            digest.update(row["digest"].encode("ascii"))
            digest.update(b"\n")
        return digest.hexdigest()

    def record(self, skill, state, detail=None):
        """Append one training-history entry."""
        skill = _skill(skill)
        if not isinstance(state, str) or not state.strip():
            raise ValueError("invalid state")
        payload = json.dumps(detail, ensure_ascii=False, default=str)
        with self._db() as conn:
            cur = conn.execute(
                "INSERT INTO history (skill, state, detail, created_at) "
                "VALUES (?,?,?,?)",
                (skill, state, payload, _now()),
            )
            return cur.lastrowid

    def history(self, skill):
        """Return up to the 10 latest history entries, newest first."""
        skill = _skill(skill)
        with self._db() as conn:
            rows = conn.execute(
                "SELECT state, detail, created_at FROM history "
                "WHERE skill=? ORDER BY id DESC LIMIT 10",
                (skill,),
            ).fetchall()
        out = []
        for row in rows:
            try:
                detail = json.loads(row["detail"])
            except (TypeError, ValueError):
                detail = row["detail"]
            out.append(
                {
                    "state": row["state"],
                    "detail": detail,
                    "created_at": row["created_at"],
                }
            )
        return out

    def forget(self, skill, digest):
        """Delete one stored WAV and its index row; return whether it existed.

        Unsafe paths and deletion errors propagate while the index row is kept.
        A missing audio file is treated as already deleted.
        """
        skill = _skill(skill)
        if not isinstance(digest, str) or not HASH_RE.fullmatch(digest):
            raise ValueError("invalid digest")
        digest = digest.lower()
        with self._db() as conn:
            row = conn.execute(
                "SELECT relpath FROM samples WHERE skill=? AND digest=?",
                (skill, digest),
            ).fetchone()
            if row is None:
                return False
            target = self.root / row["relpath"]
            if target == self.samples or not _inside(target, self.samples):
                raise ValueError("unsafe sample path")
            try:
                target.unlink()
            except FileNotFoundError:
                pass
            conn.execute(
                "DELETE FROM samples WHERE skill=? AND digest=?",
                (skill, digest),
            )
        return True

    def list_samples(self, skill):
        """Return metadata dicts for all samples belonging to one skill."""
        skill = _skill(skill)
        with self._db() as conn:
            rows = conn.execute(
                "SELECT digest, label, split, relpath, source, confidence, "
                "created_at FROM samples WHERE skill=? ORDER BY id",
                (skill,),
            ).fetchall()
        return [
            {
                "skill": skill,
                "digest": row["digest"],
                "label": row["label"],
                "split": row["split"],
                "path": str(self.root / row["relpath"]),
                "source": row["source"],
                "confidence": row["confidence"],
                "created_at": row["created_at"],
            }
            for row in rows
        ]
