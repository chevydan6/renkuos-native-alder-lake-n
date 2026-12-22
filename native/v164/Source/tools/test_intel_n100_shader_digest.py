#!/usr/bin/env python3
"""Host-check the bounded kernel shader SHA-256 helper against hashlib."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "src/add-ons/kernel/bus_managers/intel_memory_owner/IntelN100ShaderDigest.h"


def main():
    with tempfile.TemporaryDirectory(prefix="rm006-shader-digest-") as temporary:
        temp = Path(temporary)
        source = temp / "digest_test.cpp"
        binary = temp / "digest_test"
        source.write_text(r'''#include <cstdio>
#include <cstdint>
#include <cstring>
#include "IntelN100ShaderDigest.h"

int main()
{
    static const size_t sizes[] = {0, 1, 55, 56, 63, 64, 65, 119, 120, 4096, 65536};
    uint8_t input[IntelN100ShaderDigest::kMaximumInputBytes];
    for (size_t i = 0; i < sizeof(input); ++i)
        input[i] = uint8_t(i * 29 + 7);
    for (size_t size : sizes) {
        uint8_t digest[32];
        if (!IntelN100ShaderDigest::Sha256(size == 0 ? NULL : input, size, digest))
            return 1;
        for (size_t i = 0; i < sizeof(digest); ++i)
            std::printf("%02x", unsigned(digest[i]));
        std::printf("\n");
    }
    uint8_t digest[32];
    if (IntelN100ShaderDigest::Sha256(input, sizeof(input) + 1, digest)
        || IntelN100ShaderDigest::Sha256(NULL, 1, digest)
        || IntelN100ShaderDigest::Sha256(input, 1, NULL))
        return 2;
    return 0;
}
''', encoding="ascii")
        cxx = os.environ.get("CXX", "c++")
        subprocess.run([cxx, "-std=c++11", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                        "-I", str(HEADER.parent), str(source), "-o", str(binary)],
                       check=True)
        output = subprocess.run([str(binary)], check=True, text=True,
                                capture_output=True).stdout.splitlines()
    sizes = [0, 1, 55, 56, 63, 64, 65, 119, 120, 4096, 65536]
    expected = []
    for size in sizes:
        payload = bytes((i * 29 + 7) & 0xff for i in range(size))
        expected.append(hashlib.sha256(payload).hexdigest())
    if output != expected:
        raise SystemExit("SHA-256 helper disagrees with hashlib at a block boundary")
    print(f"PASS: bounded SHA-256 vectors and invalid-input checks ({len(sizes)} sizes)")


if __name__ == "__main__":
    main()
