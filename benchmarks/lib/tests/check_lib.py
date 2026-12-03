"""Reads bench_lib_info from built libraries and checks what the plan says about each tag.

Usage: python3 -I check_lib.py LIB...
The expected values are looked up by the library name (v1.0.0, v2.2.1, main-labels, status-feed, ...).
Names that are not known (patches) only get the checks that hold for every library.
"""
import ctypes
import re
import sys

ABI = 1
CAP_OWNERS, CAP_DEPTH, CAP_WINDOW, CAP_LABELS = 1, 2, 4, 8
MILLION = 1_000_000
NO_LIMIT = 2**64 - 1

API_BY_TAG = {
    "v1.0.0": "1",
    "v2.0.0": "2",
    "v2.1.0": "2",
    "v2.2.0": "2",
    "v2.2.1": "2",
    "v2.3.0": "3",
    "v2.3.1": "3",
    "main": "4",
    "main-labels": "4",
    "main-feed": "4",
    "status": "4",
    "status-feed": "4",
}

LIMITED_BAND = {"v2.2.0", "v2.2.1"}


class Info(ctypes.Structure):
    _fields_ = [
        ("abi", ctypes.c_uint32),
        ("name", ctypes.c_char_p),
        ("commit", ctypes.c_char_p),
        ("api", ctypes.c_char_p),
        ("flags", ctypes.c_char_p),
        ("caps", ctypes.c_uint32),
        ("max_band_prices", ctypes.c_uint64),
        ("max_window", ctypes.c_uint32),
    ]


def read_info(path):
    lib = ctypes.CDLL(path)
    lib.bench_lib_info.restype = ctypes.POINTER(Info)
    return lib.bench_lib_info().contents


def check(path):
    """Returns the list of problems of one library, empty when it is fine."""
    info = read_info(path)
    problems = []

    name = info.name.decode()
    api = info.api.decode()
    caps = info.caps

    if info.abi != ABI:
        problems.append(f"abi is {info.abi}, expected {ABI}")
    if not re.search(re.escape(name), path):
        problems.append(f"name {name} does not appear in the file name")
    if not info.commit:
        problems.append("commit is empty")

    if name in API_BY_TAG:
        if api != API_BY_TAG[name]:
            problems.append(f"api is {api}, expected {API_BY_TAG[name]}")

        want_band = MILLION if name in LIMITED_BAND else NO_LIMIT
        if info.max_band_prices != want_band:
            problems.append(f"max_band_prices is {info.max_band_prices}, expected {want_band}")

        if bool(caps & CAP_DEPTH) != (name != "v1.0.0"):
            problems.append("depth capability is wrong")
        if bool(caps & CAP_OWNERS) != (name != "v1.0.0"):
            problems.append("owners capability is wrong")
        if bool(caps & CAP_WINDOW) != (api in ("3", "4")):
            problems.append("window capability is wrong")
        if bool(caps & CAP_LABELS) != (name == "main-labels"):
            problems.append("labels capability is wrong")
        if name.endswith("-feed") != ("feed" in info.flags.decode().split()):
            problems.append("feed flag is wrong")
        if info.max_window != (262144 if api in ("3", "4") else 0):
            problems.append(f"max_window is {info.max_window}")

    return problems


def main(paths):
    failed = False
    for path in paths:
        info = read_info(path)
        problems = check(path)
        status = "ok" if not problems else "FAILED"
        print(f"{status}: {info.name.decode()} abi={info.abi} api={info.api.decode()} caps={info.caps} "
              f"max_band_prices={info.max_band_prices} max_window={info.max_window} "
              f"commit={info.commit.decode()} flags='{info.flags.decode()}'")
        for problem in problems:
            print(f"  {problem}")
        failed = failed or bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("Usage: check_lib.py LIB...")
    sys.exit(main(sys.argv[1:]))
