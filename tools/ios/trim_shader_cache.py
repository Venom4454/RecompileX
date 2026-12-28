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
					if (compressedMSL._algorithm == MVK_CONFIG_COMPRESSION_ALGORITHM_NONE && getMVKConfig().shaderSourceCompressionAlgorithm != MVK_CONFIG_COMPRESSION_ALGORITHM_NONE) {
						@autoreleasepool {
							std::string plainMSL;
							compressedMSL.decompress(plainMSL);
							compressedMSL.compress(plainMSL, getMVKConfig().shaderSourceCompressionAlgorithm);
						}
					}
"""),
    ),
    "MoltenVK/MoltenVK/GPUObjects/MVKShaderModule.h": (
        ("""	void decompressMSL(std::string& msl);
""", """	void decompressMSL(std::string& msl);
	void compileStoredLibrary();
"""),
        ("""	id<MTLLibrary> _mtlLibrary;
	MVKCompressor<std::string> _compressedMSL;
""", """	id<MTLLibrary> _mtlLibrary = nil;
	std::mutex _storedLibraryLock;
	bool _isStoredLibrary = false;
	MVKCompressor<std::string> _compressedMSL;
"""),
    ),
    "MoltenVK/MoltenVK/GPUObjects/MVKShaderModule.mm": (
        ("""	if ( !_mtlLibrary ) { return MVKMTLFunctionNull; }

	id<MTLLibrary> lib = _mtlLibrary;
""", """	compileStoredLibrary();
	if ( !_mtlLibrary ) { return MVKMTLFunctionNull; }

	id<MTLLibrary> lib = _mtlLibrary;
"""),
        ("""	_compressedMSL = compressedMSL;
	string msl;
	decompressMSL(msl);
	compileLibrary(msl, specializationMacroDef);
}
""", """	_compressedMSL = compressedMSL;
	if ( !specializationMacroDef ) {
		_isStoredLibrary = true;
		return;
	}
	string msl;
	decompressMSL(msl);
	compileLibrary(msl, specializationMacroDef);
}

void MVKShaderLibrary::compileStoredLibrary() {
	lock_guard<mutex> lock(_storedLibraryLock);
	if ( !_isStoredLibrary ) { return; }
	_isStoredLibrary = false;
	string msl;
	decompressMSL(msl);
	compileLibrary(msl);
}
"""),
        ("""	_mtlLibrary = [other._mtlLibrary retain];
	_shaderConversionResultInfo = other._shaderConversionResultInfo;
	_compressedMSL = other._compressedMSL;
}
""", """	_mtlLibrary = [other._mtlLibrary retain];
	_isStoredLibrary = other._isStoredLibrary;
	_shaderConversionResultInfo = other._shaderConversionResultInfo;
	_compressedMSL = other._compressedMSL;
}
"""),
        ("""	_owner = other._owner;
	_shaderConversionResultInfo = other._shaderConversionResultInfo;
""", """	_owner = other._owner;
	_isStoredLibrary = other._isStoredLibrary;
	_shaderConversionResultInfo = other._shaderConversionResultInfo;
"""),
    ),
}


def main(arguments):
    if len(arguments) != 1:
        print("usage: trim_shader_cache.py <MoltenVK directory>", file=sys.stderr)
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
