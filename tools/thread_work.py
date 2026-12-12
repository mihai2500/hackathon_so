"""Fixed work for bench.py, independent of observer measurements."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import sys


def compute(_):
    return hashlib.pbkdf2_hmac("sha256", b"demo", b"fixed", 50000)


if __name__ == "__main__":
    with ThreadPoolExecutor(max_workers=int(sys.argv[1])) as pool:
        list(pool.map(compute, range(16)))
