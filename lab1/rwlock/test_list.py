import os
from pathlib import Path
import re
import subprocess
import unittest


ROOT = Path(__file__).resolve().parents[1]
BIN = Path(os.environ.get("LAB1_BIN_DIR", ROOT / "bin")).resolve()
PROGRAMS = ("pth_ll_rwl", "pth_ll_my_rwl")
TIMEOUT = 20
MODULUS = 4_294_967_291
MAX_KEY = 100_000_000
KINDS = ("member", "insert", "delete")
SUCCESS_FIELDS = ("member hits", "insert successes", "delete successes")


def random_values(seed):
    while True:
        seed = seed * 279_470_273 % MODULUS
        yield seed


def key_space(size):
    return min(MAX_KEY, max(32, 2 * size))


def initial_set(size):
    values = random_values(1)
    if size == 0:
        return set()
    bounds = [i * key_space(size) // size for i in range(size + 1)]
    return {
        low + next(values) % (high - low)
        for low, high in zip(bounds, bounds[1:])
    }


def planned_operations(count, search, insert, key_limit):
    values = random_values(2)
    plan = []
    for _ in range(count):
        choice = next(values) / MODULUS
        kind = "delete"
        if choice < search:
            kind = "member"
        elif choice < search + insert:
            kind = "insert"
        plan.append((kind, next(values) % key_limit))
    return plan


def replay(plan, initial):
    keys = initial.copy()
    successes = dict.fromkeys(KINDS, 0)
    for kind, key in plan:
        present = key in keys
        if kind == "member":
            successes[kind] += present
        elif kind == "insert":
            successes[kind] += not present
            keys.add(key)
        else:
            successes[kind] += present
            keys.discard(key)
    return tuple(successes[kind] for kind in KINDS), len(keys)


def run(program, *args, data=None):
    return subprocess.run(
        [str(BIN / program), *(str(arg) for arg in args)],
        input=data, capture_output=True, text=True, timeout=TIMEOUT,
    )


class ListTests(unittest.TestCase):
    def check_run(self, program, threads, initial, count, search, insert):
        result = run(program, threads, data=f"{initial}\n{count}\n{search}\n{insert}\n")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertRegex(result.stdout, r"(?m)^Elapsed time = -?\d+\.\d{9} seconds$")
        fields = {
            label: int(value)
            for label, value in re.findall(r"(?m)^([a-zA-Z ]+) = (\d+)$", result.stdout)
        }
        keys = initial_set(initial)
        plan = planned_operations(count, search, insert, key_space(initial))
        self.assertEqual(len(keys), initial)
        self.assertIn(f"Inserted {initial} keys in empty list\n", result.stdout)
        self.assertEqual(fields["Key space"], key_space(initial))
        self.assertEqual(fields["Total ops"], count)
        self.assertEqual(sum(fields[f"{kind} ops"] for kind in KINDS), count)
        for kind in KINDS:
            self.assertEqual(fields[f"{kind} ops"], sum(op == kind for op, _ in plan))
        for label, kind in zip(SUCCESS_FIELDS, KINDS):
            self.assertLessEqual(fields[label], fields[f"{kind} ops"])
        self.assertEqual(
            fields["List size"], len(keys) + fields["insert successes"] - fields["delete successes"]
        )
        self.assertLessEqual(fields["List size"], key_space(initial))
        if threads == 1:
            expected_successes, expected_size = replay(plan, keys)
            self.assertEqual(tuple(fields[label] for label in SUCCESS_FIELDS), expected_successes)
            self.assertEqual(fields["List size"], expected_size)
        return fields

    def test_lock_protocol(self):
        result = run("test_rwlock")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertIn("waiter wakeups: OK", result.stdout)

    def test_partition_and_mixed_workload(self):
        cases = [
            (3, 5, 10, 0.6, 0.3),
            (8, 5, 3, 0.6, 0.3),
            (4, 0, 0, 0.0, 0.0),
            (1, 0, 200, 0.25, 0.4),
            (1, 200, 12_000, 0.6, 0.2),
            (3, 200, 12_000, 0.6, 0.2),
            (8, 200, 12_000, 0.6, 0.2),
        ]
        for program in PROGRAMS:
            for case in cases:
                with self.subTest(program=program, case=case):
                    self.check_run(program, *case)

    def test_successful_search_delete_and_duplicate_insert(self):
        initial = 50
        count = 1_000
        keys = initial_set(initial)
        plan = planned_operations(count, 1.0, 0.0, key_space(initial))
        operation_keys = {key for _, key in plan}
        overlap = keys & operation_keys
        self.assertTrue(overlap)
        self.assertTrue(operation_keys - keys)
        expected_hits = sum(key in keys for _, key in plan)
        for program in PROGRAMS:
            with self.subTest(program=program):
                reads = self.check_run(program, 3, initial, count, 1.0, 0.0)
                self.assertEqual(reads["member hits"], expected_hits)
                self.assertEqual(reads["List size"], len(keys))
                inserts = self.check_run(program, 3, initial, count, 0.0, 1.0)
                self.assertEqual(inserts["insert successes"], len(operation_keys - keys))
                self.assertEqual(inserts["List size"], len(keys | operation_keys))
                deletes = self.check_run(program, 3, initial, count, 0.0, 0.0)
                self.assertEqual(deletes["delete successes"], len(overlap))
                self.assertEqual(deletes["List size"], len(keys - operation_keys))

    def test_exact_initial_size(self):
        for program in PROGRAMS:
            for initial in (0, 1, 7, 16, 17, 2048, 65_537):
                with self.subTest(program=program, initial=initial):
                    self.check_run(program, 1, initial, 0, 1.0, 0.0)

    def test_benchmark_workloads(self):
        initial = 2048
        count = 50_000
        for program in PROGRAMS:
            for threads, search, insert in ((1, 0.98, 0.01), (4, 0.80, 0.10)):
                with self.subTest(program=program, threads=threads, search=search):
                    fields = self.check_run(program, threads, initial, count, search, insert)
                    for kind, label in zip(KINDS, SUCCESS_FIELDS):
                        success_rate = fields[label] / fields[f"{kind} ops"]
                        self.assertGreater(success_rate, 0.35)
                        self.assertLess(success_rate, 0.65)
                    self.assertLess(abs(fields["List size"] - initial), initial * 0.1)

    def test_invalid_input(self):
        cases = [
            ("0", "0 0 1 0"),
            ("-2", "0 0 1 0"),
            ("2x", "0 0 1 0"),
            ("999999999999999999999", "0 0 1 0"),
            (1, ""),
            (1, "-1 2 0 0"),
            (1, "100000001 2 0 0"),
            (1, "0 999999999999999999999 0 0"),
            (1, "0 -1 0 0"),
            (1, "0 2 NaN 0"),
            (1, "0 2 0 inf"),
            (1, "0 2 0.8 0.3"),
            (1, "0 2 0 0.3junk"),
        ]
        for program in PROGRAMS:
            for threads, data in cases:
                with self.subTest(program=program, threads=threads, data=data):
                    result = run(program, threads, data=data)
                    self.assertGreater(result.returncode, 0)
                    self.assertTrue(result.stderr)
                    self.assertNotIn("Elapsed time", result.stdout)


if __name__ == "__main__":
    unittest.main()
