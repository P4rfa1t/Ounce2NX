"""Update an existing P3R optimization PAK, retaining its other settings."""

import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "host"))
import o2n_ue_config as config


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--ue-aes-key-file", type=Path)
    args = parser.parse_args()
    member = "xrd777/Platforms/Sage/Config/SageDeviceProfiles.ini"
    values = {
        "r.CapsuleShadowsFullResolution": "0",
        "r.TranslucencyLightingVolumeDim": "24",
        "r.StaticMeshLODDistanceScale": "1.15",
    }
    profiles = {name + " DeviceProfile": values for name in ("Sage", "SageConsole", "SageHandheld")}
    # patch() emits only requested members. Include untouched engine settings too.
    _, entries = config.read_pak(args.source, None, args.ue_aes_key_file)
    changes = {path: {} for path in entries}
    changes[member] = profiles
    config.patch(args.source, args.output, changes, args.ue_aes_key_file)


if __name__ == "__main__":
    main()
