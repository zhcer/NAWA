#!/usr/bin/env python3
"""Local WakeNet learning worker CLI.

Generic scheduler logic lives in Scheduler; WakeNet-specific directory layout
and calls to the sibling wakenet_train.py / wakenet_profile.py commands live in
WakeAdapter. Sample storage and inbox ingestion are delegated to learning_store.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import subprocess
import sys
import tempfile
import time
from datetime import datetime, timezone
from pathlib import Path

DEFAULT_ROOT = "data/learning"
DEFAULT_MODELS = "models/kws/wakenet"
SKILL = "wake"

DEFAULT_POLICY = {
    "min_pos": 20,
    "min_neg": 10,
    "idle_seconds": 600,
    "cooldown_seconds": 86400,
    "shadow_seconds": 86400,
    "auto_promote": False,
    "min_test_pos": 20,
    "min_test_neg": 100,
}

INT_POLICY_KEYS = ("min_pos", "min_neg", "min_test_pos", "min_test_neg")
SECONDS_POLICY_KEYS = ("idle_seconds", "cooldown_seconds", "shadow_seconds")

SPLITS = ("train", "test", "enroll")
LABELS = ("positive", "negative")

AUDIO_EXTENSIONS = {
    ".wav", ".wave", ".flac", ".ogg", ".oga", ".opus",
    ".mp3", ".m4a", ".aac", ".pcm", ".raw",
}
WAV_EXTENSIONS = {".wav"}

POS_KEYS = ("positive", "positives", "pos", "p", "1", 1)
NEG_KEYS = ("negative", "negatives", "neg", "n", "0", 0)

VERSION_JSON_RE = re.compile(r"^v([1-9]\d*)\.json$")
STAGED_RE = re.compile(r"staged\s+version=(\d+)")
METRICS_RE = re.compile(
    r"positive=(\d+)\s+negative=(\d+)\s+tp=(\d+)\s+fn=(\d+)\s+"
    r"recall=([-+0-9.eE]+)\s+false_positive=(\d+)\s+fp=(\d+)\s+"
    r"fpr=([-+0-9.eE]+)"
)


class UserError(Exception):
    """Expected CLI/configuration error."""


def _now_iso(ts=None) -> str:
    if ts is None:
        ts = time.time()
    return datetime.fromtimestamp(float(ts), tz=timezone.utc).isoformat(timespec="seconds")


def _detail(value) -> str:
    if isinstance(value, str):
        return value
    try:
        return json.dumps(value, ensure_ascii=False, sort_keys=True, default=str)
    except (TypeError, ValueError):
        return str(value)


def _read_json(path: Path):
    try:
        text = path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise UserError(f"file not found: {path}") from exc
    except OSError as exc:
        raise UserError(f"cannot read {path}: {exc}") from exc
    try:
        return json.loads(text)
    except (json.JSONDecodeError, ValueError) as exc:
        raise UserError(f"invalid JSON in {path}: {exc}") from exc


def _read_json_optional(path: Path):
    if not path.is_file():
        return None
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError, json.JSONDecodeError):
        return None


def _atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(
        prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent)
    )
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(text)
            handle.flush()
            os.fsync(handle.fileno())
        os.replace(tmp_name, path)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def _write_json_atomic(path: Path, data) -> None:
    try:
        text = json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2) + "\n"
    except (TypeError, ValueError) as exc:
        raise UserError(f"cannot serialize JSON for {path}: {exc}") from exc
    _atomic_write_text(path, text)


# ---------------------------------------------------------------------------
# Policy and atomic worker state
# ---------------------------------------------------------------------------

def load_policy(root: Path) -> dict:
    path = root / "policy.json"
    if not path.is_file():
        policy = dict(DEFAULT_POLICY)
        _write_json_atomic(path, policy)
        return policy

    raw = _read_json(path)
    if not isinstance(raw, dict):
        raise UserError(f"policy must be a JSON object: {path}")

    policy = {}
    for key, default in DEFAULT_POLICY.items():
        value = raw.get(key, default)
        if key == "auto_promote":
            if not isinstance(value, bool):
                raise UserError(f"policy {key} must be a boolean")
            policy[key] = value
        elif key in INT_POLICY_KEYS:
            if isinstance(value, bool) or not isinstance(value, int) or value < 0:
                raise UserError(f"policy {key} must be a non-negative integer")
            policy[key] = value
        elif key in SECONDS_POLICY_KEYS:
            if (
                isinstance(value, bool)
                or not isinstance(value, (int, float))
                or not math.isfinite(float(value))
                or float(value) < 0.0
            ):
                raise UserError(f"policy {key} must be a non-negative number")
            policy[key] = float(value)
        else:
            policy[key] = value
    return policy


def _default_state(skill: str) -> dict:
    return {
        "skill": skill,
        "phase": "idle",
        "trained_fingerprint": None,
        "candidate_version": None,
        "baseline_version": None,
        "shadow_started_at": None,
        "metrics": None,
        "promoted_version": None,
        "failed_at": None,
        "cooldown_until": None,
        "last_error": None,
        "last_block": None,
        "updated_at": None,
    }


class StateStore:
    """Atomic JSON state keyed by skill under <root>/worker_state.json."""

    def __init__(self, root: Path):
        self.root = Path(root)
        self.path = self.root / "worker_state.json"

    def _load_all(self) -> dict:
        if not self.path.is_file():
            return {"skills": {}}
        data = _read_json(self.path)
        if not isinstance(data, dict):
            raise UserError(f"invalid worker state: {self.path}")
        skills = data.get("skills")
        if skills is None:
            data = {"skills": {}}
        elif not isinstance(skills, dict):
            raise UserError(f"invalid worker state skills map: {self.path}")
        return data

    def get(self, skill: str) -> dict:
        data = self._load_all()
        stored = data["skills"].get(skill, {})
        state = _default_state(skill)
        if isinstance(stored, dict):
            state.update(stored)
        return state

    def put(self, skill: str, state: dict) -> None:
        data = self._load_all()
        data["skills"][skill] = state
        _write_json_atomic(self.path, data)


class ProcessLock:
    """Cross-platform non-blocking single-process lock file."""

    def __init__(self, path: Path):
        self.path = Path(path)
        self._file = None

    def acquire(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        handle = open(self.path, "a+b")
        try:
            if os.name == "nt":
                import msvcrt

                handle.seek(0, os.SEEK_END)
                if handle.tell() == 0:
                    handle.write(b"\0")
                    handle.flush()
                handle.seek(0)
                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(handle.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except (OSError, IOError) as exc:
            try:
                handle.close()
            except OSError:
                pass
            raise UserError(
                "another learning worker/watch is using this root; "
                f"stop the running watch first (lock: {self.path})"
            ) from exc
        self._file = handle

    def release(self) -> None:
        handle = self._file
        self._file = None
        if handle is None:
            return
        try:
            if os.name == "nt":
                import msvcrt

                handle.seek(0)
                try:
                    msvcrt.locking(handle.fileno(), msvcrt.LK_UNLCK, 1)
                except OSError:
                    pass
            else:
                import fcntl

                try:
                    fcntl.flock(handle.fileno(), fcntl.LOCK_UN)
                except OSError:
                    pass
        finally:
            try:
                handle.close()
            except OSError:
                pass

    def __enter__(self):
        self.acquire()
        return self

    def __exit__(self, exc_type, exc, tb):
        self.release()
        return False


# ---------------------------------------------------------------------------
# learning_store helpers
# ---------------------------------------------------------------------------

def open_store(root: Path):
    script_dir = str(Path(__file__).resolve().parent)
    if script_dir not in sys.path:
        sys.path.insert(0, script_dir)
    cwd = str(Path.cwd())
    if cwd not in sys.path:
        sys.path.insert(1, cwd)
    try:
        import learning_store
    except ImportError as exc:
        raise UserError(
            "cannot import learning_store (expected sibling scripts/learning_store.py "
            "or on PYTHONPATH)"
        ) from exc
    store_cls = getattr(learning_store, "Store", None)
    if store_cls is None:
        raise UserError("learning_store does not expose Store(root)")
    return store_cls(root)


def _as_count(value):
    if isinstance(value, bool):
        return None
    if isinstance(value, int) and value >= 0:
        return value
    if isinstance(value, float) and math.isfinite(value) and value.is_integer() and value >= 0:
        return int(value)
    return None


def _get_any_count(mapping: dict, keys):
    for key in keys:
        if key in mapping:
            value = _as_count(mapping[key])
            if value is not None:
                return value
    lowered = {}
    for key, value in mapping.items():
        if isinstance(key, str):
            lowered[key.lower()] = value
    for key in keys:
        if isinstance(key, str):
            lkey = key.lower()
            if lkey in lowered:
                value = _as_count(lowered[lkey])
                if value is not None:
                    return value
    return None


def _label_name(value):
    if isinstance(value, bool):
        return "positive" if value else "negative"
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        if int(value) == 1:
            return "positive"
        if int(value) == 0:
            return "negative"
        return None
    if isinstance(value, str):
        text = value.strip().lower()
        if text in ("positive", "pos", "1", "true", "yes", "y"):
            return "positive"
        if text in ("negative", "neg", "0", "false", "no", "n"):
            return "negative"
    return None


def parse_store_counts(raw) -> dict:
    """Best-effort normalization of Store.counts() return values."""
    result = {}

    def set_split(split, pos, neg):
        pos = int(pos or 0)
        neg = int(neg or 0)
        old = result.get(split)
        if old is None:
            result[split] = (pos, neg)
        else:
            result[split] = (max(old[0], pos), max(old[1], neg))

    if not isinstance(raw, dict):
        return result

    # Nested form: {"train": {"positive": 2, "negative": 3}, ...}
    for split in SPLITS:
        if split in raw:
            value = raw[split]
            if isinstance(value, dict):
                pos = _get_any_count(value, POS_KEYS)
                neg = _get_any_count(value, NEG_KEYS)
                if pos is not None or neg is not None:
                    set_split(split, pos or 0, neg or 0)
            elif isinstance(value, (list, tuple)):
                pos = neg = 0
                counted = False
                for item in value:
                    if isinstance(item, dict):
                        label = _label_name(item.get("label"))
                        if label == "positive":
                            pos += 1
                            counted = True
                        elif label == "negative":
                            neg += 1
                            counted = True
                if counted:
                    set_split(split, pos, neg)
                elif len(value) == 2:
                    a = _as_count(value[0])
                    b = _as_count(value[1])
                    if a is not None and b is not None:
                        set_split(split, a, b)

    # Flat form: {"train_positive": 2, "negative_test": 3, ...}
    label_aliases = (
        ("positive", True), ("positives", True), ("pos", True),
        ("negative", False), ("negatives", False), ("neg", False),
    )
    for key, value in raw.items():
        if not isinstance(key, str):
            continue
        count = _as_count(value)
        if count is None:
            continue
        norm = key.lower().replace("/", "_").replace("-", "_").replace(" ", "_")
        for split in SPLITS:
            for label, is_positive in label_aliases:
                if norm in (f"{split}_{label}", f"{label}_{split}"):
                    old = result.get(split, (0, 0))
                    if is_positive:
                        set_split(split, max(old[0], count), old[1])
                    else:
                        set_split(split, old[0], max(old[1], count))

    # Label-first nested form: {"positive": {"train": 2}, "negative": {...}}
    for keys, is_positive in ((POS_KEYS, True), (NEG_KEYS, False)):
        for key in keys:
            if key in raw and isinstance(raw[key], dict):
                nested = raw[key]
                for split in SPLITS:
                    count = _as_count(nested.get(split))
                    if count is not None:
                        old = result.get(split, (0, 0))
                        if is_positive:
                            set_split(split, max(old[0], count), old[1])
                        else:
                            set_split(split, old[0], max(old[1], count))
                break

    # Total-only form: treat positive/negative as training counts.
    if not result:
        pos = _get_any_count(raw, POS_KEYS)
        neg = _get_any_count(raw, NEG_KEYS)
        if pos is not None or neg is not None:
            set_split("train", pos or 0, neg or 0)

    return result


def _scan_file_count(directory: Path, suffixes) -> int:
    if not directory.is_dir():
        return 0
    try:
        return sum(
            1
            for path in directory.rglob("*")
            if path.is_file() and path.suffix.lower() in suffixes
        )
    except OSError:
        return 0


# ---------------------------------------------------------------------------
# WakeNet adapter
# ---------------------------------------------------------------------------

class WakeAdapter:
    """WakeNet-specific training/staging/evaluation/promotion adapter."""

    skill = SKILL

    def __init__(self, root: Path, models_root: Path, store):
        self.root = Path(root)
        self.models_root = Path(models_root)
        self.store = store
        self.script_dir = Path(__file__).resolve().parent
        self.train_script = self.script_dir / "wakenet_train.py"
        self.profile_script = self.script_dir / "wakenet_profile.py"
        self.python = sys.executable or "python"

        samples = self.root / "samples" / SKILL
        self.train_dir = samples / "train"
        self.test_dir = samples / "test"
        self.enroll_dir = samples / "enroll"
        self.train_pos = self.train_dir / "positive"
        self.train_neg = self.train_dir / "negative"
        self.test_pos = self.test_dir / "positive"
        self.test_neg = self.test_dir / "negative"
        self.enroll_pos = self.enroll_dir / "positive"
        self.workdir = self.root / "work" / SKILL

    def _parsed_counts(self) -> dict:
        try:
            raw = self.store.counts(SKILL)
        except Exception:
            return {}
        return parse_store_counts(raw)

    def _max_count(self, split: str, label_index: int, directory: Path, suffixes) -> int:
        scanned = _scan_file_count(directory, suffixes)
        parsed = self._parsed_counts().get(split, (0, 0))[label_index]
        return max(scanned, int(parsed or 0))

    def training_counts(self):
        pos = self._max_count("train", 0, self.train_pos, WAV_EXTENSIONS)
        neg = self._max_count("train", 1, self.train_neg, WAV_EXTENSIONS)
        return pos, neg

    def validation_counts(self):
        pos = self._max_count("test", 0, self.test_pos, AUDIO_EXTENSIONS)
        neg = self._max_count("test", 1, self.test_neg, AUDIO_EXTENSIONS)
        return pos, neg

    def has_validation_files(self) -> bool:
        return (
            _scan_file_count(self.test_pos, AUDIO_EXTENSIONS) > 0
            and _scan_file_count(self.test_neg, AUDIO_EXTENSIONS) > 0
        )

    def has_enroll_files(self) -> bool:
        return _scan_file_count(self.enroll_pos, AUDIO_EXTENSIONS) > 0

    def _run(self, cmd, label: str) -> str:
        try:
            proc = subprocess.run(
                cmd,
                cwd=str(self.script_dir),
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
            )
        except OSError as exc:
            raise RuntimeError(f"{label} failed to start: {exc}") from exc
        output = (proc.stdout or "") + (proc.stderr or "")
        if proc.returncode != 0:
            tail = output[-4000:].strip()
            raise RuntimeError(f"{label} exited with code {proc.returncode}: {tail}")
        return output

    def _version_numbers(self):
        versions = set()
        if self.models_root.is_dir():
            for path in self.models_root.iterdir():
                match = re.fullmatch(r"v([1-9]\d*)\.(?:json|onnx)", path.name)
                if match and path.is_file():
                    versions.add(int(match.group(1)))
        return versions

    def train(self, fingerprint: str, workdir: Path) -> Path:
        self.workdir.mkdir(parents=True, exist_ok=True)
        out_path = self.workdir / "candidate.onnx"
        cmd = [
            self.python,
            str(self.train_script),
            "train",
            "--positive", str(self.train_pos),
            "--negative", str(self.train_neg),
            "--out", str(out_path),
            "--arch", "cnn",
            "--epochs", "35",
        ]
        self._run(cmd, "wakenet_train.py")
        if not out_path.is_file():
            raise RuntimeError(f"wakenet_train.py did not create {out_path}")
        return out_path

    def stage(self, model_path: Path, fingerprint: str) -> int:
        before = self._version_numbers()
        cmd = [
            self.python,
            str(self.profile_script),
            "stage",
            "--root", str(self.models_root),
            "--model", str(model_path),
            "--training", str(self.train_dir),
            "--keep-active",
        ]
        if self.has_enroll_files():
            cmd += ["--enroll", str(self.enroll_pos)]
        output = self._run(cmd, "wakenet_profile.py stage")
        match = STAGED_RE.search(output)
        if match:
            return int(match.group(1))
        after = self._version_numbers()
        new_versions = after - before
        if len(new_versions) == 1:
            return int(next(iter(new_versions)))
        raise RuntimeError(
            f"could not determine staged version from wakenet_profile.py output: {output[-1000:]}"
        )

    def evaluate(self, version: int) -> dict:
        cmd = [
            self.python,
            str(self.profile_script),
            "evaluate",
            "--root", str(self.models_root),
            "--positive", str(self.test_pos),
            "--negative", str(self.test_neg),
            "--version", str(version),
        ]
        output = self._run(cmd, "wakenet_profile.py evaluate")
        match = METRICS_RE.search(output)
        if not match:
            return {"raw": output.strip()}
        return {
            "positive": int(match.group(1)),
            "negative": int(match.group(2)),
            "tp": int(match.group(3)),
            "fn": int(match.group(4)),
            "recall": float(match.group(5)),
            "false_positive": int(match.group(6)),
            "fp": int(match.group(7)),
            "fpr": float(match.group(8)),
        }

    def promote(self, version: int, min_pos: int, min_neg: int) -> str:
        cmd = [
            self.python,
            str(self.profile_script),
            "promote",
            "--root", str(self.models_root),
            "--positive", str(self.test_pos),
            "--negative", str(self.test_neg),
            "--version", str(version),
            "--confirm",
            "--min-positive", str(int(min_pos)),
            "--min-negative", str(int(min_neg)),
        ]
        return self._run(cmd, "wakenet_profile.py promote")

    def rollback(self, version: int) -> str:
        cmd = [
            self.python,
            str(self.profile_script),
            "rollback",
            "--root", str(self.models_root),
            "--version", str(int(version)),
        ]
        return self._run(cmd, "wakenet_profile.py rollback")

    def current_publishable_version(self):
        official = _read_json_optional(self.models_root / "official.json")
        if isinstance(official, dict):
            version = official.get("version")
            if isinstance(version, int) and not isinstance(version, bool) and version > 0:
                if (self.models_root / f"v{version}.json").is_file():
                    return version

        active = _read_json_optional(self.models_root / "active.json")
        if isinstance(active, dict):
            version = active.get("version")
            enabled = active.get("enabled")
            if (
                isinstance(version, int)
                and not isinstance(version, bool)
                and version > 0
                and enabled is True
                and (self.models_root / f"v{version}.json").is_file()
            ):
                return version

        best = None
        if self.models_root.is_dir():
            for path in self.models_root.iterdir():
                match = VERSION_JSON_RE.fullmatch(path.name)
                if not match or not path.is_file():
                    continue
                record = _read_json_optional(path)
                if isinstance(record, dict) and record.get("promoted_at"):
                    number = int(match.group(1))
                    if best is None or number > best:
                        best = number
        return best

    def active_version(self):
        active = _read_json_optional(self.models_root / "active.json")
        if isinstance(active, dict):
            version = active.get("version")
            if isinstance(version, int) and not isinstance(version, bool) and version > 0:
                return version
        return None

    def model_summary(self) -> dict:
        active = _read_json_optional(self.models_root / "active.json")
        official = _read_json_optional(self.models_root / "official.json")
        summary = {
            "models_root": str(self.models_root),
            "active_version": None,
            "active_enabled": None,
            "official_version": None,
        }
        if isinstance(active, dict):
            version = active.get("version")
            if isinstance(version, int) and not isinstance(version, bool):
                summary["active_version"] = version
            enabled = active.get("enabled")
            if isinstance(enabled, bool):
                summary["active_enabled"] = enabled
        if isinstance(official, dict):
            version = official.get("version")
            if isinstance(version, int) and not isinstance(version, bool):
                summary["official_version"] = version
        if summary["official_version"] is None:
            summary["official_version"] = self.current_publishable_version()
        return summary


# ---------------------------------------------------------------------------
# Generic scheduler
# ---------------------------------------------------------------------------

class Scheduler:
    """Generic single-round scheduler separate from the WakeNet adapter."""

    def __init__(self, store, state_store: StateStore, adapter, policy: dict, clock=time.time):
        self.store = store
        self.state_store = state_store
        self.adapter = adapter
        self.policy = policy
        self.clock = clock

    def _record(self, event: str, detail) -> None:
        try:
            self.store.record(self.adapter.skill, event, _detail(detail))
        except Exception as exc:
            print(f"warning: store.record failed: {exc}", file=sys.stderr)

    def _save(self, state: dict) -> None:
        state["updated_at"] = _now_iso(self.clock())
        self.state_store.put(self.adapter.skill, state)

    def _clear_failure(self, state: dict) -> None:
        state["failed_at"] = None
        state["cooldown_until"] = None
        state["last_error"] = None

    def _block(self, state, reason, detail, now, extra=None, status=None):
        if state.get("last_block") != reason:
            state["last_block"] = reason
            self._save(state)
            payload = {"reason": reason, "detail": detail}
            if extra:
                payload.update(extra)
            self._record("blocked", payload)
        result = {"status": status or reason, "reason": reason, "detail": detail}
        if extra:
            result.update(extra)
        return result

    def _fail(self, state, now, exc, baseline=None, rollback=False, keep_candidate=False):
        rollback_error = None
        should_rollback = bool(rollback and baseline is not None)
        if should_rollback:
            try:
                if self.adapter.active_version() == int(baseline):
                    # stage kept the existing active.json intact; do not rewrite it.
                    should_rollback = False
            except Exception:
                pass
        if should_rollback:
            try:
                self.adapter.rollback(int(baseline))
            except Exception as rb_exc:
                rollback_error = str(rb_exc)

        if not keep_candidate:
            state["candidate_version"] = None
            state["shadow_started_at"] = None
            state["baseline_version"] = None

        error_text = str(exc)
        if rollback_error:
            error_text += f" | rollback failed: {rollback_error}"
        state["phase"] = "failed"
        state["failed_at"] = float(now)
        state["cooldown_until"] = float(now) + float(self.policy["cooldown_seconds"])
        state["last_error"] = error_text
        state["last_block"] = None
        self._save(state)
        self._record("failed", {
            "error": error_text,
            "baseline_version": baseline if rollback else None,
            "rolled_back": bool(should_rollback and not rollback_error),
            "candidate_version": state.get("candidate_version"),
        })
        result = {"status": "failed", "error": error_text}
        if rollback and baseline is not None:
            result["rolled_back_to"] = baseline if should_rollback and not rollback_error else None
        return result

    def tick(self) -> dict:
        state = self.state_store.get(self.adapter.skill)
        now = float(self.clock())

        if state.get("phase") == "failed":
            until = state.get("cooldown_until")
            if until is not None and now < float(until):
                remaining = float(until) - now
                return {
                    "status": "cooldown",
                    "cooldown_until": until,
                    "remaining_seconds": remaining,
                    "last_error": state.get("last_error"),
                }
            # Cooldown elapsed: recover and retry.
            state["phase"] = "idle"
            state["failed_at"] = None
            state["cooldown_until"] = None
            state["last_block"] = None
            self._save(state)

        try:
            return self._step(state, now)
        except Exception as exc:
            return self._fail(
                state,
                now,
                exc,
                baseline=state.get("baseline_version"),
                rollback=False,
                keep_candidate=state.get("candidate_version") is not None,
            )

    def _step(self, state: dict, now: float) -> dict:
        skill = self.adapter.skill
        fingerprint = self.store.fingerprint(skill)
        fingerprint = "" if fingerprint is None else str(fingerprint)

        candidate = state.get("candidate_version")
        if candidate is not None:
            if state.get("trained_fingerprint") != fingerprint:
                # New training data arrived during the shadow period. Restore old
                # production version before training a replacement candidate.
                baseline = state.get("baseline_version")
                if baseline is not None:
                    try:
                        needs_rollback = self.adapter.active_version() != int(baseline)
                    except Exception:
                        needs_rollback = True
                    if needs_rollback:
                        self.adapter.rollback(int(baseline))
                self._record("superseded", {
                    "candidate_version": candidate,
                    "new_fingerprint": fingerprint,
                    "baseline_version": baseline,
                })
                state["candidate_version"] = None
                state["shadow_started_at"] = None
                state["baseline_version"] = None
                state["phase"] = "idle"
                state["last_block"] = None
                self._save(state)
                candidate = None
            else:
                return self._shadow_step(state, now)

        train_pos, train_neg = self.adapter.training_counts()
        min_pos = int(self.policy["min_pos"])
        min_neg = int(self.policy["min_neg"])
        if train_pos < min_pos or train_neg < min_neg:
            return self._block(
                state,
                "insufficient_training",
                f"training positive={train_pos}/{min_pos} negative={train_neg}/{min_neg}",
                now,
                extra={"positive": train_pos, "negative": train_neg},
                status="waiting_data",
            )

        if state.get("trained_fingerprint") == fingerprint:
            if state.get("last_block") is not None:
                state["last_block"] = None
                self._save(state)
            return {"status": "idle", "fingerprint": fingerprint}

        baseline = self.adapter.current_publishable_version()
        state["baseline_version"] = baseline
        state["last_block"] = None
        self._save(state)
        self._record("training", {
            "fingerprint": fingerprint,
            "positive": train_pos,
            "negative": train_neg,
            "baseline_version": baseline,
        })

        stage_attempted = False
        try:
            model_path = self.adapter.train(fingerprint, self.adapter.workdir)
            stage_attempted = True
            version = self.adapter.stage(model_path, fingerprint)
            state["candidate_version"] = version
            self._save(state)
            self._record("staged", {"version": version, "fingerprint": fingerprint})

            metrics = None
            if self.adapter.has_validation_files():
                metrics = self.adapter.evaluate(version)
                state["metrics"] = metrics
                self._save(state)
                self._record("evaluated", {"version": version, "metrics": metrics})
            else:
                state["metrics"] = None

            shadow_started = float(self.clock())
            state["trained_fingerprint"] = fingerprint
            state["candidate_version"] = version
            state["shadow_started_at"] = shadow_started
            state["phase"] = "shadow"
            state["last_block"] = None
            self._clear_failure(state)
            self._save(state)
            return {
                "status": "staged",
                "version": version,
                "fingerprint": fingerprint,
                "metrics": metrics,
                "shadow_started_at": shadow_started,
            }
        except Exception as exc:
            return self._fail(
                state,
                now,
                exc,
                baseline=state.get("baseline_version"),
                rollback=stage_attempted,
                keep_candidate=False,
            )

    def _shadow_step(self, state: dict, now: float) -> dict:
        candidate = int(state["candidate_version"])
        if state.get("phase") != "shadow":
            state["phase"] = "shadow"
            self._save(state)
        started = state.get("shadow_started_at")
        if started is None:
            started = now
            state["shadow_started_at"] = started
            self._save(state)
        elapsed = now - float(started)
        shadow_seconds = float(self.policy["shadow_seconds"])
        if elapsed < shadow_seconds:
            return {
                "status": "shadow",
                "version": candidate,
                "remaining_seconds": max(0.0, shadow_seconds - elapsed),
            }

        if not bool(self.policy["auto_promote"]):
            return self._block(
                state,
                "awaiting_confirmation",
                f"version={candidate} shadow elapsed; auto_promote is false",
                now,
                extra={"version": candidate},
                status="awaiting_confirmation",
            )

        if not self.adapter.has_validation_files():
            return self._block(
                state,
                "no_validation",
                f"version={candidate} cannot publish without validation samples",
                now,
                extra={"version": candidate},
                status="no_validation",
            )

        val_pos, val_neg = self.adapter.validation_counts()
        min_test_pos = int(self.policy["min_test_pos"])
        min_test_neg = int(self.policy["min_test_neg"])
        if val_pos <= 0 or val_neg <= 0:
            return self._block(
                state,
                "no_validation",
                f"version={candidate} cannot publish without positive and negative validation",
                now,
                extra={"version": candidate, "positive": val_pos, "negative": val_neg},
                status="no_validation",
            )
        if val_pos < min_test_pos or val_neg < min_test_neg:
            return self._block(
                state,
                "insufficient_validation",
                f"version={candidate} validation positive={val_pos}/{min_test_pos} "
                f"negative={val_neg}/{min_test_neg}",
                now,
                extra={
                    "version": candidate,
                    "positive": val_pos,
                    "negative": val_neg,
                    "min_test_pos": min_test_pos,
                    "min_test_neg": min_test_neg,
                },
                status="insufficient_validation",
            )

        self._record("promoting", {
            "version": candidate,
            "validation_positive": val_pos,
            "validation_negative": val_neg,
            "min_test_pos": min_test_pos,
            "min_test_neg": min_test_neg,
        })
        try:
            self.adapter.promote(candidate, min_test_pos, min_test_neg)
        except Exception as exc:
            return self._fail(
                state,
                now,
                exc,
                baseline=state.get("baseline_version"),
                rollback=True,
                keep_candidate=True,
            )

        state["promoted_version"] = candidate
        state["candidate_version"] = None
        state["shadow_started_at"] = None
        state["baseline_version"] = None
        state["phase"] = "idle"
        state["last_block"] = None
        self._clear_failure(state)
        self._save(state)
        self._record("promoted", {
            "version": candidate,
            "validation_positive": val_pos,
            "validation_negative": val_neg,
        })
        return {
            "status": "promoted",
            "version": candidate,
            "validation_positive": val_pos,
            "validation_negative": val_neg,
            "min_test_pos": min_test_pos,
            "min_test_neg": min_test_neg,
        }


# ---------------------------------------------------------------------------
# CLI commands
# ---------------------------------------------------------------------------

def _normalize_label(value: str) -> str:
    label = _label_name(value)
    if label is None:
        raise UserError("label must be positive or negative")
    return label


def _normalize_split(value: str) -> str:
    split = str(value).strip().lower()
    if split not in SPLITS:
        raise UserError("split must be one of: train, test, enroll")
    return split


def _best_effort_ingest(store) -> None:
    try:
        store.ingest()
    except Exception as exc:
        print(f"warning: store.ingest failed: {exc}", file=sys.stderr)


def cmd_add(args, root: Path, models_root: Path) -> int:
    label = _normalize_label(args.label)
    split = _normalize_split(args.split)
    file_path = Path(args.file)
    if not file_path.is_file():
        raise UserError(f"file not found: {file_path}")
    lock_path = root / "worker.lock"
    with ProcessLock(lock_path):
        store = open_store(root)
        result = store.add(SKILL, label, split, str(file_path))
    payload = {
        "skill": SKILL,
        "label": label,
        "split": split,
        "file": str(file_path),
        "result": result,
    }
    print(json.dumps(payload, ensure_ascii=False, default=str))
    return 0


def cmd_forget(args, root: Path, models_root: Path) -> int:
    digest = str(args.digest).strip()
    if not digest:
        raise UserError("digest must not be empty")
    lock_path = root / "worker.lock"
    with ProcessLock(lock_path):
        store = open_store(root)
        result = store.forget(SKILL, digest)
    print(json.dumps({"skill": SKILL, "digest": digest, "result": result}, ensure_ascii=False, default=str))
    return 0


def cmd_status(args, root: Path, models_root: Path) -> int:
    policy = load_policy(root)
    store = open_store(root)
    adapter = WakeAdapter(root, models_root, store)
    state_store = StateStore(root)

    errors = {}
    try:
        counts = store.counts(SKILL)
    except Exception as exc:
        counts = None
        errors["counts"] = str(exc)
    try:
        fingerprint = store.fingerprint(SKILL)
    except Exception as exc:
        fingerprint = None
        errors["fingerprint"] = str(exc)
    try:
        history = store.history(SKILL)
    except Exception as exc:
        history = None
        errors["history"] = str(exc)

    payload = {
        "root": str(root),
        "models": str(models_root),
        "policy": policy,
        "counts": counts,
        "fingerprint": fingerprint,
        "history": history,
        "worker": state_store.get(SKILL),
        "model": adapter.model_summary(),
    }
    if errors:
        payload["errors"] = errors
    print(json.dumps(payload, ensure_ascii=False, indent=2, default=str))
    return 0


def _make_scheduler(root: Path, models_root: Path, policy: dict, store):
    adapter = WakeAdapter(root, models_root, store)
    state_store = StateStore(root)
    return Scheduler(store, state_store, adapter, policy)


def cmd_tick(args, root: Path, models_root: Path) -> int:
    policy = load_policy(root)
    lock_path = root / "worker.lock"
    with ProcessLock(lock_path):
        store = open_store(root)
        _best_effort_ingest(store)
        scheduler = _make_scheduler(root, models_root, policy, store)
        result = scheduler.tick()
    print(json.dumps(result, ensure_ascii=False, default=str))
    return 1 if result.get("status") == "failed" else 0


def cmd_watch(args, root: Path, models_root: Path) -> int:
    policy = load_policy(root)
    interval = float(args.interval)
    if not math.isfinite(interval) or interval <= 0:
        raise UserError("--interval must be a positive number")

    lock_path = root / "worker.lock"
    with ProcessLock(lock_path):
        store = open_store(root)
        scheduler = _make_scheduler(root, models_root, policy, store)
        idle_seconds = float(policy["idle_seconds"])
        observed_key = None
        idle_since = time.time()

        while True:
            try:
                _best_effort_ingest(store)
                try:
                    fingerprint = store.fingerprint(SKILL)
                    fingerprint = "" if fingerprint is None else str(fingerprint)
                except Exception as exc:
                    print(f"warning: store.fingerprint failed: {exc}", file=sys.stderr)
                    time.sleep(interval)
                    continue
                try:
                    counts_key = json.dumps(
                        store.counts(SKILL), sort_keys=True, default=str
                    )
                except Exception:
                    counts_key = ""
                activity_key = fingerprint + "|" + counts_key
                now = time.time()
                if observed_key is None or activity_key != observed_key:
                    observed_key = activity_key
                    idle_since = now

                if now - idle_since >= idle_seconds:
                    try:
                        result = scheduler.tick()
                    except Exception as exc:
                        result = {"status": "failed", "error": str(exc)}
                    print(json.dumps(result, ensure_ascii=False, default=str), flush=True)
                    idle_since = time.time()
            except KeyboardInterrupt:
                return 0
            except Exception as exc:
                print(f"warning: watch iteration failed: {exc}", file=sys.stderr)

            try:
                time.sleep(interval)
            except KeyboardInterrupt:
                return 0


def cmd_rollback(args, root: Path, models_root: Path) -> int:
    version = int(args.version)
    lock_path = root / "worker.lock"
    with ProcessLock(lock_path):
        store = open_store(root)
        adapter = WakeAdapter(root, models_root, store)
        adapter.rollback(version)

        official = _read_json_optional(models_root / "official.json")
        official_version = None
        if isinstance(official, dict):
            candidate_version = official.get("version")
            if (
                isinstance(candidate_version, int)
                and not isinstance(candidate_version, bool)
                and candidate_version > 0
            ):
                official_version = candidate_version

        state_store = StateStore(root)
        state = state_store.get(SKILL)
        state["phase"] = "idle"
        state["candidate_version"] = None
        state["shadow_started_at"] = None
        state["baseline_version"] = None
        state["metrics"] = None
        state["promoted_version"] = official_version
        state["last_block"] = None
        state["failed_at"] = None
        state["cooldown_until"] = None
        state["last_error"] = None
        state["updated_at"] = _now_iso()
        state_store.put(SKILL, state)

        try:
            store.record(SKILL, "rollback", _detail({"version": version}))
        except Exception as exc:
            print(f"warning: store.record failed: {exc}", file=sys.stderr)

    print(json.dumps({"status": "rolled_back", "version": version}, ensure_ascii=False))
    return 0


# ---------------------------------------------------------------------------
# Argument parsing
# ---------------------------------------------------------------------------

def _add_common(parser: argparse.ArgumentParser, suppress_default: bool = False) -> None:
    kwargs = {"default": argparse.SUPPRESS} if suppress_default else {"default": DEFAULT_ROOT}
    parser.add_argument(
        "--root",
        metavar="DIR",
        help="learning data root (default: data/learning)",
        **kwargs,
    )
    kwargs = {"default": argparse.SUPPRESS} if suppress_default else {"default": DEFAULT_MODELS}
    parser.add_argument(
        "--models",
        metavar="DIR",
        help="WakeNet model directory (default: models/kws/wakenet)",
        **kwargs,
    )


def _positive_int(text: str) -> int:
    try:
        value = int(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"expected a positive integer, got {text!r}") from exc
    if value < 1:
        raise argparse.ArgumentTypeError(f"expected a positive integer, got {text!r}")
    return value


def _positive_float(text: str) -> float:
    try:
        value = float(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"expected a positive number, got {text!r}") from exc
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError(f"expected a positive number, got {text!r}")
    return value


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Local learning worker for manually labelled WakeNet samples."
    )
    _add_common(parser)
    subparsers = parser.add_subparsers(dest="command", required=True)

    add = subparsers.add_parser("add", help="add a labelled sample through learning_store")
    _add_common(add, suppress_default=True)
    add.add_argument("--file", required=True, help="local audio file to add")
    add.add_argument("--label", required=True, help="positive or negative")
    add.add_argument("--split", required=True, help="train, test, or enroll")

    status = subparsers.add_parser("status", help="show store, worker, and model status")
    _add_common(status, suppress_default=True)

    forget = subparsers.add_parser("forget", help="forget a sample by digest")
    _add_common(forget, suppress_default=True)
    forget.add_argument("--digest", required=True, help="sample digest to forget")

    tick = subparsers.add_parser("tick", help="run one scheduler round")
    _add_common(tick, suppress_default=True)

    watch = subparsers.add_parser("watch", help="poll inbox and run idle-triggered ticks")
    _add_common(watch, suppress_default=True)
    watch.add_argument(
        "--interval", type=_positive_float, default=1.0,
        help="poll interval seconds (default: 1.0)",
    )

    rollback = subparsers.add_parser("rollback", help="rollback WakeNet to a version")
    _add_common(rollback, suppress_default=True)
    rollback.add_argument("--version", required=True, type=_positive_int)

    return parser


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    root = Path(args.root).expanduser().resolve()
    models_root = Path(args.models).expanduser().resolve()

    try:
        if args.command == "add":
            return cmd_add(args, root, models_root)
        if args.command == "status":
            return cmd_status(args, root, models_root)
        if args.command == "forget":
            return cmd_forget(args, root, models_root)
        if args.command == "tick":
            return cmd_tick(args, root, models_root)
        if args.command == "watch":
            return cmd_watch(args, root, models_root)
        if args.command == "rollback":
            return cmd_rollback(args, root, models_root)
        raise UserError(f"unknown command: {args.command}")
    except UserError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    except OSError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
