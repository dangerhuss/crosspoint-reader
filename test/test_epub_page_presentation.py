"""Exercise EPUB page presentation using the firmware method and a recording renderer."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
READER = ROOT / "src/activities/reader"


def definition(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


def main():
    source = (READER / "EpubReaderActivity.cpp").read_text()
    utilities = (READER / "ReaderUtils.h").read_text()
    with tempfile.TemporaryDirectory() as directory:
        temp = Path(directory)
        reader = definition(source, "void EpubReaderActivity::renderContents(")
        (temp / "reader.inc").write_text(reader)
        (temp / "refresh.inc").write_text("\n".join(
            definition(utilities, signature)
            for signature in ["inline void displayWithRefreshCycle(", "inline bool beginCombinedGrayscaleWithRefreshCycle("]))
        for options in ([], ["-DBOARD_HAS_PSRAM"]):
            exe = temp / "present"
            subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20",
                            "-I" + str(temp), "-I" + str(ROOT / "freeink-sdk/libs/display/FreeInkDisplay/include"),
                            *options, str(ROOT / "test/absolute_grayscale/EpubPagePresentation.cpp"),
                            "-o", str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
