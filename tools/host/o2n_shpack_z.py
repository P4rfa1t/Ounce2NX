"""Compatibility entry point for the upstream deflate shader-pack CLI."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from o2n_shpack import *  # noqa: F403,E402
from o2n_shpack import main as _main, old_dfdy_count_z as old_dfdy_count
from o2n_shpack import write_deflate_part as write_part


def main():
    _main(mode=DEFLATE)


if __name__ == "__main__":
    main()
