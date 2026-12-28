"""draws the banner and the figure of the fair rule into docs/assets, light and dark
the movies in them are made up, stored 20 times smaller and read back with the package
needs chromium for the PNG of the banner
usage: python tools/pictures.py"""
import pathlib
import shutil
import subprocess

import numpy as np

import secondtake

NAME = "secondtake"
OUT = pathlib.Path(__file__).resolve().parent.parent / "docs/assets"
THEMES = {
    "light": dict(paper="#ffffff", ink="#191919", grey="#666666", accent="#257de0"),
    "dark": dict(paper="#0d1117", ink="#f0f3f6", grey="#9aa4af", accent="#58a6ff"),
}
FONT = "font-family=\"Helvetica, Arial, 'Liberation Sans', sans-serif\""
SIDE, FRAMES, RATIO, LEVELS = 48, 1024, 20, 24


def scene():
    """The activity of six cells on a dim background, without noise, and where the first cell is."""
    rng = np.random.default_rng(3)
    y, x = np.mgrid[:SIDE, :SIDE]
    kernel = np.exp(-np.arange(120) / 25)
    movie = np.full((FRAMES, SIDE, SIDE), 300.0)
    first = None
    for cy, cx in ((14, 13), (11, 34), (25, 24), (35, 11), (37, 36), (24, 42)):
        cell = np.exp(-(((y - cy) / 3.2) ** 2 + ((x - cx) / 3.2) ** 2) ** 2)
        events = np.convolve(rng.random(FRAMES) < 0.012, kernel)[:FRAMES]
        movie += (90 + 260 * events)[:, None, None] * cell
        first = cell > 0.5 if first is None else first
    return movie, first


def recordings():
    """An original, the same stored and read back, and a second recording of the same activity."""
    clean, cell = scene()
    rng = np.random.default_rng(4)
    original, second = (rng.normal(clean, np.sqrt(12 * clean)).clip(0, 65535).astype(np.uint16) for _ in range(2))
    data = secondtake.encode(original, ratio=RATIO)
    assert data[:4] == b"NBL1"
    return original, secondtake.decode(data), second, cell


def tile(frame, x, y, size, low, high):
    """A frame as grey squares, one path for each level of grey."""
    level = np.clip((frame.astype(float) - low) / (high - low) * LEVELS, 0, LEVELS - 1).astype(int)
    out = [f'<g transform="translate({x} {y}) scale({size / SIDE:.4f})" shape-rendering="crispEdges">']
    for k in np.unique(level):
        grey = round(k * 255 / (LEVELS - 1))
        path = "".join(f"M{j} {i}h1v1h-1z" for i, j in np.argwhere(level == k))
        out.append(f'<path fill="rgb({grey},{grey},{grey})" d="{path}"/>')
    return "".join(out) + "</g>"


def text(x, y, size, fill, words, more=""):
    return f'<text x="{x}" y="{y}" font-size="{size}" fill="{fill}" {more}>{words}</text>'


def page(width, height, title, paper, body):
    head = f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {width} {height}" width="{width}" height="{height}" role="img" aria-label="{title}">'
    return "\n".join([head, f'<rect width="{width}" height="{height}" fill="{paper}"/><g {FONT}>', *body, "</g></svg>\n"])


def banner(movies, paper, ink, grey, accent):
    original, decoded, second, cell = movies
    t = int(original[:, cell].mean(1).argmax())
    low, high = np.percentile(original[t], (2, 99.7))
    size, top, middle = 150, 112, 'text-anchor="middle"'
    small = size / RATIO**0.5
    body = [
        text(56, 172, 84, ink, NAME, 'font-weight="700"'),
        text(60, 226, 26, ink, "Brain imaging movies, 20 times smaller."),
        text(60, 262, 26, ink, "As close to the original as a second recording."),
    ]
    for x, frame, words in ((676, original, "a recording"), (914, decoded, "decoded"), (1088, second, "a second take")):
        body += [tile(frame[t], x, top, size, low, high), text(x + size / 2, top + size + 30, 18, grey, words, middle)]
    x = 853
    body += [
        f'<rect x="{x:.1f}" y="{top + (size - small) / 2:.1f}" width="{small:.1f}" height="{small:.1f}" fill="{accent}"/>',
        text(x + small / 2, top + size + 30, 18, accent, "its file", middle),
        f'<path d="M989 {top - 12}v-14h174v14" fill="none" stroke="{accent}" stroke-width="2"/>',
        text(1076, top - 38, 18, accent, "as close to the recording", middle),
    ]
    return page(1280, 360, f"{NAME}. Brain imaging movies, 20 times smaller, as close to the original as a second recording", paper, body)


def rule(movies, paper, ink, grey, accent):
    original, decoded, second, cell = movies
    traces = [m[:, cell].mean(1) for m in movies[:3]]
    t = int(traces[0].argmax())
    low, high = np.percentile(original[t], (2, 99.7))
    floor, top = min(map(np.min, traces)), max(map(np.max, traces))
    close = [np.corrcoef(traces[0], trace)[0, 1] for trace in traces[1:]]
    body = []
    rows = ("original", ink, original), ("decoded, 20 times smaller", accent, decoded), ("second recording", grey, second)
    for i, ((words, colour, movie), trace) in enumerate(zip(rows, traces)):
        y = 34 + 132 * i
        points = " ".join(f"{190 + 1.15 * k:.1f},{y + 100 - 88 * (v - floor) / (top - floor):.1f}" for k, v in enumerate(trace[:400]))
        body += [
            tile(movie[t], 24, y, 104, low, high),
            text(190, y - 4, 17, colour, words),
            f'<polyline points="{points}" fill="none" stroke="{colour}" stroke-width="1.4"/>',
        ]
        if i:
            body += [
                f'<path d="M672 78h{(44, 198)[i - 1]}V{y + 52}h-{(44, 198)[i - 1]}" fill="none" stroke="{colour}" stroke-width="2"/>',
                text(724, y + 42, 17, colour, f"correlation {close[i - 1]:.3f}"),
            ]
    body.append(text(24, 428, 16, grey, "The rule compares these two numbers. It holds when the first is not lower than the second by more than a small limit."))
    return page(900, 446, "The trace of one cell in the original, in the decoded movie and in a second recording", paper, body)


if __name__ == "__main__":
    movies = recordings()
    for theme, colours in THEMES.items():
        (OUT / f"rule-{theme}.svg").write_text(rule(movies, **colours))
        path = OUT / f"banner-{theme}.svg"
        path.write_text(banner(movies, **colours))
        browser = shutil.which("chromium") or shutil.which("google-chrome")
        if not browser:
            raise SystemExit("no chromium, the PNG files are still the old ones")
        subprocess.run(
            [browser, "--headless", "--no-sandbox", "--hide-scrollbars", "--window-size=1280,360", f"--screenshot={path.with_suffix('.png')}", path.as_uri()],
            check=True,
            capture_output=True,
        )
