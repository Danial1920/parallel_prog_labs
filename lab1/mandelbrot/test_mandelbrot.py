import csv
from fractions import Fraction
from math import isqrt
import os
from pathlib import Path
import re
import resource
import subprocess
from tempfile import TemporaryDirectory


ROOT = Path(__file__).resolve().parents[1]
BINS = Path(os.environ.get("LAB1_BIN_DIR", ROOT / "bin")).resolve()
PROGRAM = BINS / "mandelbrot"
TIMING = re.compile(r"^Elapsed time = \d+\.\d{9} seconds$", re.MULTILINE)


def run(workdir, *args, file_limit=None):
    def limit_file_size():
        resource.setrlimit(resource.RLIMIT_FSIZE, (file_limit, file_limit))

    return subprocess.run(
        [PROGRAM, *map(str, args)], cwd=workdir, capture_output=True,
        text=True, timeout=15,
        preexec_fn=limit_file_size if file_limit is not None else None,
    )


def proof(x, y):
    u = x - Fraction(1, 4)
    q = u*u + y*y
    if q * (q + u) <= y*y / 4 or (x + 1)**2 + y*y <= Fraction(1, 16):
        return "analytical"

    # Независимая проверка. Закругляем центры к ближайшему узлу сетки
    # 2^-80 и ищем точное повторение круга, содержащего орбиту.
    scale = 1 << 80
    c, d = int(x * scale), int(y * scale)
    a = b = radius = 0
    visited = set()
    for _ in range(10001):
        squared = a*a + b*b
        if radius >= 2 * scale or squared >= (2 * scale - radius)**2:
            break
        disk = (a, b, radius)
        if disk in visited:
            return "cycle"
        visited.add(disk)
        bound = 2 * (isqrt(squared) + 1) + radius
        radius = (bound * radius + scale - 1) // scale + 1
        a, b = c + (a*a - b*b + scale//2) // scale, d + (2*a*b + scale//2) // scale
    raise AssertionError((x, y))


def verify_points(workdir, threads, count):
    result = run(workdir, threads, count)
    assert result.returncode == 0, result.stderr
    assert TIMING.search(result.stdout), result.stdout
    path = workdir / "mandelbrot.csv"
    with path.open(newline="") as stream:
        rows = list(csv.reader(stream))
    assert rows[0] == ["x", "y"], rows[0]
    assert len(rows[1:]) == count, (threads, count, len(rows) - 1)

    cycles = 0
    for x_text, y_text in rows[1:]:
        x, y = Fraction(x_text), Fraction(y_text)
        assert -2 <= x < 0.5 and -1.25 <= y < 1.25, (x, y)
        assert all((1 << 30) % value.denominator == 0 for value in (x, y)), (x, y)
        cycles += proof(x, y) == "cycle"
        c = complex(x, y)
        z = 0j
        for _ in range(1000):
            z = z * z + c
            assert abs(z) < 2, (x, y)
    if count >= 1024:
        assert cycles > 0
    return path.read_bytes()


def verify_failed_output(workdir):
    csv_path = workdir / "mandelbrot.csv"
    previous = b"\x00previous result\n"
    csv_path.write_bytes(previous)
    for cap, points in [(12, 10), (4096, 1024)]:
        result = run(workdir, 2, points, file_limit=cap)
        assert result.returncode == 1 and result.stderr, result
        assert csv_path.read_bytes() == previous
        assert list(workdir.iterdir()) == [csv_path]
    csv_path.unlink()
    result = run(workdir, 1, 10, file_limit=12)
    assert result.returncode == 1 and result.stderr, result
    assert not list(workdir.iterdir())

    target = workdir / "other.txt"
    csv_path.symlink_to(target)
    result = run(workdir, 1, 1)
    assert result.returncode == 1 and result.stderr, result
    assert csv_path.readlink() == target and not target.exists()
    target.write_bytes(previous)
    result = run(workdir, 1, 1)
    assert result.returncode == 1 and result.stderr, result
    assert csv_path.readlink() == target and target.read_bytes() == previous
    csv_path.unlink()
    target.unlink()

    os.mkfifo(csv_path)
    result = run(workdir, 1, 1)
    assert result.returncode == 1 and result.stderr, result
    assert csv_path.is_fifo()
    csv_path.unlink()

    csv_path.mkdir()
    result = run(workdir, 1, 1)
    assert result.returncode == 1 and result.stderr, result
    assert csv_path.is_dir()
    csv_path.rmdir()


def main():
    subprocess.run([BINS / "test_mandelbrot_points"], check=True, timeout=15)
    with TemporaryDirectory() as temporary:
        workdir = Path(temporary)
        for threads, count in [(1, 1), (3, 10), (8, 3)]:
            verify_points(workdir, threads, count)

        reference = verify_points(workdir, 1, 141)
        for threads in (1, 2, 3, 4, 8):
            assert verify_points(workdir, threads, 141) == reference, threads
        verify_points(workdir, 4, 2048)

        csv_path = workdir / "mandelbrot.csv"
        csv_path.unlink()
        result = run(workdir, 4, 100, "--no-output")
        assert result.returncode == 0 and TIMING.search(result.stdout), result
        assert not csv_path.exists()

        for args in [
            (), (1,), (0, 1), (1, 0), (-1, 1), (1, -1), ("3foo", 1),
            (1, "1.5"), (1, 10**30), (10**30, 1), (1, 1, "--unknown"),
            (1, 1, "--no-output", "extra"),
        ]:
            result = run(workdir, *args)
            assert result.returncode != 0 and result.stderr, (args, result)
            assert not csv_path.exists()

        verify_failed_output(workdir)
    print("Тесты Мандельброта пройдены")


if __name__ == "__main__":
    main()
