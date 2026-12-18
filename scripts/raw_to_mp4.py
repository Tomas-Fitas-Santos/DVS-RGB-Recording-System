"""Convert the recorder's BayerRG8 rgb.raw file to an MP4 using FFmpeg."""
import argparse
import math
from pathlib import Path
import shutil
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="Path to rgb.raw")
    parser.add_argument("--resolution", default="2048x1536", help="WIDTHxHEIGHT (default: 2048x1536)")
    parser.add_argument("--fps", type=float, required=True, help="Recorded frame rate")
    parser.add_argument("-o", "--output", type=Path, help="Output MP4 (default: next to input)")
    parser.add_argument("--gamma", type=float, default=2.2, help="Display gamma correction (default: 2.2; 1.0 disables it)")
    parser.add_argument("--crf", type=int, default=18, help="H.264 quality, 0-51 (default: 18)")
    parser.add_argument("--lossless", action="store_true", help="Preserve full RGB resolution with lossless H.264 (overrides --crf)")
    parser.add_argument("--preset", default="medium", help="H.264 encoding preset (default: medium)")
    parser.add_argument("--ffmpeg", default="ffmpeg", help="FFmpeg executable or path")
    parser.add_argument("--overwrite", action="store_true", help="Allow replacing an existing MP4")
    args = parser.parse_args()

    try:
        width, height = map(int, args.resolution.lower().split("x"))
        if width <= 0 or height <= 0 or width % 2 or height % 2:
            raise ValueError
    except ValueError:
        parser.error("--resolution must be positive, even WIDTHxHEIGHT")

    if not math.isfinite(args.fps) or args.fps <= 0:
        parser.error("--fps must be positive and finite")
    if not math.isfinite(args.gamma) or not 0.1 <= args.gamma <= 10:
        parser.error("--gamma must be between 0.1 and 10")
    if not 0 <= args.crf <= 51:
        parser.error("--crf must be between 0 and 51")

    source = args.input
    output = args.output or source.with_suffix(".mp4")
    if not source.is_file():
        parser.error(f"Input file not found: {source}")
    if output.suffix.lower() != ".mp4" or source.resolve() == output.resolve():
        parser.error("Output must be a different file with a .mp4 extension")
    if output.exists() and not args.overwrite:
        parser.error(f"Output already exists: {output} (use --overwrite to replace)")
    frames, remainder = divmod(source.stat().st_size, width * height)
    if not frames or remainder:
        parser.error("File size is not a positive multiple of WIDTH x HEIGHT bytes; "
                     "check the resolution or whether the BayerRG8 recording is complete")

    ffmpeg = shutil.which(args.ffmpeg)
    if ffmpeg is None:
        parser.error("FFmpeg not found. Install it or use --ffmpeg PATH_TO_FFMPEG")

    print(f"Converting {frames} frames ({frames / args.fps:.2f} s) "
          f"at {width}x{height}, {args.fps:g} fps, gamma {args.gamma:g}", flush=True)
    command = [
        ffmpeg, "-y" if args.overwrite else "-n",
        "-f", "rawvideo", "-pixel_format", "bayer_rggb8",
        "-video_size", f"{width}x{height}", "-framerate", str(args.fps),
        "-i", str(source),
    ]
    if args.lossless:
        filters = "format=rgb24"
        if args.gamma != 1.0:
            expr = f"gammaval(1/{args.gamma:g})"
            filters += f",lutrgb=r={expr}:g={expr}:b={expr}"
        command += ["-vf", filters, "-c:v", "libx264rgb", "-preset", args.preset,
                    "-crf", "0", "-pix_fmt", "rgb24"]
    else:
        if args.gamma != 1.0:
            command += ["-vf", f"eq=gamma={args.gamma:g}"]
        command += ["-c:v", "libx264", "-preset", args.preset,
                    "-crf", str(args.crf), "-pix_fmt", "yuv420p"]
    command += ["-movflags", "+faststart", str(output)]
    try:
        subprocess.run(command, check=True)
    except (OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"FFmpeg conversion failed: {error}")
    print(f"Saved: {output}")


if __name__ == "__main__":
    main()
