import csv
from decimal import Decimal
import math
import os
from pathlib import Path
import resource
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
BINARY = (Path(os.environ.get("LAB1_BIN_DIR", ROOT / "bin")) / "nbody").resolve()
G = 6.67430e-11

ONE_BODY = "1\n2 0.12345678901234566 -4 5 1.5 -2 0.4\n"
FIVE_BODIES = """5
2e10 -1 0 0 0 -0.3 0.1
3e10 1 0 0.5 0 0.2 0
4e10 0 2 -1 -0.1 0 0.1
5e10 0 -3 0.25 0.1 0 0
1e10 3 2 0 0.2 0.1 -0.05
"""


class NBodyTest(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.cwd = Path(work.name)
        self.input = self.cwd / "bodies.txt"
        self.output = self.cwd / "nbody.csv"

    def run_program(self, *args, **kwargs):
        return subprocess.run(
            [str(BINARY), *map(str, args)],
            cwd=self.cwd,
            capture_output=True,
            text=True,
            timeout=10,
            **kwargs,
        )

    def trajectory(self, bodies, end, *args):
        self.input.write_text(bodies)
        result = self.run_program(end, self.input, *args)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertRegex(result.stdout, r"^Elapsed time = \d+\.\d{9} seconds\n$")
        self.assertEqual(result.stderr, "")
        with self.output.open(newline="") as stream:
            reader = csv.reader(stream)
            header = next(reader)
            count = int(bodies.splitlines()[0])
            expected = ["t"] + [f"{axis}{i}" for i in range(1, count + 1) for axis in "xy"]
            self.assertEqual(header, expected)
            rows = []
            for row in reader:
                self.assertEqual(len(row), len(header))
                values = [float(value) for value in row]
                self.assertTrue(all(map(math.isfinite, values)))
                rows.append(values)
        self.assertEqual(rows[0][0], 0.0)
        self.assertEqual(rows[-1][0], float(end))
        self.assertTrue(all(a[0] < b[0] for a, b in zip(rows, rows[1:])))
        return rows

    def assert_close(self, actual, expected, tolerance=2e-12):
        self.assertTrue(
            math.isclose(actual, expected, rel_tol=tolerance, abs_tol=tolerance),
            f"{actual:.17g} != {expected:.17g}",
        )

    def test_default_arguments(self):
        rows = self.trajectory(ONE_BODY, "0.025")
        self.assertEqual([row[0] for row in rows], [0.0, 0.01, 0.02, 0.025])
        self.assertEqual(rows[0][1], 0.12345678901234566)

    def test_uniform_motion_with_short_final_step_and_extra_threads(self):
        for method in ("pairs", "direct"):
            with self.subTest(method=method):
                rows = self.trajectory(
                    ONE_BODY, "0.23", "--threads", 4, "--dt", "0.1", "--method", method
                )
                self.assertEqual([row[0] for row in rows], [0.0, 0.1, 0.2, 0.23])
                for t, x, y in rows:
                    self.assert_close(x, 0.12345678901234566 + 1.5 * t)
                    self.assert_close(y, -4.0 - 2.0 * t)

    def test_exact_multiples_have_no_extra_row(self):
        # У произведения 3 * dt бывают округления в обе стороны от конца.
        for end, dt in (("0.3", "0.1"), ("0.027", "0.009")):
            with self.subTest(end=end, dt=dt):
                rows = self.trajectory(ONE_BODY, end, "--threads", 3, "--dt", dt)
                self.assertEqual(len(rows), 4)

    def test_adjacent_end_times_use_the_physical_time_of_the_frame(self):
        scale = 2**52
        bodies = f"1\n1 {-scale} 0 0 {scale} 0 0\n"
        for method in ("pairs", "direct"):
            for threads in (1, 4):
                for end, count, position in (
                    (math.nextafter(1.0, 0.0), 2, -0.5),
                    (1.0, 2, 0),
                    (math.nextafter(1.0, math.inf), 3, 1),
                    (1.0000000000000004, 3, 2),
                ):
                    with self.subTest(method=method, threads=threads, end=end):
                        rows = self.trajectory(
                            bodies, end, "--dt", 1, "--threads", threads, "--method", method
                        )
                        self.assertEqual(len(rows), count)
                        self.assertEqual(rows[-1][1], position)

    def test_adjacent_values_of_decimal_multiple(self):
        for end, count in (
            (math.nextafter(0.027, 0.0), 4),
            (0.027, 4),
            (math.nextafter(0.027, math.inf), 5),
        ):
            with self.subTest(end=end):
                rows = self.trajectory(ONE_BODY, end, "--dt", "0.009")
                self.assertEqual(len(rows), count)
                self.assert_close(rows[-1][1], 0.12345678901234566 + 1.5 * end)

    def test_zero_time_and_step_larger_than_interval(self):
        self.assertEqual(len(self.trajectory(ONE_BODY, 0, "--threads", 3)), 1)
        rows = self.trajectory(ONE_BODY, 0.005, "--threads", 3)
        self.assertEqual(len(rows), 2)
        self.assert_close(rows[-1][1], 0.12345678901234566 + 1.5 * 0.005)

    def test_two_unequal_masses_in_three_dimensions(self):
        masses = (2e11, 5e11)
        positions = ((1.0, -2.0), (4.0, 2.0))
        velocities = ((0.4, -0.3), (-0.1, 0.5))
        first_h, final_h = 0.1, 0.05
        for method in ("pairs", "direct"):
            with self.subTest(method=method):
                final = {}
                for depth in (0, 12):
                    bodies = f"2\n2e11 1 -2 0 0.4 -0.3 0.2\n5e11 4 2 {depth} -0.1 0.5 0.1\n"
                    rows = self.trajectory(
                        bodies, 0.15, "--threads", 3, "--dt", first_h, "--method", method
                    )
                    self.assertEqual(len(rows), 3)
                    radius = math.hypot(3.0, 4.0, depth)
                    for i in range(2):
                        for k in range(2):
                            x, v = positions[i][k], velocities[i][k]
                            delta = positions[1 - i][k] - x
                            acceleration = G * masses[1 - i] * delta / radius**3
                            column = 1 + 2 * i + k
                            # Координата на первом шаге использует начальную скорость.
                            self.assert_close(rows[1][column], x + first_h * v)
                            self.assert_close(
                                rows[2][column], x + first_h * v + final_h * (v + first_h * acceleration)
                            )
                    final[depth] = rows[2][1]
                self.assertGreater(final[0], final[12])

    def test_methods_agree_across_thread_counts(self):
        baseline = self.trajectory(
            FIVE_BODIES, "0.25", "--dt", "0.004", "--method", "direct"
        )
        # Перегруппировка ненулевых сил меняет округление в double.
        for method in ("pairs", "direct"):
            for threads in (1, 2, 3, 8):
                with self.subTest(method=method, threads=threads):
                    rows = self.trajectory(
                        FIVE_BODIES, "0.25", "--dt", "0.004", "--threads", threads, "--method", method
                    )
                    self.assertEqual(len(rows), len(baseline))
                    for actual, expected in zip(rows, baseline):
                        self.assertEqual(actual[0], expected[0])
                        for x, y in zip(actual[1:], expected[1:]):
                            self.assert_close(x, y)

    def test_no_output(self):
        self.input.write_text(ONE_BODY)
        args = (0.03, self.input, "--threads", 4, "--no-output")
        result = self.run_program(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertRegex(result.stdout, r"^Elapsed time = \d+\.\d{9} seconds\n$")
        self.assertFalse(self.output.exists())
        self.output.write_text("existing output\n")
        result = self.run_program(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.output.read_text(), "existing output\n")

    def test_singularity_releases_all_threads(self):
        initially = "2\n1 0 0 0 1 0 0\n1 0 0 0 -1 0 0\n"
        during_step = "2\n1 -0.5 0 0 1 0 0\n1 0.5 0 0 -1 0 0\n"
        for method in ("pairs", "direct"):
            for bodies, end in ((initially, 0), (initially, 1), (during_step, 0.5), (during_step, 1)):
                for flags in ((), ("--no-output",)):
                    with self.subTest(method=method, bodies=bodies, end=end, flags=flags):
                        self.input.write_text(bodies)
                        self.output.write_bytes(b"old trajectory\n")
                        result = self.run_program(
                            end, self.input, "--dt", 0.5, "--threads", 6, "--method", method, *flags
                        )
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn("сингулярность", result.stderr)
                        self.assertEqual(self.output.read_bytes(), b"old trajectory\n")
                        self.assertFalse(list(self.cwd.glob("nbody.csv.*")))

    def test_extreme_masses_distances_and_steps_in_both_body_orders(self):
        for m1, m2, radius, dt in (
            ("1e-200", "1e-200", "1", "1e105"),
            ("1e200", "1e200", "1", "1"),
            ("1e-200", "1e303", "1e-6", "1e-156"),
            ("1e200", "1e200", "1e160", "1e145"),
            ("1e-300", "1e-300", "1e-170", "1e-100"),
        ):
            r, h = Decimal(radius), Decimal(dt)
            coefficient = Decimal("6.67430e-11") * h**2 / r**2
            expected = (float(coefficient * Decimal(m2)), float(r - coefficient * Decimal(m1)))
            bodies = [f"{m1} 0 0 0 0 0 0\n", f"{m2} {radius} 0 0 0 0 0\n"]
            for method in ("pairs", "direct"):
                for reversed_order in (False, True):
                    with self.subTest(masses=(m1, m2), radius=radius, method=method,
                                      reversed_order=reversed_order):
                        order = slice(None, None, -1 if reversed_order else 1)
                        rows = self.trajectory(
                            "2\n" + "".join(bodies[order]), str(2 * h), "--dt", dt,
                            "--threads", 3, "--method", method,
                        )
                        self.assertEqual(len(rows), 3)
                        for x, reference in zip(rows[-1][1::2], expected[order]):
                            self.assertTrue(
                                math.isclose(x, reference, rel_tol=2e-14, abs_tol=0.0),
                                (x, reference),
                            )

    def test_unrepresentable_coordinate_difference_preserves_csv(self):
        self.input.write_text("2\n1 -1e308 0 0 0 0 0\n1 1e308 0 0 0 0 0\n")
        for method in ("pairs", "direct"):
            with self.subTest(method=method):
                self.output.write_bytes(b"old trajectory\n")
                result = self.run_program(1, self.input, "--dt", 1, "--method", method)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Разность координат", result.stderr)
                self.assertEqual(self.output.read_bytes(), b"old trajectory\n")
                self.assertFalse(list(self.cwd.glob("nbody.csv.*")))

    def test_input_aliases_are_preserved(self):
        self.input.write_text(ONE_BODY)
        for alias in ("same", "hardlink", "symlink"):
            with self.subTest(alias=alias):
                if alias == "same":
                    self.output.write_text(ONE_BODY)
                    source = self.output
                elif alias == "hardlink":
                    os.link(self.input, self.output)
                    source = self.input
                else:
                    self.output.symlink_to(self.input)
                    source = self.input
                result = self.run_program(0.1, source)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("файлы совпадают", result.stderr)
                self.assertEqual(source.read_text(), ONE_BODY)
                self.assertEqual(self.output.read_text(), ONE_BODY)
                result = self.run_program(0.1, source, "--no-output")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(self.output.read_text(), ONE_BODY)
                self.output.unlink()

    def test_file_size_limit_preserves_csv_and_cleans_up_temporary_file(self):
        def restrict_file_size():
            resource.setrlimit(resource.RLIMIT_FSIZE, (24, 24))

        self.input.write_text(ONE_BODY)
        for end in (0, 5):
            for method in ("pairs", "direct"):
                with self.subTest(end=end, method=method):
                    self.output.write_bytes(b"old trajectory\n")
                    result = self.run_program(
                        end, self.input, "--threads", 4, "--method", method,
                        preexec_fn=restrict_file_size,
                    )
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn("nbody.csv", result.stderr)
                    self.assertEqual(self.output.read_bytes(), b"old trajectory\n")
                    self.assertFalse(list(self.cwd.glob("nbody.csv.*")))

    def test_invalid_cli_and_unrepresentable_time_step(self):
        self.input.write_text(ONE_BODY)
        cases = [
            (), (1,), (-1, self.input), ("nan", self.input), ("inf", self.input),
            (1, self.cwd / "missing.txt"),
            (1, self.input, "--threads"), (1, self.input, "--threads", 0),
            (1, self.input, "--threads", -1), (1, self.input, "--threads", "1.5"),
            (1, self.input, "--threads", "99999999999999999999999"),
            (1, self.input, "--dt", "inf"), (1, self.input, "--dt", 0),
            (1, self.input, "--dt", -0.1), (1, self.input, "--dt", 1e-20),
            (1, self.input, "--method", "unknown"), (1, self.input, "--unknown", 1),
        ]
        for args in cases:
            with self.subTest(args=args):
                result = self.run_program(*args)
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(result.stderr)
                self.assertFalse(self.output.exists())

    def test_invalid_input_rows(self):
        cases = [
            "", "0\n", "-1\n", "1 2\n", "2\n1 0 0 0 0 0 0\n",
            "1\n1 0 0 0 0 0 0\n1 0 0 0 0 0 0\n", "1\n1 0 0 0 0 0\n",
            "1\n1 0 0 0 0 0 0 0\n", "1\n1+0 0 0 0 0 0\n",
            "1\n1 0 0 0 0 0 0\0junk\n", "1\n0 0 0 0 0 0 0\n",
            "1\n-1 0 0 0 0 0 0\n", "1\n1 nan 0 0 0 0 0\n",
        ]
        for body_input in cases:
            with self.subTest(body_input=body_input):
                self.input.write_text(body_input)
                result = self.run_program(1, self.input)
                self.assertNotEqual(result.returncode, 0)
                self.assertTrue(result.stderr)
                self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
