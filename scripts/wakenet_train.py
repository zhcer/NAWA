#!/usr/bin/env python3
"""Train a tiny WakeNet (DS-CNN or MLP), save resumable weights, export ONNX."""

import argparse
import hashlib
import random
import wave
from pathlib import Path

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

SAMPLE_RATE = 16000
NUM_SAMPLES = 19200
FRAME_LEN = 320
HOP_LEN = 160
N_FFT = 512
N_MELS = 40
N_FRAMES = 1 + (NUM_SAMPLES - FRAME_LEN) // HOP_LEN  # 119
EMBED_DIM = 64
SEED = 1337

assert N_FRAMES == 119


def _hz_to_mel(hz):
    return 2595.0 * np.log10(1.0 + np.asarray(hz, dtype=np.float64) / 700.0)


def _mel_to_hz(mel):
    return 700.0 * (10.0 ** (np.asarray(mel, dtype=np.float64) / 2595.0) - 1.0)


def _make_mel_filters():
    # HTK mel scale: 42 uniformly spaced points from 0 Hz to 8000 Hz.
    edges = _mel_to_hz(
        np.linspace(_hz_to_mel(0.0), _hz_to_mel(8000.0), N_MELS + 2)
    )
    freqs = np.fft.rfftfreq(N_FFT, d=1.0 / SAMPLE_RATE)
    filters = np.zeros((N_MELS, freqs.size), dtype=np.float64)
    for m in range(N_MELS):
        left, center, right = edges[m], edges[m + 1], edges[m + 2]
        rising = (freqs - left) / (center - left)
        falling = (right - freqs) / (right - center)
        # Continuous triangles at actual FFT bin frequencies, without norm.
        filters[m] = np.maximum(0.0, np.minimum(rising, falling))
    return filters


_WINDOW = np.hanning(FRAME_LEN).astype(np.float64)
_MEL_FILTERS = _make_mel_filters()


def _read_pcm(path):
    """Read and validate a 16 kHz mono 16-bit PCM WAV as int16 samples."""
    with wave.open(str(path), "rb") as wf:
        channels = wf.getnchannels()
        width = wf.getsampwidth()
        rate = wf.getframerate()
        compression = wf.getcomptype()
        if channels != 1 or width != 2 or rate != SAMPLE_RATE or compression != "NONE":
            raise ValueError(
                "expected 16 kHz mono 16-bit PCM wav, got "
                f"{rate} Hz, {channels} ch, {width * 8}-bit, {compression}"
            )
        raw = wf.readframes(wf.getnframes())

    if len(raw) % 2:
        raise ValueError("truncated 16-bit PCM data")
    return np.frombuffer(raw, dtype="<i2").astype(np.int16, copy=True)


def _pcm_to_float(pcm):
    samples = np.asarray(pcm, dtype=np.int16).astype(np.float32)
    samples = samples / np.float32(32768.0)
    return np.ascontiguousarray(samples, dtype=np.float32)


def _pcm_hash(pcm):
    data = np.ascontiguousarray(pcm, dtype="<i2").tobytes()
    return hashlib.sha256(data).hexdigest()


def read(path):
    """Read a 16 kHz mono 16-bit PCM WAV and return 1-D float32 in [-1, 1]."""
    return _pcm_to_float(_read_pcm(path))


def features(x):
    """Return normalized log-mel features with shape float32[40, 119]."""
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    if x.size < NUM_SAMPLES:
        x = np.pad(x, (0, NUM_SAMPLES - x.size))
    elif x.size > NUM_SAMPLES:
        x = x[:NUM_SAMPLES]
    x = x.astype(np.float64, copy=False)

    frames = np.stack(
        [
            x[start : start + FRAME_LEN]
            for start in range(0, NUM_SAMPLES - FRAME_LEN + 1, HOP_LEN)
        ],
        axis=0,
    )
    if frames.shape != (N_FRAMES, FRAME_LEN):
        raise RuntimeError(f"unexpected frame shape {frames.shape}")

    spectrum = np.fft.rfft(frames * _WINDOW, n=N_FFT, axis=1)
    power = spectrum.real * spectrum.real + spectrum.imag * spectrum.imag
    mel_energy = power @ _MEL_FILTERS.T
    log_mel = np.log(mel_energy + 1e-6)
    log_mel = (log_mel - log_mel.mean()) / max(float(log_mel.std()), 1e-5)
    return np.ascontiguousarray(log_mel.T, dtype=np.float32)


def _resample(x, new_len):
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    new_len = int(new_len)
    if new_len <= 0:
        return np.zeros(0, dtype=np.float32)
    if x.size == 0:
        return np.zeros(new_len, dtype=np.float32)
    if new_len == x.size:
        return x.copy()
    if x.size == 1:
        return np.full(new_len, x[0], dtype=np.float32)
    old_pos = np.arange(x.size, dtype=np.float64)
    new_pos = np.linspace(0.0, x.size - 1.0, new_len, dtype=np.float64)
    return np.interp(new_pos, old_pos, x).astype(np.float32)


def _speed(x, factor):
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    if x.size == 0:
        return x.copy()
    factor = max(float(factor), 0.25)
    new_len = max(1, int(round(x.size / factor)))
    return _resample(x, new_len)


def _add_noise(x, rng):
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    if x.size == 0:
        return x.copy()
    rms = float(np.sqrt(np.mean(np.square(x, dtype=np.float64))))
    rms = max(rms, 1e-2)
    snr_db = float(rng.uniform(10.0, 25.0))
    sigma = rms * 10.0 ** (-snr_db / 20.0)
    noise = rng.normal(0.0, sigma, size=x.size)
    return np.clip(x + noise, -1.0, 1.0).astype(np.float32)


def _apply_gain(x, rng):
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    gain = float(rng.uniform(0.5, 1.5))
    return np.clip(x * gain, -1.0, 1.0).astype(np.float32)


def _place_positive(x, rng=None, offset="left"):
    """Fit a positive clip into 19200 samples without trimming the word."""
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    if x.size == 0:
        return np.zeros(NUM_SAMPLES, dtype=np.float32)
    if x.size > NUM_SAMPLES:
        # Compress the whole clip instead of cropping a possibly long word.
        x = _resample(x, NUM_SAMPLES)
    n = x.size
    if n == NUM_SAMPLES:
        return x.copy()
    if offset == "right":
        start = NUM_SAMPLES - n
    elif offset == "random":
        start = int(rng.integers(0, NUM_SAMPLES - n + 1)) if rng is not None else 0
    elif offset in ("left", None):
        start = 0
    else:
        start = int(np.clip(int(offset), 0, NUM_SAMPLES - n))
    out = np.zeros(NUM_SAMPLES, dtype=np.float32)
    out[start : start + n] = x
    return out


def _place_negative(x, rng, offset="random"):
    """Long negatives are randomly cropped; short ones are zero-padded."""
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    if x.size > NUM_SAMPLES:
        start = int(rng.integers(0, x.size - NUM_SAMPLES + 1))
        return np.ascontiguousarray(x[start : start + NUM_SAMPLES], dtype=np.float32)
    if x.size == 0:
        return np.zeros(NUM_SAMPLES, dtype=np.float32)
    n = x.size
    if n == NUM_SAMPLES:
        return x.copy()
    if offset == "right":
        start = NUM_SAMPLES - n
    elif offset == "random":
        start = int(rng.integers(0, NUM_SAMPLES - n + 1))
    elif offset in ("left", None):
        start = 0
    else:
        start = int(np.clip(int(offset), 0, NUM_SAMPLES - n))
    out = np.zeros(NUM_SAMPLES, dtype=np.float32)
    out[start : start + n] = x
    return out


def _positive_views(x, rng):
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    views = [
        _place_positive(x, offset="left"),
        _place_positive(x, offset="right"),
        _place_positive(x, rng=rng, offset="random"),
        _place_positive(x, rng=rng, offset="random"),
        _place_positive(_speed(x, rng.uniform(0.9, 1.1)), rng=rng, offset="random"),
        _add_noise(_place_positive(x, rng=rng, offset="random"), rng),
        _apply_gain(_place_positive(x, rng=rng, offset="right"), rng),
    ]
    combined = _place_positive(_speed(x, rng.uniform(0.9, 1.1)), rng=rng, offset="random")
    combined = _apply_gain(_add_noise(combined, rng), rng)
    views.append(combined)
    return views


def _negative_views(x, rng):
    x = np.asarray(x, dtype=np.float32).reshape(-1)
    views = [
        _place_negative(x, rng, offset="left"),
        _place_negative(x, rng, offset="right"),
        _place_negative(x, rng, offset="random"),
        _add_noise(_place_negative(x, rng, offset="random"), rng),
        _apply_gain(_place_negative(x, rng, offset="random"), rng),
    ]
    sped = _place_negative(_speed(x, rng.uniform(0.9, 1.1)), rng, offset="random")
    views.append(_apply_gain(_add_noise(sped, rng), rng))
    return views


class _DSBlock(nn.Module):
    def __init__(self, in_ch, out_ch, stride=1):
        super().__init__()
        self.depthwise = nn.Conv2d(
            in_ch, in_ch, 3, stride=stride, padding=1, groups=in_ch, bias=False
        )
        self.norm1 = nn.GroupNorm(8, in_ch)
        self.pointwise = nn.Conv2d(in_ch, out_ch, 1, bias=False)
        self.norm2 = nn.GroupNorm(8, out_ch)
        self.act = nn.ReLU()

    def forward(self, x):
        x = self.act(self.norm1(self.depthwise(x)))
        x = self.act(self.norm2(self.pointwise(x)))
        return x


class WakeCNN(nn.Module):
    """Small depthwise-separable CNN."""

    def __init__(self):
        super().__init__()
        self.stem = nn.Sequential(
            nn.Conv2d(1, 16, 3, padding=1, bias=False),
            nn.GroupNorm(8, 16),
            nn.ReLU(),
        )
        self.blocks = nn.Sequential(
            _DSBlock(16, 32, stride=2),
            _DSBlock(32, 48, stride=2),
            _DSBlock(48, 64, stride=2),
            _DSBlock(64, 64, stride=2),
        )
        self.pool = nn.AdaptiveAvgPool2d(1)
        self.embed = nn.Linear(64, EMBED_DIM)
        self.head = nn.Linear(EMBED_DIM, 1)

    def _head(self, x):
        x = self.pool(self.blocks(self.stem(x))).flatten(1)
        raw = self.embed(x)
        return self.head(raw), raw

    def logits(self, x):
        return self._head(x)[0]

    def forward(self, x):
        logits, raw = self._head(x)
        prob = torch.sigmoid(logits)
        embedding = F.normalize(raw, p=2, dim=1, eps=1e-12)
        return prob, embedding


class WakeMLP(nn.Module):
    """Small fully-connected baseline."""

    def __init__(self):
        super().__init__()
        self.net = nn.Sequential(
            nn.Flatten(),
            nn.Linear(N_MELS * N_FRAMES, 128),
            nn.ReLU(),
            nn.Linear(128, EMBED_DIM),
        )
        self.head = nn.Linear(EMBED_DIM, 1)

    def _head(self, x):
        raw = self.net(x)
        return self.head(raw), raw

    def logits(self, x):
        return self._head(x)[0]

    def forward(self, x):
        logits, raw = self._head(x)
        prob = torch.sigmoid(logits)
        embedding = F.normalize(raw, p=2, dim=1, eps=1e-12)
        return prob, embedding


def _find_wavs(directory):
    root = Path(directory)
    if not root.is_dir():
        raise FileNotFoundError(f"not a directory: {root}")
    return sorted(
        p for p in root.rglob("*") if p.is_file() and p.suffix.lower() == ".wav"
    )


def _label_name(label):
    return "positive" if label == 1 else "negative"


def _read_split(directory, label):
    paths = _find_wavs(directory)
    records = []
    skipped = 0
    for path in paths:
        try:
            pcm = _read_pcm(path)
        except (OSError, ValueError, wave.Error, EOFError) as exc:
            print(f"skip {path}: {exc}")
            skipped += 1
            continue
        records.append(
            {
                "hash": _pcm_hash(pcm),
                "pcm": pcm,
                "label": label,
                "source": str(path),
            }
        )
    return records, len(paths), skipped


def _merge_records(records):
    merged = []
    seen = {}
    duplicates = 0
    for record in records:
        digest = record["hash"]
        label = int(record["label"])
        if digest in seen:
            previous = seen[digest]
            if int(previous["label"]) != label:
                raise ValueError(
                    "conflicting labels for identical PCM "
                    f"(sha256={digest}): {previous['source']} is "
                    f"{_label_name(previous['label'])}, {record['source']} is "
                    f"{_label_name(label)}"
                )
            duplicates += 1
            continue
        seen[digest] = record
        merged.append(record)
    return merged, duplicates


def _load_resume(path, model, arch):
    path = Path(path)
    ckpt = torch.load(str(path), map_location="cpu", weights_only=True)
    if not isinstance(ckpt, dict):
        raise ValueError("resume checkpoint must be a dictionary")

    saved_arch = ckpt.get("arch")
    if saved_arch != arch:
        raise ValueError(
            f"resume checkpoint architecture {saved_arch!r} does not match "
            f"requested architecture {arch!r}"
        )
    saved_shape = ckpt.get("input_shape")
    expected_shape = [1, 1, N_MELS, N_FRAMES]
    if not isinstance(saved_shape, (list, tuple)) or list(saved_shape) != expected_shape:
        raise ValueError(
            f"resume checkpoint input shape {saved_shape!r} does not match "
            f"{expected_shape}"
        )
    if ckpt.get("embed_dim") != EMBED_DIM:
        raise ValueError(
            f"resume checkpoint embedding dimension {ckpt.get('embed_dim')!r} "
            f"does not match {EMBED_DIM}"
        )

    state = ckpt.get("state_dict")
    if not isinstance(state, dict):
        raise ValueError("resume checkpoint is missing state_dict")
    expected = model.state_dict()
    missing = sorted(key for key in expected if key not in state)
    unexpected = sorted(str(key) for key in state if key not in expected)
    if missing or unexpected:
        raise ValueError(
            f"resume checkpoint keys mismatch: missing={missing}, unexpected={unexpected}"
        )
    for key, target in expected.items():
        value = state[key]
        if not torch.is_tensor(value):
            raise ValueError(f"resume checkpoint value for {key!r} is not a tensor")
        if tuple(value.shape) != tuple(target.shape):
            raise ValueError(
                f"resume checkpoint shape mismatch for {key!r}: "
                f"{tuple(value.shape)} != {tuple(target.shape)}"
            )
        if value.dtype != target.dtype:
            raise ValueError(
                f"resume checkpoint dtype mismatch for {key!r}: "
                f"{value.dtype} != {target.dtype}"
            )

    try:
        model.load_state_dict(state, strict=True)
    except RuntimeError as exc:
        raise ValueError(f"failed to load resume weights: {exc}") from exc


def _save_checkpoint(path, model, arch, records):
    payload = {
        "arch": arch,
        "input_shape": [1, 1, N_MELS, N_FRAMES],
        "embed_dim": EMBED_DIM,
        "state_dict": {
            key: value.detach().cpu() for key, value in model.state_dict().items()
        },
        "sample_hashes": [str(record["hash"]) for record in records],
    }
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    torch.save(payload, str(path))


def _prepare_data(records, rng):
    pos_count = sum(1 for record in records if record["label"] == 1)
    neg_count = len(records) - pos_count
    if pos_count == 0 or neg_count == 0:
        raise RuntimeError(
            "training requires both classes; got "
            f"{pos_count} positive and {neg_count} negative unique PCM samples"
        )

    feats = []
    labels = []
    for record in records:
        waveform = _pcm_to_float(record["pcm"])
        if record["label"] == 1:
            views = _positive_views(waveform, rng)
        else:
            views = _negative_views(waveform, rng)
        for view in views:
            feats.append(features(view))
            labels.append(float(record["label"]))

    X = np.stack(feats, axis=0)[:, None, :, :].astype(np.float32, copy=False)
    y = np.asarray(labels, dtype=np.float32).reshape(-1, 1)
    print(
        f"precomputed {len(feats)} views from {pos_count} pos / "
        f"{neg_count} neg unique PCM samples"
    )
    return torch.from_numpy(np.ascontiguousarray(X)), torch.from_numpy(y)


def _export_onnx(model, out_path):
    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    dummy = torch.zeros(1, 1, N_MELS, N_FRAMES, dtype=torch.float32)
    kwargs = dict(
        export_params=True,
        opset_version=17,
        do_constant_folding=True,
        input_names=["features"],
        output_names=["prob", "embedding"],
        training=torch.onnx.TrainingMode.EVAL,
    )
    try:
        torch.onnx.export(model, dummy, str(out_path), dynamo=False, **kwargs)
    except TypeError as exc:
        if "dynamo" not in str(exc):
            raise
        # Old torch versions have no dynamo switch and use the legacy exporter.
        torch.onnx.export(model, dummy, str(out_path), **kwargs)
    return out_path


def _verify_onnx(path, model, sample):
    try:
        import onnxruntime as ort
    except ImportError:
        print("onnxruntime not installed; skipped ONNX verification")
        return

    model.eval()
    with torch.no_grad():
        ref_prob, ref_embedding = model(sample)
        ref_prob = ref_prob.numpy()
        ref_embedding = ref_embedding.numpy()

    session = ort.InferenceSession(str(path), providers=["CPUExecutionProvider"])
    input_meta = session.get_inputs()[0]
    if input_meta.name != "features" or list(input_meta.shape) != [1, 1, N_MELS, N_FRAMES]:
        raise RuntimeError(
            f"unexpected ONNX input: {input_meta.name} {input_meta.shape}"
        )
    output_names = [item.name for item in session.get_outputs()]
    if set(output_names) != {"prob", "embedding"}:
        raise RuntimeError(f"unexpected ONNX outputs: {output_names}")

    feed = sample.numpy().astype(np.float32, copy=False)
    outputs = dict(zip(output_names, session.run(None, {"features": feed})))
    prob = outputs["prob"]
    embedding = outputs["embedding"]
    if prob.shape != (1, 1) or embedding.shape != (1, EMBED_DIM):
        raise RuntimeError(
            f"unexpected ONNX output shapes: prob={prob.shape}, embedding={embedding.shape}"
        )
    prob_diff = float(np.max(np.abs(prob - ref_prob)))
    emb_diff = float(np.max(np.abs(embedding - ref_embedding)))
    if not np.allclose(prob, ref_prob, rtol=1e-4, atol=1e-5):
        raise RuntimeError(f"ONNX prob mismatch, max abs diff {prob_diff}")
    if not np.allclose(embedding, ref_embedding, rtol=1e-4, atol=1e-5):
        raise RuntimeError(f"ONNX embedding mismatch, max abs diff {emb_diff}")
    if not np.allclose(np.linalg.norm(embedding, axis=1), 1.0, atol=1e-4):
        raise RuntimeError("ONNX embedding is not L2-normalized")
    print(
        f"ONNX verified with onnxruntime "
        f"(max diff prob={prob_diff:.2e}, embedding={emb_diff:.2e})"
    )


def train(positive, negative, out, arch="cnn", epochs=20, resume=None):
    if arch not in ("cnn", "mlp"):
        raise ValueError("arch must be 'cnn' or 'mlp'")
    if epochs < 0:
        raise ValueError("epochs must be >= 0")
    out_path = Path(out)
    ckpt_path = out_path.with_suffix(".pt")
    if out_path.suffix.lower() == ".pt" or ckpt_path == out_path:
        raise ValueError("--out must not use the .pt suffix")

    random.seed(SEED)
    np.random.seed(SEED)
    torch.manual_seed(SEED)
    torch.set_num_threads(1)
    try:
        torch.set_num_interop_threads(1)
    except RuntimeError:
        pass

    rng = np.random.default_rng(SEED)
    model = WakeCNN() if arch == "cnn" else WakeMLP()
    if resume is not None:
        _load_resume(resume, model, arch)
        print(f"resumed weights from {Path(resume)}")

    pos_records, pos_total, pos_skipped = _read_split(positive, 1)
    neg_records, neg_total, neg_skipped = _read_split(negative, 0)
    records, duplicates = _merge_records(pos_records + neg_records)
    n_pos = sum(1 for record in records if record["label"] == 1)
    n_neg = len(records) - n_pos
    if n_pos == 0 or n_neg == 0:
        raise RuntimeError(
            "training requires both classes; got "
            f"{n_pos} positive and {n_neg} negative unique PCM samples"
        )
    print(
        f"loaded {pos_total} positive ({pos_skipped} skipped), "
        f"{neg_total} negative ({neg_skipped} skipped); "
        f"deduplicated {duplicates}; "
        f"training on {n_pos} pos / {n_neg} neg unique samples"
    )

    X, y = _prepare_data(records, rng)
    optimizer = torch.optim.Adam(model.parameters(), lr=1e-3)
    batch_size = max(1, min(16, X.shape[0]))
    generator = torch.Generator().manual_seed(SEED)
    n = X.shape[0]

    for epoch in range(1, epochs + 1):
        model.train()
        order = torch.randperm(n, generator=generator)
        total_loss = 0.0
        correct = 0
        for start in range(0, n, batch_size):
            idx = order[start : start + batch_size]
            xb, yb = X[idx], y[idx]
            optimizer.zero_grad(set_to_none=True)
            logits = model.logits(xb)
            loss = F.binary_cross_entropy_with_logits(logits, yb)
            loss.backward()
            optimizer.step()
            total_loss += float(loss.item()) * idx.numel()
            pred = (torch.sigmoid(logits.detach()) >= 0.5).float()
            correct += int((pred == yb).sum().item())
        print(
            f"epoch {epoch:02d}/{epochs} "
            f"loss={total_loss / n:.4f} acc={correct / n:.3f}"
        )

    model.eval()
    _save_checkpoint(ckpt_path, model, arch, records)
    out_path = _export_onnx(model, out_path)
    _verify_onnx(out_path, model, X[:1])
    print(f"saved {out_path}")
    print(f"saved {ckpt_path}")


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Train a tiny WakeNet and export a fixed-shape ONNX model."
    )
    subparsers = parser.add_subparsers(dest="command", required=True)
    train_parser = subparsers.add_parser("train", help="train and export ONNX")
    train_parser.add_argument("--positive", required=True, type=Path)
    train_parser.add_argument("--negative", required=True, type=Path)
    train_parser.add_argument("--out", required=True, type=Path)
    train_parser.add_argument("--arch", choices=("cnn", "mlp"), default="cnn")
    train_parser.add_argument("--epochs", type=int, default=20)
    train_parser.add_argument(
        "--resume",
        type=Path,
        default=None,
        help=(
            "previous .pt weights to restore; pass cumulative sample directories "
            "that still contain the old samples"
        ),
    )
    args = parser.parse_args(argv)

    if args.command == "train":
        if args.epochs < 0:
            parser.error("--epochs must be >= 0")
        train(
            args.positive,
            args.negative,
            args.out,
            args.arch,
            args.epochs,
            resume=args.resume,
        )


if __name__ == "__main__":
    main()
