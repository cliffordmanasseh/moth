#!/usr/bin/env python3
"""Convert 320x240 PPM screenshots from build/ui to 2x 640x480 PNGs in build/reports/ui."""

from pathlib import Path
from PIL import Image

# Pillow 12.1.1 in this container returns NULL from resize(NEAREST).  BOX on
# an exact 2x integer scale is the same point duplication, so use it instead.
try:
    RESAMPLE_2X = Image.Resampling.BOX
except AttributeError:          # Pillow < 9.1
    RESAMPLE_2X = Image.BOX

def main():
    repo_root = Path(__file__).resolve().parent.parent
    src_dir = repo_root / "build" / "ui"
    dst_dir = repo_root / "docs" / "reports" / "ui"
    dst_dir.mkdir(parents=True, exist_ok=True)
    r3_dir = repo_root / "docs" / "reports" / "ui_r3"
    r3_dir.mkdir(parents=True, exist_ok=True)

    ppms = sorted(src_dir.glob("*.ppm"))
    if not ppms:
        print("No PPM files found in", src_dir)
        return

    print("Converting PPMs to 2x PNGs in build/reports/ui/ and build/reports/ui_r3/...")
    for ppm in ppms:
        with Image.open(ppm) as img:
            w, h = img.size
            # 2x nearest-neighbor scaling
            img2x = img.resize((w * 2, h * 2), resample=RESAMPLE_2X)
            png_name = ppm.stem + ".png"
            png_path = dst_dir / png_name
            img2x.save(png_path)
            print(f"  {ppm.name} ({w}x{h}) -> {png_path.relative_to(repo_root)} ({w*2}x{h*2})")
            if any(ppm.stem.startswith(prefix) for prefix in ("home_", "kit_", "sound_")):
                r3_path = r3_dir / png_name
                img2x.save(r3_path)

    # Also convert Big Type PPMs in build/ui/bt/ -> build/reports/bigtype/ + contact_sheet.png + compare/*.png
    bt_src = src_dir / "bt"
    bt_dst = repo_root / "docs" / "reports" / "bigtype"
    bt_cmp = bt_dst / "compare"
    bt_ppms = sorted(bt_src.glob("*.ppm")) if bt_src.exists() else []
    if bt_ppms:
        from PIL import ImageDraw, ImageFont
        bt_dst.mkdir(parents=True, exist_ok=True)
        bt_cmp.mkdir(parents=True, exist_ok=True)
        print("Converting Big Type PPMs to 2x PNGs in build/reports/bigtype/...")
        bt_imgs = []
        for ppm in bt_ppms:
            with Image.open(ppm) as img:
                w, h = img.size
                img2x = img.resize((w * 2, h * 2), resample=RESAMPLE_2X)
                png_path = bt_dst / (ppm.stem + ".png")
                img2x.save(png_path)
                bt_imgs.append((ppm.stem, img2x))
                print(f"  bt/{ppm.name} ({w}x{h}) -> {png_path.relative_to(repo_root)} ({w*2}x{h*2})")

        # Build 4-column contact sheet
        cols = 4
        rows = (len(bt_imgs) + cols - 1) // cols
        cw, ch = 640, 480
        pad, hdr_h = 16, 28
        sheet_w = cols * cw + (cols + 1) * pad
        sheet_h = rows * (ch + hdr_h) + (rows + 1) * pad
        sheet = Image.new("RGB", (sheet_w, sheet_h), (18, 18, 20))
        draw = ImageDraw.Draw(sheet)
        try:
            fnt = ImageFont.truetype(str(repo_root / "tools/fonts/InterTight-Bold.ttf"), 16)
        except Exception:
            fnt = ImageFont.load_default()
        for idx, (stem, im) in enumerate(bt_imgs):
            r = idx // cols
            c = idx % cols
            x = pad + c * (cw + pad)
            y = pad + r * (ch + hdr_h + pad)
            draw.text((x + 4, y + 4), stem, fill=(244, 244, 240), font=fnt)
            sheet.paste(im, (x, y + hdr_h))
        sheet_path = bt_dst / "contact_sheet.png"
        sheet.save(sheet_path)
        print(f"  Saved {sheet_path.relative_to(repo_root)} ({sheet_w}x{sheet_h})")

        # Update right half (RENDER) of existing compare/*.png images if present
        for stem, im in bt_imgs:
            cmp_path = bt_cmp / (stem + ".png")
            if cmp_path.exists():
                with Image.open(cmp_path) as cmp_img:
                    cmp_copy = cmp_img.copy()
                # Right panel starts at x = cmp_copy.width - 640, y = cmp_copy.height - 480
                rx = cmp_copy.width - 640
                ry = cmp_copy.height - 480
                cmp_copy.paste(im, (rx, ry))
                cmp_copy.save(cmp_path)
        print(f"  Updated {len(bt_imgs)} side-by-side comparisons in {bt_cmp.relative_to(repo_root)}/")

    # Also convert Big Type motion PPMs in build/ui/bt_motion/ -> build/reports/bigtype/motion/ + takeover_strip.png
    mot_src = src_dir / "bt_motion"
    mot_dst = bt_dst / "motion"
    mot_ppms = sorted(mot_src.glob("*.ppm")) if mot_src.exists() else []
    if mot_ppms:
        from PIL import ImageDraw, ImageFont
        mot_dst.mkdir(parents=True, exist_ok=True)
        print("Converting Big Type motion PPMs to 2x PNGs in build/reports/bigtype/motion/...")
        mot_imgs = []
        for ppm in mot_ppms:
            with Image.open(ppm) as img:
                w, h = img.size
                img2x = img.resize((w * 2, h * 2), resample=RESAMPLE_2X)
                png_path = mot_dst / (ppm.stem + ".png")
                img2x.save(png_path)
                mot_imgs.append((ppm.stem, img2x))
                print(f"  bt_motion/{ppm.name} ({w}x{h}) -> {png_path.relative_to(repo_root)} ({w*2}x{h*2})")

        takeover_frames = [(stem, im) for stem, im in mot_imgs if stem.startswith("takeover_")]
        if takeover_frames:
            try:
                fnt = ImageFont.truetype(str(repo_root / "tools/fonts/InterTight-Bold.ttf"), 16)
            except Exception:
                fnt = ImageFont.load_default()
            cw, ch = 640, 480
            pad, hdr_h = 16, 28
            # 1x8 horizontal filmstrip
            strip_w = len(takeover_frames) * cw + (len(takeover_frames) + 1) * pad
            strip_h = ch + hdr_h + 2 * pad
            strip = Image.new("RGB", (strip_w, strip_h), (18, 18, 20))
            sdraw = ImageDraw.Draw(strip)
            for idx, (stem, im) in enumerate(takeover_frames):
                x = pad + idx * (cw + pad)
                y = pad
                sdraw.text((x + 4, y + 4), stem, fill=(244, 244, 240), font=fnt)
                strip.paste(im, (x, y + hdr_h))
            strip_path = mot_dst / "takeover_strip.png"
            strip.save(strip_path)
            print(f"  Saved {strip_path.relative_to(repo_root)} ({strip_w}x{strip_h})")

            # 4x2 grid strip for compact review
            gcols, grows = 4, (len(takeover_frames) + 3) // 4
            gw = gcols * cw + (gcols + 1) * pad
            gh = grows * (ch + hdr_h) + (grows + 1) * pad
            grid = Image.new("RGB", (gw, gh), (18, 18, 20))
            gdraw = ImageDraw.Draw(grid)
            for idx, (stem, im) in enumerate(takeover_frames):
                r = idx // gcols
                c = idx % gcols
                x = pad + c * (cw + pad)
                y = pad + r * (ch + hdr_h + pad)
                gdraw.text((x + 4, y + 4), stem, fill=(244, 244, 240), font=fnt)
                grid.paste(im, (x, y + hdr_h))
            grid_path = mot_dst / "takeover_grid.png"
            grid.save(grid_path)
            print(f"  Saved {grid_path.relative_to(repo_root)} ({gw}x{gh})")

if __name__ == "__main__":
    main()
