# PixelSteam Studio

A modern, minimalist native desktop GUI built with **C**, **GTK4**, **Libadwaita**, and **libimagequant 2.18.0** (from [kornelski/pngquant](https://github.com/kornelski/pngquant)) for single and batch PNG compression with a live interactive split-comparison viewer.

## Features

- **Live Split Comparison Viewer**:
  - Draggable **Nub Splitter** separating `[Original]` and `[Optimized]` views — drag left or right to inspect compression vs. quality, and it stays where you leave it.
  - **View Option Row**: `Original Only`, `Split Nub`, `Optimized Only`, `Reset Nub Position`, and `Reset Config`.
  - Smooth zoom (scroll wheel / Fit / 1:1 pixel-peeping), pan, and toggleable transparency backdrops (Checkerboard / Dark / Light).
  - Live floating HUD badges showing dimensions, compressed size, savings percentage, quality score (`Q`), and palette color count.
- **Full `pngquant` Config Editor**:
  - Paired **sliders + exact numeric spin inputs** for Min Quality (`0–100`), Max Quality (`0–100`), Max Palette Colors (`2–256` with quick chips), Speed/Effort (`1–11`), Floyd-Steinberg Dithering (`0.00–1.00`), and Posterization (`0–4` bits).
  - Default **Balanced** preset (`Q 65–85`, `256 colors`, `Speed 3`, `Dither 1.0`, `Strip Metadata`, `Skip if Larger`) for great quality and strong compression.
  - **Save Custom Defaults**: Click **Set as Default** to persist your preferred configuration to `~/.config/pixelsteam-studio/defaults.ini`.
  - Toggleable Metadata Stripping, Fast Zlib, Skip-if-Larger, Aspect-preserving Downscale Resize, Output Destination (Suffix / Folder / Overwrite), and Compatibility flags (`--iebug`, `--transbug`).
- **Single & Multi-threaded Batch Compression**:
  - Drag & drop files or folders anywhere onto the window, or browse files / recursive folders.
  - Supports PNG (with ancillary chunk & gamma preservation) as well as JPEG, WebP, GIF, BMP, and TIFF inputs converted to optimized 1/2/4/8-bit palette PNGs.
  - Parallel batch worker pool with live per-file savings badges, progress bar, and cancel support.

## Building & Testing

```bash
meson setup build
ninja -C build
meson test -C build
./build/pixelsteam-studio
```
# PixelSteam
