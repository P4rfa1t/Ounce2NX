"""Compatibility entry point for the legacy LZ4 shader-pack compressor."""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from o2n_shpack import HEADER, INDEX, SIZE, MAX_ENTRY, entries, payload
from o2n_shpack import compress_lz4 as compress, lz4_main as main


if __name__ == "__main__":
    main()
