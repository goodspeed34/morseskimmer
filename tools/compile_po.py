# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the UTF-8 GNU gettext catalog used by Morse Skimmer."""

from __future__ import annotations

import ast
import pathlib
import shutil
import struct
import sys


def read_catalog(path: pathlib.Path) -> dict[str, str]:
    messages: dict[str, str] = {}
    msgid: str | None = None
    msgstr: str | None = None
    active: str | None = None

    def finish() -> None:
        if msgid is not None and msgstr:
            messages[msgid] = msgstr

    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        text = line.strip()
        if not text:
            finish()
            msgid = msgstr = None
            active = None
        elif text.startswith("#"):
            continue
        elif text.startswith("msgid "):
            finish()
            msgid = ast.literal_eval(text[6:])
            msgstr = None
            active = "msgid"
        elif text.startswith("msgstr "):
            if msgid is None:
                raise ValueError(f"{path}:{number}: msgstr without msgid")
            msgstr = ast.literal_eval(text[7:])
            active = "msgstr"
        elif text.startswith('"') and active == "msgid":
            msgid = (msgid or "") + ast.literal_eval(text)
        elif text.startswith('"') and active == "msgstr":
            msgstr = (msgstr or "") + ast.literal_eval(text)
        else:
            raise ValueError(f"{path}:{number}: unsupported PO syntax: {text}")
    finish()
    return messages


def write_mo(messages: dict[str, str], path: pathlib.Path) -> None:
    entries = sorted(
        ((original.encode("utf-8"), translated.encode("utf-8")) for original, translated in messages.items()),
        key=lambda entry: entry[0],
    )
    count = len(entries)
    original_table = 28
    translated_table = original_table + count * 8
    strings_offset = translated_table + count * 8
    originals = bytearray()
    translations = bytearray()
    original_index: list[tuple[int, int]] = []
    translated_index: list[tuple[int, int]] = []

    for original, _ in entries:
        original_index.append((len(original), strings_offset + len(originals)))
        originals.extend(original + b"\0")
    translated_offset = strings_offset + len(originals)
    for _, translated in entries:
        translated_index.append((len(translated), translated_offset + len(translations)))
        translations.extend(translated + b"\0")

    header = struct.pack("<7I", 0x950412DE, 0, count, original_table, translated_table, 0, 0)
    tables = b"".join(struct.pack("<2I", *item) for item in original_index)
    tables += b"".join(struct.pack("<2I", *item) for item in translated_index)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(header + tables + originals + translations)


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit("usage: compile_po.py input.po output.mo")
    source, output = map(pathlib.Path, sys.argv[1:])
    target = output.resolve()
    write_mo(read_catalog(source), target)
    runtime_catalog = target.parent / "locale" / "zh_CN" / "LC_MESSAGES" / "morseskimmer.mo"
    runtime_catalog.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(target, runtime_catalog)


if __name__ == "__main__":
    main()
