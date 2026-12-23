import csv
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BINARY = (Path(os.environ.get("LAB1_BIN_DIR", ROOT / "bin")) / "nbody").resolve()
G = 6.67430e-11
TOTAL_MASS = 3e10
INITIAL_DISTANCE = 2.0
PERIOD = math.tau * math.sqrt(INITIAL_DISTANCE**3 / (G * TOTAL_MASS))


def main():
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(("dt", "t_end", "distance", "absolute_error"))
    with tempfile.TemporaryDirectory() as work:
        for dt in (0.01, 0.005, 0.0025, 0.001):
            subprocess.run(
                [
                    BINARY, str(PERIOD), HERE / "circular_pair.txt",
                    "--threads", "2", "--dt", str(dt), "--method", "pairs",
                ],
                cwd=work,
                stdout=subprocess.DEVNULL,
                check=True,
                timeout=30,
            )
            with (Path(work) / "nbody.csv").open(newline="") as stream:
                reader = csv.reader(stream)
                next(reader)
                for row in reader:
                    time, x1, y1, x2, y2 = map(float, row)
            distance = math.hypot(x1 - x2, y1 - y2)
            writer.writerow((dt, time, distance, abs(distance - INITIAL_DISTANCE)))


if __name__ == "__main__":
    main()
