# SPDX-License-Identifier: MIT
"""Makes limitlessNX's network pack from the user's own Lossless.dll: reads
its frame generation shader modules, extracts the network's weights, bakes
them into limitlessNX's own kernels and compiles those with uam. See
tools/lsfg_convert.py."""
