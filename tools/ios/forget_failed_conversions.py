#!/usr/bin/env python3
import sys
from pathlib import Path

from localize_mesh_outputs import apply

EDITS = {
    "MoltenVKShaderConverter/MoltenVKShaderConverter/SPIRVToMSLConverter.cpp": (
        ("""		string errMsg("SPIR-V to MSL conversion error: ");
""", """		wasConverted = false;
		string errMsg("SPIR-V to MSL conversion error: ");
"""),
    ),
    "MoltenVK/MoltenVK/GPUObjects/MVKPipeline.mm": (
        ("""					reader(compressedMSL);
""", """					reader(compressedMSL);
					if (compressedMSL._uncompressedSize == 0) { break; }
"""),
    ),
}


def main(arguments):
    if len(arguments) != 1:
        print("usage: forget_failed_conversions.py <MoltenVK directory>", file=sys.stderr)
        return 2
    root = Path(arguments[0])
    try:
        changed = {root / name: apply((root / name).read_text(encoding="utf-8"), edits, name) for name, edits in EDITS.items()}
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    for path, text in changed.items():
        path.write_text(text, encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
