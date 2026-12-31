"""Flag video frames with a sudden increase in fine texture in a fixed crop.

Local developer tool. Needs PyAV and NumPy. Input must be a local regular
file. Coordinates are in the upright camera frame after display rotation.
Only frame numbers, camera times and aggregate metrics are printed. Use the
same crop on recordings with the same framing. Always review candidates.
"""
import argparse
from pathlib import Path
from itertools import groupby
from math import isfinite
import stat

import numpy as np


def region(value):
    try:
        box = tuple(map(int, value.split(",")))
        if len(box) != 4 or not (0 <= box[0] < box[2] and 0 <= box[1] < box[3]):
            raise ValueError
        return box
    except ValueError as e:
        raise argparse.ArgumentTypeError("expected x0,y0,x1,y1 for a nonempty crop") from e


def metrics(rgb, box):
    """Use three-pixel and seven-pixel spans in original camera pixels.

    Both axes are kept at native scale. A clipped mean avoids assigning
    excessive weight to a very small number of bright edges.
    """
    x0, y0, x1, y1 = box
    if (rgb.ndim != 3 or rgb.shape[2] != 3 or rgb.dtype != np.uint8
            or x0 < 3 or x0 >= x1 or x1 + 3 > rgb.shape[1] or not 0 <= y0 < y1 <= rgb.shape[0]):
        raise ValueError("crop must fit an RGB8 frame with 3 pixels to spare on each side")
    px = rgb[y0:y1, x0-3:x1+3].astype(np.int16)
    gray = (px[:, :, 0] + 2*px[:, :, 1] + px[:, :, 2]) // 4
    middle = 2 * gray[:, 3:-3]
    small = np.abs(gray[:, 2:-4] + gray[:, 4:-2] - middle)
    wide = np.abs(gray[:, :-6] + gray[:, 6:] - middle)
    return np.minimum(small, 32).mean(), (wide > 24).mean()


def intervals(frames):
    """Group consecutive decoded frames only. Dropped frames remain unknown."""
    for _, group in groupby(enumerate(frames), key=lambda item: item[1][0] - item[0]):
        yield [item for _, item in group]


def measure(path, box):
    import av
    if not stat.S_ISREG(path.stat().st_mode):
        raise ValueError("a regular file is required")
    with av.open(str(path), options={"protocol_whitelist": "file"}) as c:
        stream = c.streams.video[0]
        stream.thread_type = "AUTO"
        shape = None
        previous = None
        for i, frame in enumerate(c.decode(stream)):
            if frame.time is None or not isfinite(frame.time) or (previous is not None and frame.time <= previous):
                raise ValueError("missing or nonmonotonic presentation time")
            previous = frame.time
            if frame.rotation % 90:
                raise ValueError("only multiples of 90 degrees are supported")
            img = np.rot90(frame.to_ndarray(format="rgb24"), int(frame.rotation // 90))
            if shape is None:
                shape = img.shape
            if img.shape != shape:
                raise ValueError("frame size changed")
            yield (i, frame.time, *metrics(img, box))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("video", type=Path)
    p.add_argument("--crop", type=region, required=True)
    p.add_argument("--detail", type=float, default=2.5)
    p.add_argument("--edges", type=float, default=0.065)
    p.add_argument("--csv", action="store_true", help="emit all scores to stdout")
    args = p.parse_args()
    if not (0 < args.detail <= 32 and 0 < args.edges < 1):
        p.error("expected 0 < detail <= 32 and 0 < edges < 1")
    data = list(measure(args.video, args.crop))
    if not data:
        p.error("empty video stream")
    if args.csv:
        print("frame,pts_s,detail,edges,candidate")
        for i, t, d, e in data:
            print(f"{i},{t:.6f},{d:.5f},{e:.5f},{int(d > args.detail and e > args.edges)}")
        return
    marks = [row for row in data if row[2] > args.detail and row[3] > args.edges]
    groups = list(intervals(marks))
    print(f"frames={len(data)} pts={data[0][1]:.4f}..{data[-1][1]:.4f} "
          f"candidates={len(marks)} sequences={len(groups)}")
    for seq in groups:
        a, b = seq[0], seq[-1]
        print(f"frames {a[0]}..{b[0]} camera_s={a[1]:.4f}..{b[1]:.4f} "
              f"peak_detail={max(r[2] for r in seq):.2f} peak_edges={max(r[3] for r in seq):.3f}")


if __name__ == "__main__":
    main()
