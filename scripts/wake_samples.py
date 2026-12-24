#!/usr/bin/env python3
"""本地唤醒词样本库 CLI（16 kHz 单声道 PCM16 WAV）。

目录布局：
  <root>/pending/<id>.wav
  <root>/<split>/<class>/<id>.wav

id 为 WAV 文件字节的 SHA-256；新样本一律先进入 pending，只有人工执行
label 才会移动或更正分类。工具不联网、不上传、不后台监听，record 仅在
显式调用时导入 sounddevice。
"""

from __future__ import annotations

import argparse
import hashlib
import io
import math
import re
import shutil
import sys
import wave
from dataclasses import dataclass
from pathlib import Path

DEFAULT_ROOT = "data/wake_samples"
SAMPLE_RATE = 16000
CHANNELS = 1
SAMPWIDTH = 2
SPLITS = ("train", "test", "enroll")
CLASSES = ("positive", "negative")
ID_PATTERN = re.compile(r"[0-9a-f]{64}")


class CliError(Exception):
    """可预期的命令行错误。"""


class DuplicateSample(CliError):
    """同内容样本已存在。"""


@dataclass(frozen=True)
class Location:
    sample_id: str
    status: str
    split: str | None
    label_class: str | None
    path: Path


def _pending_path(root: Path, sample_id: str) -> Path:
    return root / "pending" / f"{sample_id}.wav"


def _target_path(root: Path, split: str, label_class: str, sample_id: str) -> Path:
    return root / split / label_class / f"{sample_id}.wav"


def _display(root: Path, path: Path) -> str:
    try:
        return path.relative_to(root).as_posix()
    except ValueError:
        return path.as_posix()


def _normalize_id(raw: str) -> str:
    sample_id = raw.strip().lower()
    if not ID_PATTERN.fullmatch(sample_id):
        raise CliError("invalid id: expected a 64-character hex sha256")
    return sample_id


def find_locations(root: Path, sample_id: str) -> list[Location]:
    locations: list[Location] = []
    pending = _pending_path(root, sample_id)
    if pending.exists():
        locations.append(Location(sample_id, "pending", None, None, pending))
    for split in SPLITS:
        for label_class in CLASSES:
            path = _target_path(root, split, label_class, sample_id)
            if path.exists():
                locations.append(Location(sample_id, "labeled", split, label_class, path))
    return locations


def encode_wav(pcm: bytes) -> bytes:
    buffer = io.BytesIO()
    with wave.open(buffer, "wb") as wav:
        wav.setnchannels(CHANNELS)
        wav.setsampwidth(SAMPWIDTH)
        wav.setframerate(SAMPLE_RATE)
        wav.writeframes(pcm)
    return buffer.getvalue()


def validate_wav_bytes(data: bytes) -> None:
    try:
        with wave.open(io.BytesIO(data), "rb") as wav:
            channels = wav.getnchannels()
            width = wav.getsampwidth()
            rate = wav.getframerate()
            frames = wav.getnframes()
            comp = wav.getcomptype()
            problem = None
            if comp != "NONE":
                problem = f"compression {comp!r} is not supported"
            elif channels != CHANNELS:
                problem = f"expected mono, got {channels} channel(s)"
            elif width != SAMPWIDTH:
                problem = f"expected PCM16, got {width * 8}-bit"
            elif rate != SAMPLE_RATE:
                problem = f"expected {SAMPLE_RATE} Hz, got {rate} Hz"
            elif frames <= 0:
                problem = "audio is empty"
            if problem:
                raise CliError(f"invalid WAV ({problem}); need 16 kHz mono PCM16")
            pcm = wav.readframes(frames)
            expected = frames * channels * width
            if len(pcm) != expected:
                raise CliError(
                    f"invalid WAV (truncated audio: {len(pcm)} of {expected} bytes); "
                    "need 16 kHz mono PCM16"
                )
    except CliError:
        raise
    except Exception as exc:
        raise CliError(f"invalid WAV ({exc}); need 16 kHz mono PCM16") from exc


def store_pending(root: Path, sample_id: str, data: bytes) -> Path:
    existing = find_locations(root, sample_id)
    if existing:
        raise DuplicateSample(
            f"duplicate: sample {sample_id} already exists at "
            f"{_display(root, existing[0].path)}"
        )
    dest = _pending_path(root, sample_id)
    try:
        dest.parent.mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        raise CliError(f"failed to create pending directory: {exc}") from exc
    try:
        handle = dest.open("xb")
    except FileExistsError as exc:
        raise DuplicateSample(
            f"duplicate: sample {sample_id} already exists at {_display(root, dest)}"
        ) from exc
    except OSError as exc:
        raise CliError(f"failed to create pending sample: {exc}") from exc
    try:
        with handle:
            handle.write(data)
    except BaseException:
        try:
            dest.unlink()
        except OSError:
            pass
        raise
    return dest


def move_no_overwrite(src: Path, dst: Path) -> None:
    if dst.exists():
        raise CliError(f"conflict: target already exists: {dst}")
    created = False
    try:
        dst.parent.mkdir(parents=True, exist_ok=True)
        with src.open("rb") as reader, dst.open("xb") as writer:
            created = True
            shutil.copyfileobj(reader, writer)
    except FileExistsError as exc:
        raise CliError(f"conflict: target already exists: {dst}") from exc
    except OSError as exc:
        if created:
            try:
                dst.unlink()
            except OSError:
                pass
        raise CliError(f"failed to move sample to {dst}: {exc}") from exc
    except BaseException:
        if created:
            try:
                dst.unlink()
            except OSError:
                pass
        raise
    try:
        src.unlink()
    except OSError as exc:
        try:
            dst.unlink()
        except OSError:
            pass
        raise CliError(f"failed to remove old sample after copying: {exc}") from exc


def cmd_import(root: Path, file_path: str) -> None:
    src = Path(file_path).expanduser()
    if not src.exists():
        raise CliError(f"file not found: {src}")
    if not src.is_file():
        raise CliError(f"not a regular file: {src}")
    try:
        data = src.read_bytes()
    except OSError as exc:
        raise CliError(f"failed to read {src}: {exc}") from exc
    validate_wav_bytes(data)
    sample_id = hashlib.sha256(data).hexdigest()
    dest = store_pending(root, sample_id, data)
    print(f"imported {sample_id} -> {_display(root, dest)}")


def cmd_label(root: Path, raw_id: str, split: str, label_class: str) -> None:
    if split not in SPLITS:
        raise CliError(f"invalid split: {split}")
    if label_class not in CLASSES:
        raise CliError(f"invalid class: {label_class}")
    sample_id = _normalize_id(raw_id)
    locations = find_locations(root, sample_id)
    if not locations:
        raise CliError(f"not found: sample {sample_id} is not pending or labeled")
    if len(locations) > 1:
        where = ", ".join(_display(root, loc.path) for loc in locations)
        raise CliError(f"conflict: multiple copies of sample {sample_id} exist: {where}")
    src = locations[0]
    target = _target_path(root, split, label_class, sample_id)
    if src.path == target:
        raise CliError(
            f"duplicate: sample {sample_id} is already labeled as {split}/{label_class}"
        )
    if target.exists():
        raise CliError(f"conflict: target already exists: {_display(root, target)}")
    if not src.path.is_file():
        raise CliError(f"conflict: source is not a regular file: {_display(root, src.path)}")
    old_rel = _display(root, src.path)
    new_rel = _display(root, target)
    move_no_overwrite(src.path, target)
    print(f"labeled {sample_id}: {old_rel} -> {new_rel}")


def _wav_files(directory: Path) -> list[Path]:
    if not directory.is_dir():
        return []
    return sorted(
        (p for p in directory.iterdir() if p.is_file() and p.suffix.lower() == ".wav"),
        key=lambda p: p.name,
    )


def scan_samples(root: Path) -> list[Location]:
    rows: list[Location] = []
    for path in _wav_files(root / "pending"):
        rows.append(Location(path.stem, "pending", None, None, path))
    for split in SPLITS:
        for label_class in CLASSES:
            for path in _wav_files(root / split / label_class):
                rows.append(Location(path.stem, "labeled", split, label_class, path))
    pending_rows = sorted((r for r in rows if r.status == "pending"), key=lambda r: r.sample_id)
    labeled_rows = sorted(
        (r for r in rows if r.status == "labeled"),
        key=lambda r: (r.split or "", r.label_class or "", r.sample_id),
    )
    return pending_rows + labeled_rows


def cmd_list(root: Path) -> None:
    print("ID\tSTATUS\tSPLIT\tCLASS\tPATH")
    for loc in scan_samples(root):
        print(
            f"{loc.sample_id}\t{loc.status}\t{loc.split or '-'}\t"
            f"{loc.label_class or '-'}\t{_display(root, loc.path)}"
        )


def cmd_record(root: Path, count: int, seconds: float) -> None:
    if count <= 0:
        raise CliError("--count must be a positive integer")
    if not math.isfinite(seconds) or seconds <= 0:
        raise CliError("--seconds must be a positive number")
    frames = int(round(seconds * SAMPLE_RATE))
    if frames <= 0:
        raise CliError("--seconds is too small")

    try:
        import sounddevice as sd  # 仅显式调用 record 时才加载可选依赖
    except Exception as exc:
        raise CliError(
            f"record requires the optional sounddevice package ({exc}); "
            "install it with: pip install sounddevice"
        ) from exc

    saved = 0
    skipped = 0
    for index in range(1, count + 1):
        prompt = (
            f"[{index}/{count}] 按回车开始录制"
            f"（{seconds:g} 秒，16 kHz 单声道 PCM16）..."
        )
        try:
            input(prompt)
        except (EOFError, KeyboardInterrupt):
            print("\n已停止录入。", file=sys.stderr)
            break

        try:
            audio = sd.rec(frames, samplerate=SAMPLE_RATE, channels=CHANNELS, dtype="int16")
            sd.wait()
        except KeyboardInterrupt:
            try:
                sd.stop()
            except Exception:
                pass
            print("\n录制已取消。", file=sys.stderr)
            break
        except Exception as exc:
            raise CliError(f"recording failed: {exc}") from exc

        try:
            pcm = audio.tobytes() if hasattr(audio, "tobytes") else bytes(audio)
        except Exception as exc:
            raise CliError(f"unexpected audio buffer: {exc}") from exc
        expected_bytes = frames * CHANNELS * SAMPWIDTH
        if len(pcm) != expected_bytes:
            raise CliError(
                f"unexpected audio buffer size: got {len(pcm)} bytes, "
                f"expected {expected_bytes}"
            )

        wav_bytes = encode_wav(pcm)
        sample_id = hashlib.sha256(wav_bytes).hexdigest()
        try:
            dest = store_pending(root, sample_id, wav_bytes)
        except DuplicateSample as exc:
            skipped += 1
            print(f"跳过重复样本：{exc}", file=sys.stderr)
            continue
        saved += 1
        print(f"已保存 {_display(root, dest)}")

    summary = f"完成：保存 {saved} 条"
    if skipped:
        summary += f"，跳过重复 {skipped} 条"
    print(f"{summary}；目录 {_display(root, root / 'pending')}")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="本地 16 kHz 唤醒词样本收集与人工标注（无上传、无后台监听）。",
    )
    parser.add_argument(
        "--root",
        default=DEFAULT_ROOT,
        metavar="DIR",
        help="样本库根目录（默认：%(default)s）",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    def add_subcommand(name: str, help_text: str) -> argparse.ArgumentParser:
        sub = subparsers.add_parser(name, help=help_text)
        sub.add_argument(
            "--root",
            default=argparse.SUPPRESS,
            metavar="DIR",
            help="样本库根目录（覆盖写在子命令前的 --root）",
        )
        return sub

    record = add_subcommand(
        "record",
        "显式调用麦克风录制 16 kHz 单声道 PCM16 样本（需要 sounddevice）",
    )
    record.add_argument("--count", type=int, default=10, help="录制条数（默认：10）")
    record.add_argument("--seconds", type=float, default=2.0, help="每条录制秒数（默认：2）")

    import_cmd = add_subcommand("import", "导入现有 16 kHz 单声道 PCM16 WAV 到 pending")
    import_cmd.add_argument("--file", required=True, metavar="PATH", help="要导入的 WAV 文件")

    add_subcommand("list", "列出 pending 与已标注样本")

    label = add_subcommand("label", "人工确认后将样本归档到 split/class（可更正）")
    label.add_argument(
        "--id", dest="sample_id", required=True, metavar="ID", help="样本 SHA-256 id"
    )
    label.add_argument(
        "--class",
        dest="label_class",
        required=True,
        choices=CLASSES,
        help="positive 或 negative",
    )
    label.add_argument(
        "--split", required=True, choices=SPLITS, help="train、test 或 enroll"
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    root = Path(args.root).expanduser()
    try:
        if args.command == "record":
            cmd_record(root, args.count, args.seconds)
        elif args.command == "import":
            cmd_import(root, args.file)
        elif args.command == "list":
            cmd_list(root)
        elif args.command == "label":
            cmd_label(root, args.sample_id, args.split, args.label_class)
        else:
            parser.error(f"unknown command: {args.command}")
        return 0
    except BrokenPipeError:
        return 0
    except CliError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\n已取消。", file=sys.stderr)
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
