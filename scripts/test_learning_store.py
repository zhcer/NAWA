"""Standard-library unit tests for scripts/learning_store.py."""

import hashlib
import json
import sqlite3
import struct
import sys
import tempfile
import unittest
import wave
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
from learning_store import Store


def make_wav(path, seed=0, frames=160):
    """Create a short 16 kHz mono PCM16 WAV with deterministic content."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    samples = [((i * 17 + seed * 101) % 2000) - 1000 for i in range(frames)]
    pcm = struct.pack(f"<{frames}h", *samples)
    with wave.open(str(path), "wb") as writer:
        writer.setnchannels(1)
        writer.setsampwidth(2)
        writer.setframerate(16000)
        writer.writeframes(pcm)
    return path


def pcm_digest(path):
    with wave.open(str(path), "rb") as reader:
        pcm = reader.readframes(reader.getnframes())
    return hashlib.sha256(pcm).hexdigest()


class LearningStoreTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name).resolve()
        self.store = Store(self.root)
        self.inbox = self.root / "inbox"

    def write_event(self, event_id, seed=0, **overrides):
        wav = make_wav(self.inbox / f"{event_id}.wav", seed=seed)
        meta = {
            "id": event_id,
            "skill": "wake",
            "label": "positive",
            "source": "explicit_feedback",
            "confidence": 0.95,
        }
        meta.update(overrides)
        (self.inbox / f"{event_id}.json").write_text(
            json.dumps(meta), encoding="utf-8"
        )
        return wav, meta

    def test_ingest_valid_cleans_inbox_and_records_metadata(self):
        wav, _ = self.write_event("evt001", seed=1, confidence=0.9)
        expected = pcm_digest(wav)

        summary = self.store.ingest()

        self.assertEqual(summary["accepted"], 1)
        self.assertEqual(summary["rejected"], 0)
        self.assertFalse((self.inbox / "evt001.json").exists())
        self.assertFalse((self.inbox / "evt001.wav").exists())

        stored = (
            self.root
            / "samples"
            / "wake"
            / "train"
            / "positive"
            / f"{expected}.wav"
        )
        self.assertTrue(stored.is_file())
        self.assertEqual(
            self.store.counts("wake"),
            {
                "train": {"positive": 1, "negative": 0},
                "test": {"positive": 0, "negative": 0},
                "enroll": {"positive": 0, "negative": 0},
            },
        )
        rows = self.store.list_samples("wake")
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["digest"], expected)
        self.assertEqual(rows[0]["label"], "positive")
        self.assertEqual(rows[0]["split"], "train")
        self.assertEqual(rows[0]["source"], "explicit_feedback")
        self.assertEqual(rows[0]["confidence"], 0.9)
        self.assertTrue(rows[0]["created_at"])
        self.assertEqual(Path(rows[0]["path"]), stored)

    def test_low_confidence_is_rejected_and_quarantined(self):
        self.write_event("low001", seed=2, confidence=0.89)

        summary = self.store.ingest()

        self.assertEqual(summary["accepted"], 0)
        self.assertEqual(summary["rejected"], 1)
        self.assertFalse((self.inbox / "low001.json").exists())
        self.assertTrue((self.inbox / "low001.rejected").is_file())
        self.assertTrue((self.inbox / "low001.wav").is_file())
        self.assertEqual(self.store.list_samples("wake"), [])
        self.assertEqual(self.store.counts("wake")["train"]["positive"], 0)

        rescan = self.store.ingest()
        self.assertEqual(rescan["rejected"], 0)
        self.assertEqual(rescan["results"], [])

    def test_invalid_json_is_quarantined_without_rescan(self):
        bad = self.inbox / "broken.json"
        bad.write_text("{not valid json", encoding="utf-8")

        summary = self.store.ingest()

        self.assertEqual(summary["rejected"], 1)
        self.assertFalse(bad.exists())
        self.assertTrue((self.inbox / "broken.rejected").is_file())
        rescan = self.store.ingest()
        self.assertEqual(rescan["rejected"], 0)
        self.assertEqual(rescan["results"], [])

    def test_cross_split_add_is_rejected(self):
        src = make_wav(self.root / "manual" / "sample.wav", seed=3)
        digest = self.store.add("wake", "positive", "train", src)
        self.assertEqual(digest, pcm_digest(src))
        self.assertTrue(
            (
                self.root
                / "samples"
                / "wake"
                / "train"
                / "positive"
                / f"{digest}.wav"
            ).is_file()
        )

        with self.assertRaises(ValueError):
            self.store.add("wake", "positive", "test", src)
        with self.assertRaises(ValueError):
            self.store.add("wake", "negative", "enroll", src)

        self.assertEqual(self.store.counts("wake")["train"]["positive"], 1)
        self.assertEqual(self.store.counts("wake")["test"]["positive"], 0)
        self.assertEqual(self.store.counts("wake")["enroll"]["negative"], 0)
        self.assertEqual(len(self.store.list_samples("wake")), 1)

    def test_ingest_rejects_cross_split_audio(self):
        src = make_wav(self.root / "manual" / "heldout.wav", seed=4)
        self.store.add("wake", "positive", "test", src)
        make_wav(self.inbox / "leak.wav", seed=4)
        (self.inbox / "leak.json").write_text(
            json.dumps(
                {
                    "id": "leak",
                    "skill": "wake",
                    "label": "positive",
                    "source": "explicit_feedback",
                    "confidence": 0.95,
                }
            ),
            encoding="utf-8",
        )

        summary = self.store.ingest()

        self.assertEqual(summary["accepted"], 0)
        self.assertEqual(summary["rejected"], 1)
        self.assertTrue((self.inbox / "leak.rejected").is_file())
        self.assertFalse((self.inbox / "leak.json").exists())
        self.assertEqual(self.store.counts("wake")["train"]["positive"], 0)
        self.assertEqual(self.store.counts("wake")["test"]["positive"], 1)

    def test_pcm_dedupe_cleans_duplicate_pair(self):
        self.write_event("dup1", seed=5)
        self.write_event("dup2", seed=5)

        summary = self.store.ingest()

        self.assertEqual(summary["accepted"], 1)
        self.assertEqual(summary["duplicates"], 1)
        self.assertEqual(summary["rejected"], 0)
        self.assertEqual(self.store.counts("wake")["train"]["positive"], 1)
        for event_id in ("dup1", "dup2"):
            self.assertFalse((self.inbox / f"{event_id}.json").exists())
            self.assertFalse((self.inbox / f"{event_id}.wav").exists())
        stored = list(
            (self.root / "samples" / "wake" / "train" / "positive").glob("*.wav")
        )
        self.assertEqual(len(stored), 1)

    def test_digest_conflict_is_rejected(self):
        self.write_event("conflict_a", seed=6, label="positive")
        self.write_event("conflict_b", seed=6, label="negative")

        summary = self.store.ingest()

        self.assertEqual(summary["accepted"], 1)
        self.assertEqual(summary["rejected"], 1)
        self.assertTrue((self.inbox / "conflict_b.rejected").is_file())
        self.assertTrue((self.inbox / "conflict_b.wav").is_file())
        self.assertEqual(self.store.counts("wake")["train"]["positive"], 1)
        self.assertEqual(self.store.counts("wake")["train"]["negative"], 0)

    def test_forget_does_not_resurrect_from_inbox(self):
        self.write_event("forget001", seed=7)
        self.assertEqual(self.store.ingest()["accepted"], 1)
        row = self.store.list_samples("wake")[0]
        digest = row["digest"]
        stored = Path(row["path"])

        self.assertTrue(self.store.forget("wake", digest))
        self.assertFalse(stored.exists())
        self.assertEqual(self.store.list_samples("wake"), [])
        self.assertFalse(self.store.forget("wake", digest))

        self.store.ingest()
        self.assertEqual(self.store.list_samples("wake"), [])
        self.assertEqual(self.store.counts("wake")["train"]["positive"], 0)
        self.assertFalse(stored.exists())

    def test_delete_failure_keeps_index_and_file(self):
        src = make_wav(self.root / "manual" / "deletefail.wav", seed=8)
        digest = self.store.add("wake", "positive", "train", src)
        stored = Path(self.store.list_samples("wake")[0]["path"])
        real_unlink = Path.unlink

        def fail_target_unlink(path, *args, **kwargs):
            if Path(path).resolve() == stored.resolve():
                raise PermissionError("simulated delete failure")
            return real_unlink(path, *args, **kwargs)

        with mock.patch.object(Path, "unlink", fail_target_unlink):
            with self.assertRaises(PermissionError):
                self.store.forget("wake", digest)

        self.assertTrue(stored.is_file())
        rows = self.store.list_samples("wake")
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["digest"], digest)

        self.assertTrue(self.store.forget("wake", digest))
        self.assertFalse(stored.exists())
        self.assertEqual(self.store.list_samples("wake"), [])

    def test_out_of_bounds_path_raises_and_keeps_index(self):
        src = make_wav(self.root / "manual" / "safe.wav", seed=9)
        digest = self.store.add("wake", "positive", "train", src)
        outside = self.root / "outside.wav"
        make_wav(outside, seed=10)

        conn = sqlite3.connect(str(self.store.db_path))
        try:
            conn.execute(
                "UPDATE samples SET relpath=? WHERE skill=? AND digest=?",
                ("../outside.wav", "wake", digest),
            )
            conn.commit()
        finally:
            conn.close()

        with self.assertRaises(ValueError):
            self.store.forget("wake", digest)

        self.assertTrue(outside.is_file())
        rows = self.store.list_samples("wake")
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["digest"], digest)

    def test_skills_are_isolated(self):
        src = make_wav(self.root / "shared_pcm.wav", seed=11)
        wake_digest = self.store.add("wake", "positive", "train", src)
        other_digest = self.store.add("other", "negative", "test", src)
        self.assertEqual(wake_digest, other_digest)

        self.assertEqual(self.store.counts("wake")["train"]["positive"], 1)
        self.assertEqual(self.store.counts("other")["test"]["negative"], 1)
        self.assertEqual(self.store.counts("wake")["test"]["negative"], 0)

        other_path = Path(self.store.list_samples("other")[0]["path"])
        self.assertTrue(other_path.is_file())
        self.assertTrue(self.store.forget("wake", wake_digest))

        self.assertEqual(self.store.counts("wake")["train"]["positive"], 0)
        self.assertEqual(self.store.list_samples("wake"), [])
        self.assertEqual(self.store.counts("other")["test"]["negative"], 1)
        self.assertTrue(other_path.is_file())
        self.assertFalse(self.store.forget("missing", other_digest))


if __name__ == "__main__":
    unittest.main()
