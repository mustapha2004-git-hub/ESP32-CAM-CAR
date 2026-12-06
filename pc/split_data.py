"""
split_data.py - split data/road/all into train / val.
Frames are split in blocks of consecutive images (not randomly), because
neighbouring frames look almost the same and a random split would give a fake high score.
Run again after recording more data (it rebuilds train/ and val/).
"""
import os, shutil

SRC, DST = "data/road/all", "data/road"
for sub in ("train", "val"):
    shutil.rmtree(f"{DST}/{sub}", ignore_errors=True)

for c in sorted(os.listdir(SRC)):
    files = sorted(os.listdir(f"{SRC}/{c}"))            # names are timestamps = time order
    chunk = max(5, min(30, len(files) // 10))
    n_val = 0
    for i, f in enumerate(files):
        sub = "val" if (i // chunk) % 5 == 4 else "train"
        os.makedirs(f"{DST}/{sub}/{c}", exist_ok=True)
        shutil.copy(f"{SRC}/{c}/{f}", f"{DST}/{sub}/{c}/{f}")
        n_val += sub == "val"
    print(f"{c:8s} total {len(files):5d}   val {n_val:4d}")
