"""Read locally supplied document fields without assuming a business domain."""

import json
import logging
import re
import sys
import unicodedata
from pathlib import Path

try:
    from read_resume import MAX_TEXT, pdf_text
except ImportError:
    from tools.read_resume import MAX_TEXT, pdf_text

LINE = re.compile(r"^\s*([^:=：\r\n]{1,80})\s*[:=：]\s*(.{1,1000})$")


def normalize(label):
    return " ".join(unicodedata.normalize("NFKC", label).casefold().split())


def field_pairs(pairs):
    values = {}
    ambiguous = set()
    for label, value in pairs:
        if not isinstance(label, str) or not isinstance(value, (str, int, float)):
            continue
        key = normalize(label)
        data = str(value).strip()
        if not key or len(key) > 80 or not data or len(data) > 1000:
            continue
        if key in values and values[key] != data:
            ambiguous.add(key)
        values[key] = data
    return {key: value for key, value in values.items() if key not in ambiguous}


def read_source(path):
    extension = path.suffix.lower()
    if extension == ".pdf":
        return pdf_text(path)
    if extension in (".txt", ".json"):
        try:
            with path.open("rb") as source:
                raw = source.read(MAX_TEXT * 4 + 1)
            if len(raw) > MAX_TEXT * 4:
                return "fileTooLarge", ""
            text = raw.decode("utf-8-sig")
            return ("ok", text) if text.strip() else ("noText", "")
        except (OSError, UnicodeError):
            return "invalidAttachment", ""
    return "unsupportedAttachment", ""


def read(path):
    status, text = read_source(path)
    if status != "ok":
        return {"status": status}
    if path.suffix.lower() == ".json":
        try:
            pairs = json.loads(text, object_pairs_hook=tuple)
        except (ValueError, RecursionError):
            return {"status": "invalidAttachment"}
        if not isinstance(pairs, tuple):
            return {"status": "invalidAttachment"}
    else:
        pairs = [match.groups() for line in text.splitlines() if (match := LINE.fullmatch(line))]
    return {"status": "ok", "fields": field_pairs(pairs)}


if __name__ == "__main__":
    logging.getLogger("pypdf").setLevel(logging.CRITICAL)
    reply = read(Path(sys.argv[1])) if len(sys.argv) == 2 else {"status": "missingFile"}
    sys.stdout.buffer.write(json.dumps(reply, ensure_ascii=False).encode("utf-8") + b"\n")
