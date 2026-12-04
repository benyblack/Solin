"""Pack Alpine's unchanged standard-library sources for CPython's zip importer."""
from pathlib import Path
import sys
import zipfile

stdlib = Path(sys.base_prefix) / "lib" / f"python{sys.version_info.major}.{sys.version_info.minor}"
with zipfile.ZipFile(sys.argv[1], "w") as archive:
    for source in sorted(stdlib.rglob("*.py")):
        name = source.relative_to(stdlib)
        if name.parts[0] in ("site-packages", "lib-dynload"):
            continue
        # The startup codecs must be readable before extension imports are ready.
        compression = zipfile.ZIP_STORED if name.parts[0] == "encodings" else zipfile.ZIP_DEFLATED
        entry = zipfile.ZipInfo(name.as_posix(), (1980, 1, 1, 0, 0, 0))
        archive.writestr(entry, source.read_bytes(), compress_type=compression)
