#!/usr/bin/env python3
"""Apply the verified JEDEC 0x207018 exception to ESP-IDF's XMC bootloader check."""

from pathlib import Path
import sys


def main() -> int:
    if len(sys.argv) != 2:
        print("Usage: patch_xmc_flash.py PATH_TO_bootloader_flash.c", file=sys.stderr)
        return 2

    source = Path(sys.argv[1])
    if not source.is_file():
        print(f"ESP-IDF bootloader source not found: {source}", file=sys.stderr)
        return 1

    text = source.read_text(encoding="utf-8")
    marker = "/* MAP1978_XMC_JEDEC_0x207018 */"
    if marker in text:
        print("XMC JEDEC 0x207018 exception is already applied.")
        return 0

    needle = "    uint32_t cpid = BYTESHIFT(rdid, 0);"
    if text.count(needle) != 1:
        print("Unexpected ESP-IDF XMC detector layout; patch was not applied.", file=sys.stderr)
        return 1

    addition = (
        needle
        + "\n\n"
        + "    " + marker + "\n"
        + "    // This board's 16 MB XMC flash reports JEDEC ID 0x207018.\n"
        + "    if (vendor_id == XMC_VENDOR_ID_1 && mfid == 0x70 && cpid == 0x18) {\n"
        + "        return true;\n"
        + "    }"
    )
    source.write_text(text.replace(needle, addition), encoding="utf-8")
    print("Applied XMC JEDEC 0x207018 exception.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
