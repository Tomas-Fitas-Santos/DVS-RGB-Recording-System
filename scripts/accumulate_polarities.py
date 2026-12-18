"""Export RGB frames and their exposure-time DVXplorer polarity images."""
import argparse
import csv
import json
from pathlib import Path
import sys

import cv2
import numpy as np

# RGB triplets from the recorder's Qt event preview (ON, OFF).
ON = (30, 205, 255)
OFF = (255, 100, 160)


def read_index(path, key):
    with path.open(newline="", encoding="utf-8-sig") as file:
        rows = list(csv.DictReader(file))
    result = {int(row[key]): row for row in rows}
    if not rows or len(result) != len(rows):
        raise ValueError(f"{path.name}: empty index or duplicate {key}")
    return result


def choose_pairs(frames, windows, metadata, selected, offset=None, explicit=None):
    """Ordinary pairing is by recorded order; explicit pairs override it."""
    if explicit:
        return [(f, w) for f, w in explicit]
    if not selected:
        raise ValueError("Select frames with --frames or explicit --pair FRAME:WINDOW.")
    if offset is None:
        issues = []
        if sorted(frames) != list(range(len(frames))):
            issues.append("non-consecutive frame indices")
        if sorted(windows) != list(range(1, len(windows) + 1)):
            issues.append("non-consecutive exposure indices")
        if len(frames) != len(windows):
            issues.append(f"{len(frames)} RGB frames vs {len(windows)} exposure windows")
        ids = [int(frames[i]["frame_id"]) for i in sorted(frames)]
        if any(b != a + 1 for a, b in zip(ids, ids[1:])):
            issues.append("RGB frame ID gaps")
        for key in ("rgb_missing_frame_ids", "rgb_incomplete_frames",
                    "repeated_exposure_start_edges", "unmatched_exposure_end_edges",
                    "invalid_exposure_durations", "open_exposure_window_at_stop"):
            if metadata.get(key):
                issues.append(key)
        if issues:
            raise ValueError("Cannot safely assume order-based correspondence: "
                             + "; ".join(issues)
                             + ". Inspect the indices and use --pair FRAME:WINDOW, "
                               "or --window-offset N for a verified constant offset.")
        offset = 0
    return [(f, f + 1 + offset) for f in selected]


def exposure_interval(row):
    start, end = int(row["start_dvx_us"]), int(row["end_dvx_us"])
    if start < 0 or end <= start or int(row["duration_us"]) != end - start:
        raise ValueError(f"Invalid/zero-duration exposure window {row['window_index']}")
    return start, end


def read_rgb(raw, row, metadata, linear=False):
    width, height = int(row["width"]), int(row["height"])
    size, offset = int(row["bytes"]), int(row["byte_offset"])
    if (row["pixel_format"] != "BayerRG8" or width < 4 or height < 4
            or size != width * height or offset < 0):
        raise ValueError(f"Invalid BayerRG8 layout for frame {row['frame_index']}")
    raw.seek(offset)
    data = raw.read(size)
    if len(data) != size:
        raise ValueError(f"Truncated RGB data for frame {row['frame_index']}")
    bayer = np.frombuffer(data, np.uint8).reshape(height, width)
    rgb = cv2.cvtColor(bayer, cv2.COLOR_BayerRGGB2RGB)
    # Use the same display-only gamma/white balance as the Pi unless disabled.
    if not linear:
        gamma = float(metadata.get("rgb_preview_gamma", 2.2))
        multipliers = (float(metadata.get("rgb_preview_red_multiplier", 1.0)),
                       1.0, float(metadata.get("rgb_preview_blue_multiplier", 1.0)))
        if gamma <= 0 or any(m <= 0 for m in multipliers):
            raise ValueError("Invalid RGB preview correction parameters")
        for channel, multiplier in enumerate(multipliers):
            lut = np.floor(255 * np.clip(np.arange(256) * multiplier / 255,
                                        0, 1) ** (1 / gamma) + 0.5).astype(np.uint8)
            rgb[:, :, channel] = lut[rgb[:, :, channel]]
    return rgb


def read_packets(path):
    try:
        import aedat
    except ImportError as error:
        raise ValueError("Install the AEDAT4 reader: python -m pip install aedat") from error
    decoder = aedat.Decoder(str(path))
    streams = [(sid, s) for sid, s in decoder.id_to_stream().items()
               if s["type"] == "events"]
    if len(streams) != 1:
        raise ValueError("Expected exactly one event stream in events.aedat4")
    stream_id, info = streams[0]
    packets = (p["events"] for p in decoder if p["stream_id"] == stream_id
               and "events" in p)
    return int(info["width"]), int(info["height"]), packets


def add_events(image, events):
    """Last chronological event wins at each pixel, like the recorder preview."""
    h, w = image.shape[:2]
    x, y = events["x"].astype(np.int64), events["y"].astype(np.int64)
    if np.any((x < 0) | (x >= w) | (y < 0) | (y >= h)):
        raise ValueError("Event coordinates outside the sensor resolution")
    pixel = y * w + x
    # np.unique on reversed input finds the last occurrence, including ties.
    indices = len(pixel) - 1 - np.unique(pixel[::-1], return_index=True)[1]
    polarity = events["on"].astype(bool)
    image.reshape(-1, 3)[pixel[indices]] = np.where(
        polarity[indices, None], ON, OFF)
    return int(np.count_nonzero(polarity)), int(len(polarity) - np.count_nonzero(polarity))


def accumulate(packets, intervals, width, height):
    """Stream ordered AEDAT4 packets once, yielding each selected [start, end)."""
    # Intervals are disjoint, sorted in DVXplorer time. Hold only one image.
    intervals = iter(intervals)
    current = next(intervals, None)
    image = np.zeros((height, width, 3), dtype=np.uint8)
    on = off = 0
    previous = None
    for events in packets:
        if current is None:
            return
        if not len(events):
            continue
        t = events["t"]
        if (previous is not None and t[0] < previous) or np.any(t[1:] < t[:-1]):
            raise ValueError("Event timestamps are not in chronological order")
        previous = t[-1]
        while current is not None:
            start, end, pair = current
            if int(t[-1]) < start:
                break
            lo, hi = np.searchsorted(t, [start, end], side="left")
            if hi > lo:
                a, b = add_events(image, events[lo:hi])
                on, off = on + a, off + b
            if int(t[-1]) < end:
                break
            yield pair, image, on, off
            current = next(intervals, None)
            image = np.zeros_like(image)
            on = off = 0
    # No later events may occur (e.g. static scene); an empty image is valid.
    while current is not None:
        yield current[2], image, on, off
        current = next(intervals, None)
        image = np.zeros_like(image)
        on = off = 0


def orient_events(image, flip="horizontal"):
    """Reflect event coordinates for the beam-splitter view, preserving polarity."""
    if flip == "horizontal":
        return np.ascontiguousarray(image[:, ::-1])
    if flip == "vertical":
        return np.ascontiguousarray(image[::-1, :])
    if flip == "both":
        return np.ascontiguousarray(image[::-1, ::-1])
    if flip == "none":
        return image
    raise ValueError(f"Unknown event flip: {flip}")


def save_png(path, rgb):
    # imencode + tofile supports Windows paths containing non-ASCII characters.
    ok, encoded = cv2.imencode(".png", cv2.cvtColor(rgb, cv2.COLOR_RGB2BGR))
    if not ok:
        raise ValueError(f"Could not encode {path.name}")
    encoded.tofile(str(path))


def save_comparison(path, rgb, events, start, end, show=False):
    import matplotlib.pyplot as plt
    from matplotlib.patches import Patch

    fig, axes = plt.subplots(1, 2, figsize=(9, 3.8))
    for ax, image, title in zip(axes, (rgb, events),
                                ("RGB frame", f"Events during exposure ({(end-start)/1000:.3f} ms)")):
        ax.imshow(image, interpolation="nearest")
        ax.set_title(title, fontsize=11)
        ax.axis("off")
    axes[1].legend(handles=[Patch(color=np.array(ON)/255, label="ON (+)"),
                            Patch(color=np.array(OFF)/255, label="OFF (-)")],
                   loc="upper center", bbox_to_anchor=(0.5, 0), ncol=2,
                   frameon=False, fontsize=9)
    fig.subplots_adjust(left=.015, right=.985, bottom=.12, top=.92, wspace=.04)
    fig.savefig(path, dpi=300, bbox_inches="tight", pad_inches=.08)
    if show:
        plt.show()
    plt.close(fig)


def parse_pair(value):
    try:
        f, w = map(int, value.split(":"))
        return f, w
    except ValueError as error:
        raise argparse.ArgumentTypeError("Use FRAME:WINDOW, e.g. 10:11") from error


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session", type=Path, help="Paired recording folder")
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--frames", type=int, nargs="+", help="Zero-based RGB frame_index values")
    group.add_argument("--pair", type=parse_pair, nargs="+", help="Verified frame_index:window_index pairs")
    parser.add_argument("--window-offset", type=int, help="Verified offset from window_index = frame_index + 1")
    parser.add_argument("--output", type=Path, help="Output folder (default: session/polarity_accumulations)")
    parser.add_argument("--linear-rgb", action="store_true", help="Omit preview gamma and white balance")
    parser.add_argument("--event-flip", choices=("horizontal", "vertical", "both", "none"),
                        default="horizontal", help="Reflect event images (default: horizontal/left-right)")
    parser.add_argument("--show", action="store_true", help="Display each comparison figure")
    args = parser.parse_args()
    session = args.session
    if args.pair and args.window_offset is not None:
        parser.error("--pair and --window-offset cannot be combined")
    frames = read_index(session / "rgb.frames.csv", "frame_index")
    windows = read_index(session / "rgb.exposures.csv", "window_index")
    metadata = json.loads((session / "session.json").read_text(encoding="utf-8-sig"))
    pairs = choose_pairs(frames, windows, metadata, args.frames, args.window_offset, args.pair)
    if len(set(pairs)) != len(pairs) or len({w for _, w in pairs}) != len(pairs):
        raise ValueError("Select each exposure window only once")
    intervals = []
    for frame, window in pairs:
        if frame not in frames or window not in windows:
            raise ValueError(f"Frame {frame} or exposure window {window} not found")
        start, end = exposure_interval(windows[window])
        intervals.append((start, end, (frame, window)))
    intervals.sort()
    if any(a[1] > b[0] for a, b in zip(intervals, intervals[1:])):
        raise ValueError("Selected exposure windows overlap")
    print("Pairing by recorded order (not a verified hardware frame association)."
          if not args.pair and args.window_offset is None
          else "Using explicitly supplied frame/exposure correspondence.")
    print(f"Event orientation: {args.event_flip}; no spatial calibration or resampling applied.")
    width, height, packets = read_packets(session / "events.aedat4")
    output = args.output or session / "polarity_accumulations"
    output.mkdir(parents=True, exist_ok=True)
    lookup = {pair: (start, end) for start, end, pair in intervals}
    with (session / "rgb.raw").open("rb") as raw, (output / "selected_frames.csv").open(
            "w", newline="", encoding="utf-8") as file:
        writer = csv.writer(file)
        writer.writerow(["frame_index", "frame_id", "window_index", "start_dvx_us",
                         "end_dvx_us", "duration_us", "on_events", "off_events",
                         "pairing", "rgb_display", "pixel_representation", "event_flip"])
        for (frame, window), events, on, off in accumulate(packets, intervals, width, height):
            start, end = lookup[(frame, window)]
            rgb = read_rgb(raw, frames[frame], metadata, args.linear_rgb)
            stem = f"frame_{frame:06d}_window_{window:06d}"
            save_png(output / f"{stem}_rgb.png", rgb)
            events = orient_events(events, args.event_flip)
            save_png(output / f"{stem}_events.png", events)
            save_comparison(output / f"{stem}_comparison.png", rgb, events, start, end, args.show)
            writer.writerow([frame, frames[frame]["frame_id"], window, start, end,
                             end-start, on, off, "explicit" if args.pair else
                             ("offset" if args.window_offset is not None else "order_assumed"),
                             "linear" if args.linear_rgb else "preview_corrected", "last_event", args.event_flip])
            file.flush()
            print(f"Frame {frame} / window {window}: {end-start} us, "
                  f"{on:,} ON, {off:,} OFF")
    print(f"Saved to {output}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, KeyError, OSError, RuntimeError) as error:
        sys.exit(f"Error: {error}")
