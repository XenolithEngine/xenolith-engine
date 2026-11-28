#!/usr/bin/env python3
"""Save paired render differences; glyph rasterization is reported separately from boxes."""
import json
from pathlib import Path
import sys
from PIL import Image, ImageChops, ImageStat

def pixels(image):
    raw = image.tobytes()
    return zip(raw[0::3], raw[1::3], raw[2::3])


root = Path(sys.argv[1])
report = []
for native_path in sorted(root.glob("native-*.png")):
    suffix = native_path.name[len("native-"):]
    browser_path = root / ("browser-" + suffix)
    native = Image.open(native_path).convert("RGB")
    browser = Image.open(browser_path).convert("RGB")
    if native.size != browser.size:
        raise SystemExit(f"extent mismatch: {native.size} != {browser.size}")
    difference = ImageChops.difference(native, browser)
    difference.save(root / ("diff-" + suffix))
    mean = ImageStat.Stat(difference).mean
    if max(mean) > 5.0:
        raise SystemExit("mean channel difference exceeds calibrated 5/255: " + suffix)
    boxes = json.loads((root / ("native-" + suffix.replace(".png", ".json"))).read_text())
    label = boxes.get("title", boxes.get("rich"))
    if label:
        x, y, w, h = (int(label[k]) for k in ("x", "y", "width", "height"))
        text_pixels = native.crop((x, y, x + w, y + h))
        if not any(min(pixel) >= 220 for pixel in pixels(text_pixels)):
            raise SystemExit("missing white text: " + suffix)
    if "opacity-text" in boxes:
        box = boxes["opacity-text"]
        x, y, w, h = (int(box[k]) for k in ("x", "y", "width", "height"))
        peak = max(min(pixel) for pixel in pixels(native.crop((x, y, x + w, y + h))))
        if not 85 <= peak <= 100:
            raise SystemExit(f"incorrect composed text opacity: {suffix}, peak={peak}")
    if "image" in boxes:
        box = boxes["image"]
        x, y, w, h = (int(box[k]) for k in ("x", "y", "width", "height"))
        if not any(r >= 200 and g >= 100 and b <= 80 for r, g, b in pixels(native.crop((x, y, x + w, y + h)))):
            raise SystemExit("missing vector image: " + suffix)
        box = boxes["raster"]
        x, y, w, h = (int(box[k]) for k in ("x", "y", "width", "height"))
        if max(ImageStat.Stat(native.crop((x, y, x + w, y + h))).stddev) < 1:
            raise SystemExit("missing raster image: " + suffix)
    report.append(dict(pair=suffix, width=native.width, height=native.height,
                       mean_absolute_channels=mean, max_mean_channel=5.0, text_and_images_present=True))
(root / "pixel-diff.json").write_text(json.dumps(report, indent=2) + "\n")
print(json.dumps(report))
