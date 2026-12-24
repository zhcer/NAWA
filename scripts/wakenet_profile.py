#!/usr/bin/env python3
"""WakeNet profile CLI: stage shadow versions, validate, promote, rollback.

Model snapshots and version metadata live under --root (default models/kws/wakenet):
  v<N>.onnx     immutable model snapshot
  v<N>.json     snapshot config, training/enrollment hashes, promotion info
  active.json   atomically published runtime config
  official.json internal pointer to the current production version
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import shutil
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

import numpy as np

# Make a sibling wakenet_train.py importable when run as a script or as -m.
_SCRIPT_DIR = str(Path(__file__).resolve().parent)
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)
_CWD = str(Path.cwd())
if _CWD not in sys.path:
    sys.path.insert(1, _CWD)

try:
    import onnxruntime as ort
except ImportError:  # status/help still work; inference commands report a clear error
    ort = None

try:
    import wakenet_train
except ImportError:  # lazy use so status/help work outside the training environment
    wakenet_train = None

DEFAULT_ROOT = "models/kws/wakenet"
WINDOW = 19200
HOP = 1600
FEATURE_SHAPE = (40, 119)
EMBEDDING_DIM = 64
CONSECUTIVE_FRAMES = 2
ENERGY_TAIL_SAMPLES = 6400
ENERGY_BLOCK_SAMPLES = 160
ENERGY_BLOCK_COUNT = 40
ENERGY_RMS_THRESHOLD = 0.005
SAFE_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*$")
VERSION_FILE_RE = re.compile(r"^v([1-9]\d*)\.json$")
VERSION_ANY_RE = re.compile(r"^v([1-9]\d*)\.(?:json|onnx)$")
AUDIO_EXTENSIONS = {
    ".wav", ".wave", ".flac", ".ogg", ".oga", ".opus",
    ".mp3", ".m4a", ".aac", ".pcm", ".raw",
}


class UserError(Exception):
    """Expected CLI/validation error."""


def _now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def _safe_filename(name: str, label: str = "filename") -> str:
    if not isinstance(name, str) or not name or name in (".", ".."):
        raise UserError(f"invalid {label}: {name!r}")
    if not SAFE_NAME_RE.fullmatch(name) or Path(name).name != name:
        raise UserError(f"invalid local safe {label}: {name!r}")
    return name


def _is_number(value) -> bool:
    return isinstance(value, (int, float)) and not isinstance(value, bool)


def _finite_float(value, label: str) -> float:
    if not _is_number(value):
        raise UserError(f"{label} must be a number")
    result = float(value)
    if not math.isfinite(result):
        raise UserError(f"{label} must be finite")
    return result


def _positive_version(value) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or value < 1:
        raise UserError(f"version must be a positive integer, got {value!r}")
    return value


def _require_train():
    if wakenet_train is None:
        raise UserError("cannot import wakenet_train (expected sibling scripts/wakenet_train.py or on PYTHONPATH)")
    return wakenet_train


def _read_json(path: Path, label: str):
    try:
        text = path.read_text(encoding="utf-8")
    except FileNotFoundError as exc:
        raise UserError(f"{label} not found: {path}") from exc
    except OSError as exc:
        raise UserError(f"cannot read {label} {path}: {exc}") from exc
    try:
        return json.loads(text)
    except (json.JSONDecodeError, ValueError) as exc:
        raise UserError(f"invalid JSON in {label} {path}: {exc}") from exc


def _atomic_write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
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


def _write_json(path: Path, data) -> None:
    try:
        text = json.dumps(data, ensure_ascii=False, allow_nan=False, indent=2) + "\n"
    except (TypeError, ValueError) as exc:
        raise UserError(f"cannot serialize JSON for {path}: {exc}") from exc
    _atomic_write_text(path, text)


def _atomic_copy(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{dst.name}.", suffix=".tmp", dir=str(dst.parent))
    os.close(fd)
    try:
        shutil.copyfile(src, tmp_name)
        with open(tmp_name, "r+b") as handle:
            os.fsync(handle.fileno())
        os.replace(tmp_name, dst)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def _sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    try:
        with open(path, "rb") as handle:
            for chunk in iter(lambda: handle.read(1 << 20), b""):
                digest.update(chunk)
    except OSError as exc:
        raise UserError(f"cannot hash {path}: {exc}") from exc
    return digest.hexdigest()


def _require_dir(path_value, label: str) -> Path:
    path = Path(path_value)
    if not path.is_dir():
        raise UserError(f"{label} directory not found: {path}")
    return path


def _collect_audio_files(directory: Path, label: str) -> list[Path]:
    directory = _require_dir(directory, label)
    try:
        files = [
            path for path in directory.rglob("*")
            if path.is_file() and path.suffix.lower() in AUDIO_EXTENSIONS
        ]
    except OSError as exc:
        raise UserError(f"cannot scan {label} directory {directory}: {exc}") from exc
    files.sort(key=lambda path: path.relative_to(directory).as_posix().casefold())
    if not files:
        raise UserError(f"no audio files found in {label} directory: {directory}")
    return files


def _validate_config(config) -> dict:
    if not isinstance(config, dict):
        raise UserError("config must be a JSON object")

    model = _safe_filename(config.get("model"), "model filename")
    if not model.lower().endswith(".onnx"):
        raise UserError(f"model must be a local .onnx filename: {model!r}")

    version = _positive_version(config.get("version"))
    threshold = _finite_float(config.get("threshold"), "threshold")
    if not 0.0 <= threshold <= 1.0:
        raise UserError("threshold must be within [0, 1]")

    enabled = config.get("enabled")
    if not isinstance(enabled, bool):
        raise UserError("enabled must be a boolean")

    similarity = _finite_float(config.get("similarity"), "similarity")
    if not -1.0 <= similarity <= 1.0:
        raise UserError("similarity must be within [-1, 1]")

    raw_profile = config.get("profile")
    profile = None
    if raw_profile is not None:
        if not isinstance(raw_profile, list) or len(raw_profile) != EMBEDDING_DIM:
            raise UserError(f"profile must contain exactly {EMBEDDING_DIM} numbers")
        values = []
        for value in raw_profile:
            number = _finite_float(value, "profile value")
            values.append(number)
        vector = np.asarray(values, dtype=np.float64)
        if float(np.linalg.norm(vector)) <= 1e-12:
            raise UserError("profile must be non-zero")
        profile = values

    normalized = {
        "model": model,
        "threshold": threshold,
        "enabled": enabled,
    }
    if profile is not None:
        normalized["profile"] = profile
    normalized["similarity"] = similarity
    normalized["version"] = version
    return normalized


def _build_config(version: int, threshold: float, enabled: bool, profile, similarity: float) -> dict:
    config = {
        "model": f"v{version}.onnx",
        "threshold": float(threshold),
        "enabled": bool(enabled),
    }
    if profile is not None:
        config["profile"] = [float(value) for value in np.asarray(profile, dtype=np.float64).reshape(-1)]
    config["similarity"] = float(similarity)
    config["version"] = int(version)
    return _validate_config(config)


def _load_active(root: Path, required: bool = False):
    path = root / "active.json"
    if not path.is_file():
        if required:
            raise UserError(f"active config not found: {path}")
        return None
    return _validate_config(_read_json(path, "active config"))


def _load_record(root: Path, version: int) -> dict:
    version = _positive_version(version)
    path = root / f"v{version}.json"
    if not path.is_file():
        raise UserError(f"version {version} not found: {path}")
    record = _read_json(path, f"version {version} snapshot")
    if not isinstance(record, dict):
        raise UserError(f"invalid version snapshot: {path}")
    record_version = _positive_version(record.get("version"))
    if record_version != version:
        raise UserError(f"version mismatch in {path}: expected {version}, got {record_version}")
    config = _validate_config(record.get("config"))
    if config["version"] != version or config["model"] != f"v{version}.onnx":
        raise UserError(f"snapshot {path} does not reference v{version}.onnx")
    for field in ("enroll_hashes", "training_hashes"):
        hashes = record.get(field, [])
        if not isinstance(hashes, list) or any(not isinstance(item, str) for item in hashes):
            raise UserError(f"invalid {field} in {path}")
        record[field] = list(hashes)
    record["config"] = config
    return record


def _verify_model_snapshot(root: Path, record: dict, label: str = "model snapshot") -> Path:
    config = record["config"]
    path = root / config["model"]
    if not path.is_file():
        raise UserError(f"{label} not found: {path}")
    expected = record.get("model_sha256")
    if not isinstance(expected, str) or not expected:
        raise UserError(f"{label} metadata is missing model_sha256 for version {config['version']}")
    actual = _sha256_file(path)
    if actual.lower() != expected.lower():
        raise UserError(
            f"{label} integrity check failed for version {config['version']}: "
            f"sha256 mismatch ({actual} != {expected})"
        )
    return path


def _version_numbers(root: Path) -> list[int]:
    if not root.is_dir():
        return []
    versions = []
    for path in root.iterdir():
        match = VERSION_FILE_RE.fullmatch(path.name)
        if match and path.is_file():
            versions.append(int(match.group(1)))
    return sorted(versions)


def _next_version(root: Path) -> int:
    numbers = set()
    if root.is_dir():
        for path in root.iterdir():
            match = VERSION_ANY_RE.fullmatch(path.name)
            if match and path.is_file():
                numbers.add(int(match.group(1)))
    active_path = root / "active.json"
    if active_path.is_file():
        try:
            data = json.loads(active_path.read_text(encoding="utf-8"))
            value = data.get("version") if isinstance(data, dict) else None
            if isinstance(value, int) and not isinstance(value, bool) and value > 0:
                numbers.add(value)
        except (OSError, ValueError, json.JSONDecodeError):
            pass
    return max(numbers, default=0) + 1


def _resolve_source_model(root: Path, name: str) -> Path:
    if not isinstance(name, str) or not name or "\x00" in name or name in (".", ".."):
        raise UserError(f"invalid model source path: {name!r}")
    if "://" in name:
        raise UserError(f"model must be a local .onnx path, not a URL: {name!r}")
    source = Path(name).expanduser()
    if not source.name.lower().endswith(".onnx"):
        raise UserError(f"model must be a local .onnx file: {name!r}")
    has_directory = source.is_absolute() or "/" in name or "\\" in name or source.parent != Path(".")
    if has_directory:
        candidates = [source]
    else:
        candidates = [root / source, Path.cwd() / source, root.parent / source]
    seen = set()
    for candidate in candidates:
        key = str(candidate)
        if key in seen:
            continue
        seen.add(key)
        if candidate.is_file():
            return candidate
    if has_directory:
        raise UserError(f"model source path not found: {name!r}")
    raise UserError(
        f"model {name!r} not found in --root, current directory, or --root parent"
    )


def _read_official_version(root: Path):
    path = root / "official.json"
    if path.is_file():
        data = _read_json(path, "official version pointer")
        if not isinstance(data, dict):
            raise UserError(f"invalid official pointer: {path}")
        return _positive_version(data.get("version"))
    best = None
    for version in _version_numbers(root):
        try:
            record = _load_record(root, version)
        except UserError:
            continue
        if record.get("promoted_at"):
            best = version
    return best


def _load_audio(path: Path, train_module) -> np.ndarray:
    try:
        audio = train_module.read(str(path))
    except UserError:
        raise
    except Exception as exc:
        raise UserError(f"wakenet_train.read failed for {path}: {exc}") from exc
    array = np.asarray(audio)
    if array.ndim != 1:
        raise UserError(f"wakenet_train.read({path}) must return a 1D array, got shape {array.shape}")
    if array.size == 0:
        raise UserError(f"empty audio returned for {path}")
    array = array.astype(np.float32, copy=False)
    if not np.isfinite(array).all():
        raise UserError(f"audio contains non-finite values: {path}")
    return array


def _windows(samples: np.ndarray):
    samples = np.asarray(samples, dtype=np.float32).reshape(-1)
    # Streaming equivalent: at the first hop the 19200-sample window is left-padded.
    padded = np.concatenate([
        np.zeros(WINDOW - HOP, dtype=np.float32),
        samples.astype(np.float32, copy=False),
    ])
    if padded.size < WINDOW:
        padded = np.pad(padded, (0, WINDOW - padded.size))
    for start in range(0, padded.size - WINDOW + 1, HOP):
        yield padded[start:start + WINDOW].copy()


def _has_energy(window: np.ndarray) -> bool:
    tail = np.asarray(window, dtype=np.float64).reshape(-1)[-ENERGY_TAIL_SAMPLES:]
    if tail.size != ENERGY_TAIL_SAMPLES:
        return False
    blocks = tail.reshape(ENERGY_BLOCK_COUNT, ENERGY_BLOCK_SAMPLES)
    rms = np.sqrt(np.mean(np.square(blocks, dtype=np.float64), axis=1, dtype=np.float64))
    return bool(np.any(rms >= ENERGY_RMS_THRESHOLD))


def _extract_features(window: np.ndarray, train_module) -> np.ndarray:
    try:
        result = train_module.features(window)
    except UserError:
        raise
    except Exception as exc:
        raise UserError(f"wakenet_train.features failed: {exc}") from exc
    features = np.asarray(result)
    if features.shape != FEATURE_SHAPE:
        raise UserError(f"wakenet_train.features must return shape {FEATURE_SHAPE}, got {features.shape}")
    features = features.astype(np.float32, copy=False)
    if not np.isfinite(features).all():
        raise UserError("wakenet_train.features returned non-finite values")
    return features


class _ModelSession:
    def __init__(self, model_path: Path):
        if ort is None:
            raise UserError("onnxruntime is required for model inference")
        if not model_path.is_file():
            raise UserError(f"model file not found: {model_path}")
        options = ort.SessionOptions()
        options.intra_op_num_threads = 1
        options.inter_op_num_threads = 1
        options.execution_mode = ort.ExecutionMode.ORT_SEQUENTIAL
        try:
            self.session = ort.InferenceSession(
                str(model_path),
                sess_options=options,
                providers=["CPUExecutionProvider"],
            )
        except Exception as exc:
            raise UserError(f"failed to load ONNX model {model_path}: {exc}") from exc

        inputs = self.session.get_inputs()
        if not inputs:
            raise UserError(f"ONNX model has no inputs: {model_path}")
        input_names = [item.name for item in inputs]
        self.input_name = "features" if "features" in input_names else input_names[0]

        outputs = self.session.get_outputs()
        if len(outputs) < 2:
            raise UserError(f"ONNX model must expose prob and embedding outputs: {model_path}")
        output_names = [item.name for item in outputs]
        if "prob" in output_names and "embedding" in output_names:
            self.prob_name = "prob"
            self.embedding_name = "embedding"
        else:
            self.prob_name = output_names[0]
            self.embedding_name = output_names[1]

    def run(self, features: np.ndarray):
        array = np.asarray(features, dtype=np.float32)
        if array.shape == FEATURE_SHAPE:
            tensor = array.reshape(1, 1, *FEATURE_SHAPE)
        elif array.shape == (1, 1, *FEATURE_SHAPE):
            tensor = array
        else:
            raise UserError(f"model input features must have shape [1,1,40,119], got {array.shape}")
        try:
            outputs = self.session.run(
                [self.prob_name, self.embedding_name],
                {self.input_name: tensor},
            )
        except Exception as exc:
            raise UserError(f"ONNX inference failed: {exc}") from exc

        prob_array = np.asarray(outputs[0], dtype=np.float32).reshape(-1)
        embedding = np.asarray(outputs[1], dtype=np.float32).reshape(-1)
        if prob_array.size != 1:
            raise UserError(f"ONNX prob output must have 1 value, got shape {np.asarray(outputs[0]).shape}")
        if embedding.size != EMBEDDING_DIM:
            raise UserError(
                f"ONNX embedding output must have {EMBEDDING_DIM} values, "
                f"got shape {np.asarray(outputs[1]).shape}"
            )
        if not math.isfinite(float(prob_array[0])) or not np.isfinite(embedding).all():
            raise UserError("ONNX model returned non-finite prob or embedding")
        return float(prob_array[0]), embedding


def _l2_normalize(vector) -> np.ndarray | None:
    values = np.asarray(vector, dtype=np.float64).reshape(-1)
    norm = float(np.linalg.norm(values))
    if not math.isfinite(norm) or norm <= 1e-12:
        return None
    return values / norm


def _cosine(embedding: np.ndarray, normalized_profile: np.ndarray) -> float:
    normalized = _l2_normalize(embedding)
    if normalized is None:
        return -1.0
    return float(np.dot(normalized, normalized_profile))


def _detect_sample(
    path: Path,
    session: _ModelSession,
    train_module,
    threshold: float,
    profile: np.ndarray | None,
    similarity: float | None,
) -> bool:
    audio = _load_audio(path, train_module)
    streak = 0
    for window in _windows(audio):
        if not _has_energy(window):
            streak = 0
            continue
        features = _extract_features(window, train_module)
        prob, embedding = session.run(features)
        ok = prob >= threshold
        if ok and profile is not None:
            ok = _cosine(embedding, profile) >= float(similarity)
        if ok:
            streak += 1
            if streak >= CONSECUTIVE_FRAMES:
                return True
        else:
            streak = 0
    return False


def _evaluate_files(
    positive_files: list[Path],
    negative_files: list[Path],
    session: _ModelSession,
    train_module,
    config: dict,
) -> dict:
    threshold = float(config["threshold"])
    similarity = config.get("similarity")
    profile = None
    if config.get("profile") is not None:
        profile = _l2_normalize(config["profile"])
        if profile is None:
            raise UserError("profile is zero and cannot be used for cosine similarity")
    true_positive = 0
    for path in positive_files:
        if _detect_sample(path, session, train_module, threshold, profile, similarity):
            true_positive += 1
    false_positive = 0
    for path in negative_files:
        if _detect_sample(path, session, train_module, threshold, profile, similarity):
            false_positive += 1
    positive_count = len(positive_files)
    negative_count = len(negative_files)
    return {
        "positive": positive_count,
        "negative": negative_count,
        "tp": true_positive,
        "fn": positive_count - true_positive,
        "recall": (true_positive / positive_count) if positive_count else 0.0,
        "false_positive": false_positive,
        "fp": false_positive,
        "fpr": (false_positive / negative_count) if negative_count else 0.0,
    }


def _format_metrics(metrics: dict) -> str:
    return (
        f"positive={metrics['positive']} negative={metrics['negative']} "
        f"tp={metrics['tp']} fn={metrics['fn']} recall={metrics['recall']:.4f} "
        f"false_positive={metrics['false_positive']} fp={metrics['fp']} fpr={metrics['fpr']:.4f}"
    )


def _prepare_validation(positive_dir, negative_dir, blocked_hashes: set[str]):
    positive_files = _collect_audio_files(Path(positive_dir), "positive validation")
    negative_files = _collect_audio_files(Path(negative_dir), "negative validation")

    def deduplicate(files: list[Path]):
        seen = set()
        unique = []
        duplicates = 0
        for path in files:
            digest = _sha256_file(path)
            if digest in seen:
                duplicates += 1
                continue
            seen.add(digest)
            unique.append((path, digest))
        return unique, duplicates

    unique_positive, positive_duplicates = deduplicate(positive_files)
    unique_negative, negative_duplicates = deduplicate(negative_files)
    positive_hashes = {digest for _, digest in unique_positive}
    negative_hashes = {digest for _, digest in unique_negative}
    conflict = positive_hashes & negative_hashes
    if conflict:
        raise UserError(
            f"validation positive and negative directories share {len(conflict)} identical audio file(s)"
        )

    kept_positive = [(path, digest) for path, digest in unique_positive if digest not in blocked_hashes]
    kept_negative = [(path, digest) for path, digest in unique_negative if digest not in blocked_hashes]
    stats = {
        "duplicate_positive": positive_duplicates,
        "duplicate_negative": negative_duplicates,
        "overlap_positive": len(unique_positive) - len(kept_positive),
        "overlap_negative": len(unique_negative) - len(kept_negative),
    }
    return [path for path, _ in kept_positive], [path for path, _ in kept_negative], stats


def _print_validation_exclusions(stats: dict) -> None:
    print(
        "excluded "
        f"duplicate_positive={stats['duplicate_positive']} "
        f"duplicate_negative={stats['duplicate_negative']} "
        f"overlap_positive={stats['overlap_positive']} "
        f"overlap_negative={stats['overlap_negative']}"
    )


def _collect_training_hashes(training_dir) -> list[str]:
    files = _collect_audio_files(Path(training_dir), "training")
    return sorted({_sha256_file(path) for path in files})


def _enroll_profile(enroll_dir, model_path: Path, threshold: float):
    files = _collect_audio_files(Path(enroll_dir), "enrollment positive")
    unique = []
    seen = set()
    for path in files:
        digest = _sha256_file(path)
        if digest in seen:
            continue
        seen.add(digest)
        unique.append((path, digest))

    train_module = _require_train()
    session = _ModelSession(model_path)
    sample_vectors = []
    for path, _ in unique:
        audio = _load_audio(path, train_module)
        best_score = None
        best_vector = None
        previous_prob = None
        previous_embedding = None
        for window in _windows(audio):
            if not _has_energy(window):
                previous_prob = None
                previous_embedding = None
                continue
            features = _extract_features(window, train_module)
            prob, embedding = session.run(features)
            if (
                previous_prob is not None
                and previous_embedding is not None
                and previous_prob >= threshold
                and prob >= threshold
            ):
                pair_score = previous_prob + prob
                averaged = (
                    np.asarray(previous_embedding, dtype=np.float64)
                    + np.asarray(embedding, dtype=np.float64)
                ) / 2.0
                vector = _l2_normalize(averaged)
                if vector is not None and (best_score is None or pair_score > best_score):
                    best_score = pair_score
                    best_vector = vector
            previous_prob = prob
            previous_embedding = embedding
        if best_vector is None:
            raise UserError(
                "enrollment audio lacks two consecutive energetic windows reaching "
                f"threshold {threshold:g}: {path}"
            )
        sample_vectors.append(best_vector)

    if not sample_vectors:
        raise UserError("no enrollment embeddings were extracted")
    mean = np.mean(np.stack(sample_vectors, axis=0), axis=0)
    profile = _l2_normalize(mean)
    if profile is None:
        raise UserError("enrollment embedding average is zero and cannot be normalized")
    return profile, sorted({digest for _, digest in unique})


def cmd_stage(args) -> int:
    threshold = _finite_float(args.threshold, "threshold")
    if not 0.0 < threshold <= 1.0:
        raise UserError("threshold must be within (0, 1]")
    similarity = _finite_float(args.similarity, "similarity")
    if not -1.0 <= similarity <= 1.0:
        raise UserError("similarity must be within [-1, 1]")

    root = Path(args.root)
    source_model = _resolve_source_model(root, args.model)

    training_hashes = []
    if args.training:
        training_hashes = _collect_training_hashes(args.training)

    profile = None
    enroll_hashes = []
    if args.enroll:
        profile, enroll_hashes = _enroll_profile(args.enroll, source_model, threshold)

    root.mkdir(parents=True, exist_ok=True)
    version = _next_version(root)
    model_name = f"v{version}.onnx"
    config = _build_config(version, threshold, False, profile, similarity)

    model_sha256 = _sha256_file(source_model)
    _atomic_copy(source_model, root / model_name)

    record = {
        "version": version,
        "config": config,
        "source_model": source_model.name,
        "model_sha256": model_sha256,
        "enroll_hashes": enroll_hashes,
        "training_hashes": training_hashes,
        "created_at": _now(),
        "promoted_at": None,
    }
    _write_json(root / f"v{version}.json", record)
    keep_active = bool(getattr(args, "keep_active", False))
    if not (keep_active and (root / "active.json").is_file()):
        _write_json(root / "active.json", config)
    print(
        f"staged version={version} model={model_name} enabled=false "
        f"profile={'yes' if profile is not None else 'no'}"
    )
    return 0


def _resolve_evaluation_target(root: Path, version):
    if version is not None:
        version = _positive_version(version)
        record = _load_record(root, version)
        _verify_model_snapshot(root, record)
        config = record["config"]
        blocked = set(record.get("enroll_hashes", [])) | set(record.get("training_hashes", []))
        return config, blocked
    config = _load_active(root, required=True)
    blocked = set()
    record_path = root / f"v{config['version']}.json"
    if record_path.is_file():
        record = _load_record(root, config["version"])
        if config["model"] != record["config"]["model"]:
            raise UserError("active config model does not match its version snapshot")
        _verify_model_snapshot(root, record)
        blocked = set(record.get("enroll_hashes", [])) | set(record.get("training_hashes", []))
    elif not (root / config["model"]).is_file():
        raise UserError(f"active model snapshot not found: {root / config['model']}")
    return config, blocked


def cmd_evaluate(args) -> int:
    root = Path(args.root)
    config, blocked = _resolve_evaluation_target(root, args.version)
    model_path = root / config["model"]
    if not model_path.is_file():
        raise UserError(f"active model snapshot not found: {model_path}")

    positive_files, negative_files, stats = _prepare_validation(args.positive, args.negative, blocked)
    _print_validation_exclusions(stats)

    train_module = _require_train()
    session = _ModelSession(model_path)
    metrics = _evaluate_files(positive_files, negative_files, session, train_module, config)
    print(_format_metrics(metrics))
    return 0


def cmd_promote(args) -> int:
    if not args.confirm:
        raise UserError("promotion requires explicit human confirmation (--confirm or --yes)")

    root = Path(args.root)
    if args.version is not None:
        version = _positive_version(args.version)
        record = _load_record(root, version)
        config = record["config"]
    else:
        active = _load_active(root, required=True)
        version = active["version"]
        record = _load_record(root, version)
        config = active

    if config["version"] != version:
        raise UserError("active config version does not match selected version")
    if config["model"] != record["config"]["model"]:
        raise UserError("active config model does not match selected version snapshot")
    if not record.get("training_hashes"):
        raise UserError("promotion requires training_hashes; stage with --training DIR before promoting")
    model_path = _verify_model_snapshot(root, record, "candidate model snapshot")

    blocked = set(record.get("enroll_hashes", [])) | set(record.get("training_hashes", []))
    positive_files, negative_files, stats = _prepare_validation(args.positive, args.negative, blocked)
    _print_validation_exclusions(stats)

    train_module = _require_train()
    candidate_session = _ModelSession(model_path)
    candidate_metrics = _evaluate_files(
        positive_files, negative_files, candidate_session, train_module, config
    )
    print("candidate " + _format_metrics(candidate_metrics))

    reasons = []
    if len(positive_files) < args.min_positive:
        reasons.append(
            f"positive validation samples {len(positive_files)} < required {args.min_positive}"
        )
    if len(negative_files) < args.min_negative:
        reasons.append(
            f"negative validation samples {len(negative_files)} < required {args.min_negative}"
        )
    if candidate_metrics["recall"] + 1e-12 < args.min_recall:
        reasons.append(
            f"recall {candidate_metrics['recall']:.4f} < required {args.min_recall:.4f}"
        )
    if candidate_metrics["fpr"] > args.max_fpr + 1e-12:
        reasons.append(
            f"fpr {candidate_metrics['fpr']:.4f} > allowed {args.max_fpr:.4f}"
        )

    baseline_metrics = None
    baseline_version = _read_official_version(root)
    if baseline_version is not None and baseline_version != version:
        baseline_record = _load_record(root, baseline_version)
        baseline_config = baseline_record["config"]
        baseline_path = _verify_model_snapshot(
            root, baseline_record, f"official version {baseline_version} model snapshot"
        )
        baseline_session = _ModelSession(baseline_path)
        baseline_metrics = _evaluate_files(
            positive_files, negative_files, baseline_session, train_module, baseline_config
        )
        print(f"baseline version={baseline_version} " + _format_metrics(baseline_metrics))
        if candidate_metrics["recall"] + 1e-9 < baseline_metrics["recall"]:
            reasons.append(
                f"recall regressed from official version {baseline_version}: "
                f"{candidate_metrics['recall']:.4f} < {baseline_metrics['recall']:.4f}"
            )
        if candidate_metrics["fpr"] > baseline_metrics["fpr"] + 1e-9:
            reasons.append(
                f"fpr regressed from official version {baseline_version}: "
                f"{candidate_metrics['fpr']:.4f} > {baseline_metrics['fpr']:.4f}"
            )

    if reasons:
        for reason in reasons:
            print(f"promotion blocked: {reason}", file=sys.stderr)
        return 1

    promoted_at = _now()
    published_config = _build_config(
        version,
        config["threshold"],
        True,
        config.get("profile"),
        config["similarity"],
    )
    record["config"] = published_config
    record["promoted_at"] = promoted_at
    record["metrics"] = {
        "candidate": candidate_metrics,
        "baseline_version": baseline_version,
        "baseline": baseline_metrics,
    }
    _write_json(root / f"v{version}.json", record)
    _write_json(root / "official.json", {"version": version})
    _write_json(root / "active.json", published_config)
    print(f"promoted version={version} enabled=true")
    return 0


def cmd_rollback(args) -> int:
    root = Path(args.root)
    version = _positive_version(args.version)
    record = _load_record(root, version)
    config = record["config"]
    _verify_model_snapshot(root, record, f"version {version} model snapshot")

    enabled = bool(record.get("promoted_at")) or bool(config.get("enabled"))
    restored = _build_config(
        version,
        config["threshold"],
        enabled,
        config.get("profile"),
        config["similarity"],
    )
    if enabled:
        _write_json(root / "official.json", {"version": version})
    _write_json(root / "active.json", restored)
    print(f"rolled back version={version} enabled={'true' if enabled else 'false'}")
    return 0


def cmd_status(args) -> int:
    root = Path(args.root)
    active = _load_active(root, required=False)
    official_version = _read_official_version(root)
    history = []
    for version in _version_numbers(root):
        try:
            record = _load_record(root, version)
        except UserError as exc:
            history.append({"version": version, "error": str(exc)})
            continue
        history.append({
            "version": version,
            "model": record["config"]["model"],
            "enabled": bool(record["config"].get("enabled")),
            "promoted": record.get("promoted_at") is not None,
            "created_at": record.get("created_at"),
            "promoted_at": record.get("promoted_at"),
            "source_model": record.get("source_model"),
        })
    payload = {
        "active": active,
        "official_version": official_version,
        "history": history,
    }
    print(json.dumps(payload, ensure_ascii=False, allow_nan=False, indent=2))
    return 0


def _positive_int(text: str) -> int:
    try:
        value = int(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"expected a positive integer, got {text!r}") from exc
    if value < 1:
        raise argparse.ArgumentTypeError(f"expected a positive integer, got {text!r}")
    return value


def _unit_float(text: str) -> float:
    try:
        value = float(text)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"expected a number in [0, 1], got {text!r}") from exc
    if not math.isfinite(value) or not 0.0 <= value <= 1.0:
        raise argparse.ArgumentTypeError(f"expected a number in [0, 1], got {text!r}")
    return value


def _add_root_argument(parser: argparse.ArgumentParser, suppress_default: bool = False) -> None:
    kwargs = {"default": argparse.SUPPRESS} if suppress_default else {"default": DEFAULT_ROOT}
    parser.add_argument(
        "--root",
        metavar="DIR",
        help="state directory (default: models/kws/wakenet)",
        **kwargs,
    )


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Manage WakeNet personalized profile versions. Stage publishes a shadow version "
            "(enabled=false); promote requires independent --positive/--negative validation "
            "and explicit confirmation; rollback restores an earlier snapshot."
        ),
        epilog=(
            "Incremental learning: train with cumulative manually labelled data, then run "
            "'stage' again to create a new immutable version."
        ),
    )
    _add_root_argument(parser)
    subparsers = parser.add_subparsers(dest="command", required=True)

    stage = subparsers.add_parser(
        "stage",
        help="snapshot a model and publish it as a disabled shadow version",
        description=(
            "Create v<N>.onnx/v<N>.json and atomically publish active.json with enabled=false. "
            "--model accepts a local .onnx filename or full local source path; only v<N>.onnx "
            "(a safe filename) is copied into --root. --enroll runs only energetic windows, keeps "
            "each positive's highest-probability adjacent pair that reaches threshold, averages and "
            "normalizes that pair, then averages all positives into a 64-d L2-normalized profile. "
            "Enrollment audio without such a pair is rejected. Hashes of --enroll and --training "
            "are recorded to exclude them from later validation. Threshold must be greater than 0."
        ),
    )
    _add_root_argument(stage, suppress_default=True)
    stage.add_argument("--model", required=True, help="local .onnx filename or full local source path to snapshot")
    stage.add_argument("--enroll", metavar="DIR", help="manually labelled positive examples to enroll")
    stage.add_argument("--training", metavar="DIR", help="training audio directory whose hashes are excluded from validation")
    stage.add_argument(
        "--keep-active",
        action="store_true",
        help="preserve an existing active.json instead of replacing it with the staged shadow config",
    )
    stage.add_argument("--threshold", type=float, default=0.98, help="probability threshold in (0, 1] (default: 0.98)")
    stage.add_argument("--similarity", type=float, default=0.8, help="cosine similarity threshold when a profile exists (default: 0.8)")

    evaluate = subparsers.add_parser(
        "evaluate",
        help="evaluate the active/selected version on an independent validation set",
        description=(
            "Simulate a 19200-sample window every 1600 samples with initial left zero-padding. "
            "Silent windows are skipped without inference and reset the consecutive-frame streak. "
            "A sample is positive when at least two consecutive energetic frames pass the probability "
            "threshold and, if a profile exists, the cosine similarity threshold. Validation "
            "audio is deduplicated by SHA-256 and excluded if it matches training or enrollment."
        ),
    )
    _add_root_argument(evaluate, suppress_default=True)
    evaluate.add_argument("--positive", required=True, metavar="DIR", help="independent positive validation directory")
    evaluate.add_argument("--negative", required=True, metavar="DIR", help="independent negative validation directory")
    evaluate.add_argument("--version", type=_positive_int, help="evaluate a snapshot version instead of active")

    promote = subparsers.add_parser(
        "promote",
        help="validate and promote the active/selected version to production",
        description=(
            "Requires explicit --confirm/--yes, stage-recorded training hashes, independent "
            "validation sets, sample-count and quality gates (defaults: 20 positive, 100 negative, "
            "recall 0.95, fpr 0.0), and no regression versus the current official version on the "
            "same validation samples. Explicit gate options remain available for local small-sample "
            "checks. Sets active.json enabled=true atomically only after all gates pass."
        ),
    )
    _add_root_argument(promote, suppress_default=True)
    promote.add_argument("--positive", required=True, metavar="DIR", help="independent positive validation directory")
    promote.add_argument("--negative", required=True, metavar="DIR", help="independent negative validation directory")
    promote.add_argument("--version", type=_positive_int, help="snapshot version to promote (default: active version)")
    promote.add_argument("--confirm", "--yes", "-y", dest="confirm", action="store_true", help="explicit human confirmation")
    promote.add_argument("--min-positive", "--min-pos", dest="min_positive", type=_positive_int, default=20, help="minimum independent positive samples (default: 20; lower explicitly for local small-sample checks)")
    promote.add_argument("--min-negative", "--min-neg", dest="min_negative", type=_positive_int, default=100, help="minimum independent negative samples (default: 100; lower explicitly for local small-sample checks)")
    promote.add_argument("--min-recall", type=_unit_float, default=0.95, help="minimum recall (default: 0.95)")
    promote.add_argument("--max-fpr", "--max-false-positive-rate", dest="max_fpr", type=_unit_float, default=0.0, help="maximum false positive rate (default: 0.0)")

    rollback = subparsers.add_parser(
        "rollback",
        help="atomically restore an earlier version snapshot to active.json",
        description="Restore v<N>.onnx config into active.json without deleting history.",
    )
    _add_root_argument(rollback, suppress_default=True)
    rollback.add_argument("--version", required=True, type=_positive_int, help="snapshot version to restore")

    status = subparsers.add_parser(
        "status",
        help="show active config, official version, and retained version history",
    )
    _add_root_argument(status, suppress_default=True)

    return parser


def main(argv=None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        if args.command == "stage":
            return cmd_stage(args)
        if args.command == "evaluate":
            return cmd_evaluate(args)
        if args.command == "promote":
            return cmd_promote(args)
        if args.command == "rollback":
            return cmd_rollback(args)
        if args.command == "status":
            return cmd_status(args)
        raise UserError(f"unknown command: {args.command}")
    except UserError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2
    except OSError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
