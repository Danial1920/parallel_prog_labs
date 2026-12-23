import argparse
import csv
from functools import lru_cache
import math
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parents[1]
INK = "#162535"
MUTED = "#495D71"
GRID = "#D9E1E9"
BLUE = "#155F9A"
ORANGE = "#B44918"


@lru_cache(maxsize=None)
def font(size, bold=False):
    candidates = [
        Path("/System/Library/Fonts/Supplemental") / ("Arial Bold.ttf" if bold else "Arial.ttf"),
        Path("/usr/share/fonts/truetype/dejavu") /
        ("DejaVuSans-Bold.ttf" if bold else "DejaVuSans.ttf"),
    ]
    for path in candidates:
        if path.is_file():
            return ImageFont.truetype(str(path), size)
    raise OSError("Установите Arial (macOS) или DejaVu Sans (Linux) для кириллицы.")


def label(draw, point, text, size, *, bold=False, color=INK, anchor="lt"):
    draw.text(point, text, font=font(size, bold), fill=color, anchor=anchor)


def number(value):
    if value == 0:
        return "0"
    return f"{value:g}".replace("-", "−").replace(".", ",")


def count(value):
    return f"{int(value):,}".replace(",", " ")


def canvas(width, height, title, subtitle):
    image = Image.new("RGB", (width, height), "white")
    draw = ImageDraw.Draw(image)
    label(draw, (55, 37), title, 53, bold=True)
    label(draw, (57, 107), subtitle, 32, color=MUTED)
    return image, draw


def save(image, filename):
    image.save(filename, dpi=(260, 260), optimize=True)


class Axes:
    def __init__(self, draw, box, xlim, ylim):
        self.draw = draw
        self.left, self.top, self.right, self.bottom = box
        self.xlim = xlim
        self.ylim = ylim

    def at(self, x, y):
        x0, x1 = self.xlim
        y0, y1 = self.ylim
        return (
            self.left + (x - x0) / (x1 - x0) * (self.right - self.left),
            self.bottom - (y - y0) / (y1 - y0) * (self.bottom - self.top),
        )

    def grid(self, xs, ys):
        for value in xs:
            x, _ = self.at(value, self.ylim[0])
            self.draw.line((x, self.top, x, self.bottom), fill=GRID, width=2)
            label(self.draw, (x, self.bottom + 13), number(value), 29, anchor="mt")
        for value in ys:
            _, y = self.at(self.xlim[0], value)
            self.draw.line((self.left, y, self.right, y), fill=GRID, width=2)
            label(self.draw, (self.left - 13, y), number(value), 29, anchor="rm")
        self.draw.rectangle((self.left, self.top, self.right, self.bottom), outline=MUTED, width=2)

    def axis_labels(self, horizontal, vertical=None):
        label(self.draw, ((self.left + self.right) / 2, self.bottom + 58),
              horizontal, 31, anchor="mt")
        if vertical:
            label(self.draw, (self.left, self.top - 11), vertical, 29, anchor="lb")


def circle(draw, point, radius, fill, outline=None, width=1):
    x, y = point
    draw.ellipse((x - radius, y - radius, x + radius, y + radius),
                 fill=fill, outline=outline, width=width)


def mandelbrot_plot(work, binary, output):
    point_count = 25_000
    subprocess.run([binary, "4", str(point_count)], cwd=work, check=True, timeout=60)
    with (work / "mandelbrot.csv").open(newline="", encoding="utf-8") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != point_count:
        raise ValueError(f"В mandelbrot.csv {len(rows)} строк вместо {point_count}")

    image, draw = canvas(1340, 1300, "Множество Мандельброта",
                         "25 000 точек с подтверждённой принадлежностью")
    axes = Axes(draw, (150, 195, 1190, 1195), (-2.05, 0.55), (-1.25, 1.25))
    axes.grid((-2, -1.5, -1, -0.5, 0, 0.5), (-1, -0.5, 0, 0.5, 1))
    axes.axis_labels("Re(c)", "Im(c)")
    for row in rows:
        circle(draw, axes.at(float(row["x"]), float(row["y"])), 1.7, BLUE)
    save(image, output)


def nbody_plot(work, binary, output):
    initial = ROOT / "nbody" / "examples" / "circular_pair.txt"
    subprocess.run(
        [binary, "12.56", initial, "--threads", "2", "--dt", "0.002", "--method", "pairs"],
        cwd=work, check=True, timeout=60,
    )
    with (work / "nbody.csv").open(newline="", encoding="utf-8") as stream:
        rows = list(csv.DictReader(stream))
    if not rows or float(rows[0]["t"]) != 0.0 or float(rows[-1]["t"]) != 12.56:
        raise ValueError("nbody.csv не содержит полный интервал от 0 до 12,56 с")

    image, draw = canvas(1340, 1305, "Траектории двух тел",
                         "Проекция на плоскость xy за 12,56 с, шаг 0,002 с")
    axes = Axes(draw, (175, 229, 1165, 1219), (-1.5, 1.5), (-1.5, 1.5))
    ticks = (-1.5, -1, -0.5, 0, 0.5, 1, 1.5)
    axes.grid(ticks, ticks)
    axes.axis_labels("x, м", "y, м")
    for body, color in enumerate((BLUE, ORANGE), 1):
        path = [axes.at(float(row[f"x{body}"]), float(row[f"y{body}"])) for row in rows]
        draw.line(path, fill=color, width=5, joint="curve")
        circle(draw, path[0], 10, color, "white", 2)

    center_x, center_y = axes.at(0, 0)
    draw.line((center_x - 12, center_y, center_x + 12, center_y), fill=INK, width=4)
    draw.line((center_x, center_y - 12, center_x, center_y + 12), fill=INK, width=4)
    for offset, color, text in (
        (57, BLUE, "Тело 1"),
        (231, ORANGE, "Тело 2"),
        (405, INK, "Точка обозначает старт"),
        (841, INK, "Плюс обозначает центр масс"),
    ):
        if color != INK:
            circle(draw, (offset + 7, 167), 7, color)
            offset += 24
        label(draw, (offset, 167), text, 28, color=color, anchor="lm")
    save(image, output)


PROGRAM_LABELS = {
    "mandelbrot": ("Мандельброт", ("sampling",), ("Выборка точек",)),
    "nbody": ("Моделирование N тел", ("pairs", "direct"), ("Симметричные пары", "Прямое суммирование")),
    "rwlock": ("Чтение и запись в списке", ("pthread", "custom"), ("pthread_rwlock_t", "Своя блокировка")),
}


def read_summary(path):
    measurements = {}
    with path.open(newline="", encoding="utf-8") as stream:
        for row in csv.DictReader(stream):
            program, variant, workload = (row[key] for key in ("program", "variant", "workload"))
            series = measurements.setdefault(program, {}).setdefault(workload, {})
            thread_count = int(row["threads"])
            mean_ms = float(row["mean_seconds"]) * 1000
            stdev_ms = float(row["stdev_seconds"]) * 1000
            by_thread = series.setdefault(variant, {})
            if thread_count in by_thread or thread_count < 1:
                raise ValueError(f"Некорректная серия {program}, {workload}, {variant}, {thread_count}")
            if not (math.isfinite(mean_ms) and mean_ms > 0 and math.isfinite(stdev_ms) and stdev_ms >= 0):
                raise ValueError("Некорректное среднее или отклонение времени")
            by_thread[thread_count] = (mean_ms, stdev_ms, row)
    return measurements


def panel_title(program, row):
    if program == "mandelbrot":
        return f'{count(row["npoints"])} точек'
    if program == "nbody":
        return f'{count(row["nbody_n"])} тел'
    fractions = "/".join(
        number(100 * float(row[key]))
        for key in ("member_fraction", "insert_fraction", "delete_fraction")
    )
    return f"{fractions} % — поиск/вставка/удаление"


def benchmark_subtitle(program, row):
    if program == "nbody":
        return f'Шаг {number(float(row["dt"]))} с, интервал {number(float(row["t_end"]))} с'
    if program == "rwlock":
        return f'{count(row["initial_keys"])} начальных ключей, {count(row["operations"])} операций'
    return "Проверка принадлежности без записи CSV"


def time_ticks(upper, lower):
    target = upper / 4
    scale = 10 ** math.floor(math.log10(target))
    step = next(multiplier * scale for multiplier in (1, 2, 2.5, 5, 10)
                if multiplier * scale >= target)
    first = math.floor(lower / step)
    last = math.ceil(upper / step)
    return [step * i for i in range(first, last + 1)]


def mark(draw, point, color, index):
    if index == 0:
        circle(draw, point, 9, color, "white", 2)
    else:
        x, y = point
        draw.rectangle((x - 9, y - 9, x + 9, y + 9), fill=color, outline="white", width=2)


def benchmark_plot(program, workloads, output):
    title, variants, legend = PROGRAM_LABELS[program]
    if len(workloads) != 2 or any(set(series) != set(variants) for series in workloads.values()):
        raise ValueError(f"Ожидаются две нагрузки и варианты {variants} для {program}")
    sample = next(iter(next(iter(workloads.values()))[variants[0]].values()))[2]
    image, draw = canvas(1670, 805, title, benchmark_subtitle(program, sample))

    for index, (text, color) in enumerate(zip(legend, (BLUE, ORANGE))):
        x = 70 + 420 * index
        draw.line((x, 164, x + 47, 164), fill=color, width=4)
        mark(draw, (x + 23, 164), color, index)
        label(draw, (x + 65, 164), text, 30, anchor="lm")

    for panel, series in enumerate(workloads.values()):
        threads = sorted(series[variants[0]])
        if any(set(data) != set(threads) for data in series.values()):
            raise ValueError(f"Несовпадающие числа потоков в серии {program}")
        values = [(avg, std) for data in series.values() for avg, std, _ in data.values()]
        ticks = time_ticks(max(avg + std for avg, std in values),
                           min(0, min(avg - std for avg, std in values)))
        left, right = 155 + 820 * panel, 798 + 820 * panel
        axes = Axes(draw, (left, 292, right, 665), (-0.25, len(threads) - 0.75),
                    (ticks[0], ticks[-1]))
        row = series[variants[0]][threads[0]][2]
        label(draw, (left, 208), panel_title(program, row), 34, bold=True)
        label(draw, (left, 278), "Среднее время, мс", 28, color=MUTED, anchor="lb")
        axes.grid((), ticks)
        for rank, thread_count in enumerate(threads):
            x, _ = axes.at(rank, ticks[0])
            label(draw, (x, axes.bottom + 13), str(thread_count), 29, anchor="mt")
        for index, (variant, color) in enumerate(zip(variants, (BLUE, ORANGE))):
            numbers = [series[variant][thread_count][:2] for thread_count in threads]
            points = [axes.at(rank, avg) for rank, (avg, _) in enumerate(numbers)]
            draw.line(points, fill=color, width=4)
            for rank, ((avg, std), point) in enumerate(zip(numbers, points)):
                x, upper = axes.at(rank, avg + std)
                _, lower = axes.at(rank, avg - std)
                draw.line((x, upper, x, lower), fill=color, width=3)
                draw.line((x - 10, upper, x + 10, upper), fill=color, width=3)
                draw.line((x - 10, lower, x + 10, lower), fill=color, width=3)
                mark(draw, point, color, index)
        axes.axis_labels("Число потоков")
    label(draw, (57, 769), "Вертикальные отрезки показывают ±1 стандартное отклонение.",
          27, color=MUTED)
    save(image, output)


def main():
    parser = argparse.ArgumentParser(description="Построение рисунков для отчёта")
    parser.add_argument("--summary", type=Path, default=ROOT / "results/m3/summary.csv")
    parser.add_argument("--output", type=Path, default=ROOT / "results/figures")
    parser.add_argument("--bin-dir", type=Path, default=ROOT / "bin")
    args = parser.parse_args()
    measurements = read_summary(args.summary)
    args.output.mkdir(parents=True, exist_ok=True)
    bin_dir = args.bin_dir.resolve()
    with TemporaryDirectory(prefix="lab1-figures-") as work:
        mandelbrot_plot(Path(work), bin_dir / "mandelbrot", args.output / "mandelbrot_points.png")
        nbody_plot(Path(work), bin_dir / "nbody", args.output / "nbody_trajectories.png")
    for program in PROGRAM_LABELS:
        benchmark_plot(program, measurements[program], args.output / f"{program}_benchmark.png")


if __name__ == "__main__":
    main()
