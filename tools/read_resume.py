"""Extract reviewed form inputs locally from a text-based resume PDF."""

import json
import logging
import re
import sys
from pathlib import Path

MAX_BYTES = 10 * 1024 * 1024
MAX_PAGES = 12
MAX_TEXT = 80_000
NAME = re.compile(r"^(?:name|full name|姓名)[ \t]*[:：][ \t]*(.{1,80})$", re.I | re.M)
EMAIL = re.compile(r"(?<![\w.+-])[a-z0-9][a-z0-9._%+-]{0,63}@[a-z0-9.-]+\.[a-z]{2,24}\b", re.I)
PHONE_LINE = re.compile(r"^(?:phone|mobile|tel(?:ephone)?|电话|手机|联系电话)[ \t]*[:：][ \t]*([^\r\n]+)$", re.I | re.M)
PHONE = re.compile(r"\+?[0-9][0-9 \-()]{6,30}[0-9]")


def distinct(values):
    return list(dict.fromkeys(value.strip() for value in values if value.strip()))


def extract(text):
    values = {
        "name": distinct(NAME.findall(text)),
        "email": distinct(value for value in EMAIL.findall(text) if len(value) <= 120),
        "phone": distinct(match.strip() for match in PHONE_LINE.findall(text)
                          if PHONE.fullmatch(match.strip()) and 7 <= sum(char.isdigit() for char in match) <= 15),
    }
    return {"status": "ok", "fields": {key: options[0] for key, options in values.items() if len(options) == 1},
            "needsReview": [key for key, options in values.items() if len(options) != 1]}


def pdf_text(path):
    try:
        from pypdf import PdfReader
    except ImportError:
        return "pdfReaderMissing", ""
    try:
        with path.open("rb") as source:
            if source.seek(0, 2) > MAX_BYTES:
                return "fileTooLarge", ""
            source.seek(0)
            reader = PdfReader(source)
            if reader.is_encrypted:
                return "encryptedPdf", ""
            if len(reader.pages) > MAX_PAGES:
                return "tooManyPages", ""
            parts = []
            size = 0
            for page in reader.pages:
                text = page.extract_text() or ""
                size += len(text)
                if size > MAX_TEXT:
                    return "tooMuchText", ""
                parts.append(text)
    except Exception:
        # Parser details can contain document content and stay out of protocol and diagnostics.
        return "invalidPdf", ""
    text = "\n".join(parts).replace("\r\n", "\n")
    return ("ok", text) if text.strip() else ("noText", "")


def read(path):
    status, text = pdf_text(path)
    return extract(text) if status == "ok" else {"status": status}


def main():
    logging.getLogger("pypdf").setLevel(logging.CRITICAL)
    result = read(Path(sys.argv[1])) if len(sys.argv) == 2 else {"status": "missingFile"}
    sys.stdout.buffer.write(json.dumps(result, ensure_ascii=False).encode("utf-8") + b"\n")


if __name__ == "__main__":
    main()
