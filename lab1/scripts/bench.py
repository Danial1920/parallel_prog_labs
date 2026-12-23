import argparse
import csv
from dataclasses import dataclass
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import random
import re
import shlex
from statistics import mean, median, stdev
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
THREADS = (1, 2, 4, 8)
ORDER_SEED = 42
NBODY_SEED = 1
LIST_INITIAL_SEED = 1
LIST_OPERATIONS_SEED = 2
LIST_RNG_MODULUS = 4_294_967_291
LIST_RNG_MULTIPLIER = 279_470_273
TIMING = re.compile(r"^Elapsed time = (\d+\.\d{9}) seconds$", re.MULTILINE)
CASE_FIELDS = [
    "program", "variant", "workload", "threads", "npoints",
    "nbody_n", "t_end", "dt", "input_file", "initial_keys", "key_space",
    "operations", "member_fraction", "insert_fraction", "delete_fraction",
]
LIST_FIELDS = {
    "member_ops": "member ops",
    "insert_ops": "insert ops",
    "delete_ops": "delete ops",
    "member_hits": "member hits",
    "insert_successes": "insert successes",
    "delete_successes": "delete successes",
    "list_size": "List size",
}
LIST_ATTEMPTS = ("member_ops", "insert_ops", "delete_ops")
LIST_SUCCESSES = ("member_hits", "insert_successes", "delete_successes")


@dataclass
class Case:
    program: str
    variant: str
    workload: str
    threads: int
    settings: dict
    command: list
    stdin: str = ""
    expected_list_stats: dict | None = None

    def fields(self):
        return {
            "program": self.program,
            "variant": self.variant,
            "workload": self.workload,
            "threads": self.threads,
            **self.settings,
        }

    def key(self):
        return self.program, self.variant, self.workload, self.threads


def write_nbody_input(path, count):
    rng = random.Random(NBODY_SEED)
    with path.open("w", encoding="ascii") as stream:
        stream.write(f"{count}\n")
        for i in range(count):
            # Тела находятся в разных ячейках сетки 16×16×ceil(N/256).
            cell = (i % 16, i // 16 % 16, i // 256)
            mass = rng.uniform(1e9, 5e9)
            position = [10 * index + rng.uniform(-1, 1) for index in cell]
            velocity = [rng.uniform(-0.02, 0.02) for _ in range(3)]
            stream.write(" ".join(f"{value:.17g}" for value in (mass, *position, *velocity)))
            stream.write("\n")


def list_random_values(seed):
    while True:
        seed = seed * LIST_RNG_MULTIPLIER % LIST_RNG_MODULUS
        yield seed


def list_reference(initial_keys, key_space, operations, member, insert):
    keys = set()
    initial_values = list_random_values(LIST_INITIAL_SEED)
    for i in range(initial_keys):
        begin = i * key_space // initial_keys
        end = (i + 1) * key_space // initial_keys
        keys.add(begin + next(initial_values) % (end - begin))

    stats = dict.fromkeys(LIST_FIELDS, 0)
    values = list_random_values(LIST_OPERATIONS_SEED)
    insert_limit = member + insert
    for _ in range(operations):
        choice = next(values) / LIST_RNG_MODULUS
        key = next(values) % key_space
        if choice < member:
            stats["member_ops"] += 1
            stats["member_hits"] += key in keys
        elif choice < insert_limit:
            stats["insert_ops"] += 1
            stats["insert_successes"] += key not in keys
            keys.add(key)
        else:
            stats["delete_ops"] += 1
            stats["delete_successes"] += key in keys
            keys.discard(key)
    stats["list_size"] = len(keys)
    return stats


def make_cases(output, smoke):
    inputs = output / "inputs"
    inputs.mkdir()
    cases = []
    for points in ((64, 128) if smoke else (25000, 150000)):
        for threads in THREADS:
            command = ["bin/mandelbrot", str(threads), str(points), "--no-output"]
            cases.append(Case("mandelbrot", "sampling", str(points), threads,
                              {"npoints": points}, command))

    dt = "0.01"
    t_end = "0.02" if smoke else "0.64"
    for count in ((12, 24) if smoke else (512, 1536)):
        path = inputs / f"nbody_{count}.txt"
        write_nbody_input(path, count)
        input_file = os.path.relpath(path, ROOT)
        settings = {"nbody_n": count, "t_end": t_end, "dt": dt, "input_file": input_file}
        for method in ("pairs", "direct"):
            for threads in THREADS:
                command = ["bin/nbody", t_end, input_file, "--threads", str(threads),
                           "--dt", dt, "--method", method, "--no-output"]
                cases.append(Case("nbody", method, str(count), threads, settings, command))

    initial_keys, operations = (20, 200) if smoke else (2048, 50000)
    key_space = 2 * initial_keys
    for workload, member, insert, delete in (
        ("read-heavy", "0.98", "0.01", "0.01"),
        ("mixed", "0.80", "0.10", "0.10"),
    ):
        settings = {"initial_keys": initial_keys, "key_space": key_space, "operations": operations,
                    "member_fraction": member, "insert_fraction": insert,
                    "delete_fraction": delete}
        expected = list_reference(initial_keys, key_space, operations, float(member), float(insert))
        stdin = f"{initial_keys}\n{operations}\n{member}\n{insert}\n"
        for variant, program in (("pthread", "bin/pth_ll_rwl"), ("custom", "bin/pth_ll_my_rwl")):
            for threads in THREADS:
                cases.append(Case("rwlock", variant, workload, threads, settings,
                                  [program, str(threads)], stdin, expected))
    return cases


def colon_fields(text):
    fields = {}
    for line in text.splitlines():
        key, separator, value = line.partition(":")
        if separator and key.strip() and value.strip():
            fields[key.strip()] = value.strip()
    return fields


def hardware_info(path):
    if path:
        hardware = colon_fields(path.read_text(encoding="utf-8"))
        if not hardware:
            raise ValueError(f"{path}: ожидаются строки «имя: значение»")
        return hardware

    if platform.system() == "Darwin":
        command = [
            "sysctl", "machdep.cpu.brand_string", "hw.physicalcpu",
            "hw.logicalcpu", "hw.memsize", "hw.perflevel0.physicalcpu",
            "hw.perflevel1.physicalcpu", "hw.perflevel0.name", "hw.perflevel1.name",
        ]
    else:
        command = ["lscpu"]
    try:
        result = subprocess.run(command, capture_output=True, text=True, timeout=10)
        hardware = colon_fields(result.stdout)
    except (OSError, subprocess.TimeoutExpired):
        hardware = {}
    return hardware or {"logical_cpu_count": os.cpu_count()}


def build(output):
    command = ["make", "-B", "BIN_DIR=bin", "CFLAGS=-O3", "SANITIZE=", "all"]
    log_path = output / "build.log"
    with log_path.open("w", encoding="utf-8") as log:
        log.write(shlex.join(command) + "\n")
        log.flush()
        result = subprocess.run(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT)
    if result.returncode != 0:
        raise RuntimeError(f"Ошибка сборки, подробности в {log_path}")
    compiler = subprocess.check_output(
        ["make", "--no-print-directory", "compiler-info"], cwd=ROOT, text=True,
    )
    return shlex.join(command), compiler.strip()


def list_stats(case, stdout):
    reported = {
        label: int(value)
        for label, value in re.findall(r"^([a-zA-Z ]+) = (\d+)$", stdout, re.MULTILINE)
    }
    if not all(label in reported for label in LIST_FIELDS.values()):
        raise RuntimeError(f"В выводе отсутствуют счётчики списка:\n{stdout}")
    stats = {field: reported[label] for field, label in LIST_FIELDS.items()}
    if (
        f'Inserted {case.settings["initial_keys"]} keys in empty list' not in stdout.splitlines()
        or reported.get("Key space") != case.settings["key_space"]
        or reported.get("Total ops") != case.settings["operations"]
        or any(stats[field] != case.expected_list_stats[field] for field in LIST_ATTEMPTS)
        or any(stats[success] > stats[attempt] for attempt, success in zip(LIST_ATTEMPTS, LIST_SUCCESSES))
        or stats["list_size"]
        != case.settings["initial_keys"] + stats["insert_successes"] - stats["delete_successes"]
        or stats["list_size"] > case.settings["key_space"]
        or (case.threads == 1 and stats != case.expected_list_stats)
    ):
        raise RuntimeError(f"Несогласованные счётчики списка:\n{stdout}")
    return stats


def measure(case):
    result = subprocess.run(
        case.command, cwd=ROOT, input=case.stdin, text=True, capture_output=True,
        timeout=120,
    )
    if result.returncode != 0:
        raise RuntimeError(
            f"{shlex.join(case.command)} завершилась с кодом {result.returncode}\n"
            f"{result.stdout}{result.stderr}"
        )
    timings = TIMING.findall(result.stdout)
    if len(timings) != 1 or float(timings[0]) <= 0:
        raise RuntimeError(f"Некорректное время: {shlex.join(case.command)}\n{result.stdout}")
    stats = list_stats(case, result.stdout) if case.program == "rwlock" else {}
    return timings[0], stats


def run_series(output, cases, warmups, repeats, order_seed):
    raw_fields = CASE_FIELDS + [
        "phase", "repeat", "run_order", "elapsed_seconds", "command", "stdin",
    ] + list(LIST_FIELDS)
    samples = {case.key(): [] for case in cases}
    order_rng = random.Random(order_seed)
    run_order = 0
    with (output / "raw.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=raw_fields)
        writer.writeheader()
        for phase, rounds in (("warmup", warmups), ("measure", repeats)):
            for repeat in range(1, rounds + 1):
                order = cases.copy()
                order_rng.shuffle(order)
                print(f"{phase} {repeat}/{rounds} · {len(order)} запусков", flush=True)
                for case in order:
                    elapsed, stats = measure(case)
                    run_order += 1
                    writer.writerow({
                        **case.fields(), "phase": phase, "repeat": repeat,
                        "run_order": run_order, "elapsed_seconds": elapsed,
                        "command": shlex.join(case.command), "stdin": case.stdin,
                        **stats,
                    })
                    stream.flush()
                    if phase == "measure":
                        samples[case.key()].append(float(elapsed))
    return samples


def write_summary(output, cases, samples):
    summary_fields = CASE_FIELDS + [
        "repetitions", "mean_seconds", "median_seconds", "stdev_seconds", "speedup", "efficiency",
    ]
    with (output / "summary.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.DictWriter(stream, fieldnames=summary_fields)
        writer.writeheader()
        for case in cases:
            times = samples[case.key()]
            average = mean(times)
            base_time = mean(samples[(case.program, case.variant, case.workload, 1)])
            speedup = base_time / average
            writer.writerow({
                **case.fields(), "repetitions": len(times), "mean_seconds": f"{average:.9f}",
                "median_seconds": f"{median(times):.9f}",
                "stdev_seconds": f"{stdev(times):.9f}", "speedup": f"{speedup:.9f}",
                "efficiency": f"{speedup / case.threads:.9f}",
            })


def save_metadata(output, metadata):
    path = output / "metadata.json"
    path.write_text(json.dumps(metadata, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description="Сбор и сводка замеров лабораторной № 1")
    parser.add_argument("--output", type=Path, required=True, help="Новый каталог результатов")
    parser.add_argument("--hardware-file", type=Path, help="Сведения о машине в формате sysctl")
    parser.add_argument("--order-seed", type=int, default=ORDER_SEED,
                        help="Начальное состояние генератора порядка запусков (по умолчанию 42)")
    parser.add_argument("--smoke", action="store_true", help="Короткая проверка сценария")
    args = parser.parse_args()

    output = args.output.resolve()
    warmups, repeats = 1, (2 if args.smoke else 7)
    hardware = hardware_info(args.hardware_file)
    output.mkdir(parents=True)
    metadata = {
        "started_at_utc": datetime.now(timezone.utc).isoformat(),
        "platform": platform.platform(),
        "architecture": platform.machine(),
        "os": platform.mac_ver()[0] or platform.release(),
        "hardware": hardware,
        "hardware_source": args.hardware_file.name if args.hardware_file else "auto",
        "python": platform.python_version(),
        "working_directory": "lab1/",
        "warmups": warmups,
        "repetitions": repeats,
        "threads": THREADS,
        "smoke": args.smoke,
        "order_seed": args.order_seed,
        "nbody_input_seed": NBODY_SEED,
        "rwlock_initial_seed": LIST_INITIAL_SEED,
        "rwlock_operations_seed": LIST_OPERATIONS_SEED,
        "rwlock_key_space": "Ключи в [0, key_space), один начальный ключ в каждом равном по возможности интервале",
        "timer": "GET_TIME (gettimeofday), перед первым pthread_create и после последнего pthread_join",
        "csv_output_during_measurement": False,
    }
    command, compiler = build(output)
    metadata.update(build_command=command, compiler=compiler)
    save_metadata(output, metadata)

    cases = make_cases(output, args.smoke)
    samples = run_series(output, cases, warmups, repeats, args.order_seed)
    write_summary(output, cases, samples)
    metadata["finished_at_utc"] = datetime.now(timezone.utc).isoformat()
    save_metadata(output, metadata)
    print(output)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
