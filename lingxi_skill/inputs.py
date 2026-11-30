import os
import re
import zipfile
from collections import Counter
from datetime import date, datetime
from decimal import Decimal, InvalidOperation
from pathlib import Path

from .boundary import external_match, normalized, public_name
from .local_model import configured as local_model_configured, infer as local_infer


MAX_BYTES = 30 * 1024 * 1024
PAIR = re.compile(r"\s*([^\n;；,，=:：]{1,120})\s*[:=：]\s*(.+)\Z")
SEPARATOR = re.compile(r"\r?\n|[;；]|[,，](?=\s*[^\n;；,，=:：]{1,120}[:=：])")
GROUPED_NUMBER = re.compile(r"[+-]?\d{1,3}(?:,\d{3})+(?:\.\d+)?\Z")
SECRET_LABEL = re.compile(r"密码|口令|密钥|验证码|令牌|password|passcode|secret|api.key|token", re.I)


def value_for_kind(value, kind):
    if not isinstance(value, str) or not value.strip() or len(value) > 4000 or "\0" in value:
        return None
    value = value.strip()
    if kind == "text":
        return value
    if kind == "date":
        text = value.replace("年", "-").replace("月", "-").replace("日", "").replace("/", "-")
        try:
            return datetime.strptime(text, "%Y-%m-%d").date().isoformat()
        except ValueError:
            return None
    if kind == "integer":
        if "." not in value and GROUPED_NUMBER.fullmatch(value):
            value = value.replace(",", "")
        return value if re.fullmatch(r"[+-]?\d{1,35}", value) else None
    if kind == "decimal":
        if GROUPED_NUMBER.fullmatch(value):
            value = value.replace(",", "")
        try:
            return value if len(value) < 100 and Decimal(value).is_finite() else None
        except InvalidOperation:
            return None
    if kind == "email":
        return value if re.fullmatch(r"[^\s@]+@[^\s@]+\.[^\s@]+", value) else None
    if kind == "phone":
        return value if re.fullmatch(r"\+?[\d ()-]{6,28}", value) else None
    if kind == "boolean":
        return {"true": "true", "false": "false", "yes": "true", "no": "false",
                "是": "true", "否": "false"}.get(value.casefold())
    return None


def scalar(value):
    if isinstance(value, datetime):
        return value.date().isoformat()
    if isinstance(value, date):
        return value.isoformat()
    return str(value) if type(value) in (str, int, float, bool) else ""


def source(label, value):
    value = scalar(value).strip()
    label = scalar(label).strip()
    if not label or not value or len(label) > 120 or len(value) > 4000 or SECRET_LABEL.search(label):
        return None
    priority = ("date", "email", "integer", "decimal", "phone", "boolean")
    kind = next((kind for kind in priority if value_for_kind(value, kind) is not None), "text")
    return {"label": label, "value": value, "type": kind}


def text_pairs(text, labels=()):
    labeled = sorted({label for label in labels if label}, key=len, reverse=True)
    segments = SEPARATOR.split(text)
    if not labeled:
        return [item for segment in segments if (pair := PAIR.fullmatch(segment)) and (item := source(*pair.groups()))]
    names = "|".join(re.escape(label) for label in labeled)
    extra_separator = re.compile(rf"[,，。](?=\s*(?:{names})(?:\s*[:=：为是]|[ \t]+))", re.I)
    known_tail = re.compile(rf"(?:^|(?<=[\s。]))({names})\s*\Z", re.I)
    natural_pair = re.compile(rf"(?:^|(?<=[\s。]))({names})(?:\s*[为是]\s*|[ \t]+)(.+)\Z", re.I)
    result = []
    for segment in (part for value in segments for part in extra_separator.split(value)):
        if pair := PAIR.fullmatch(segment):
            label, value = pair.groups()
            if tail := known_tail.search(label):
                label = tail[1]
        elif pair := natural_pair.search(segment):
            label, value = pair.groups()
        else:
            continue
        if item := source(label, value):
            result.append(item)
    return result


def excel_pairs(path, labels=(), *, evidence=None):
    from openpyxl import load_workbook

    with zipfile.ZipFile(path) as archive:
        if sum(info.file_size for info in archive.infolist()) > 150 * 1024 * 1024:
            raise ValueError("Excel 解压大小超过本地解析限制")
    book = load_workbook(path, read_only=True, data_only=True, keep_links=False)
    try:
        result = []
        known_labels = {normalized(label) for label in labels}
        for sheet in book.worksheets[:12]:
            rows = list(sheet.iter_rows(min_row=1, max_row=min(sheet.max_row or 250, 250),
                                       max_col=min(sheet.max_column or 45, 45), values_only=True))
            nonempty = [row for row in rows if any(value is not None for value in row)]
            if not nonempty:
                continue
            # Preserve the original table layout for the local model, even when
            # neither row nor column headers match any recorded label.
            if evidence is not None:
                content = [sheet.title]
                length = len(sheet.title)
                for row in nonempty:
                    line = "\t".join(scalar(value)[:1000] for value in row)
                    content.append(line)
                    length += len(line) + 1
                    if length >= 18000:
                        break
                evidence.append("\n".join(content)[:18000])
            first_item = len(result)
            # Headers paired with each row yield multiple candidates when the workbook is ambiguous.
            first, *body = nonempty
            headers = [value for value in first if value is not None]
            pairs = [[value for value in row if value is not None] for row in nonempty]
            pairs = [row for row in pairs if len(row) == 2 and isinstance(row[0], str)]

            def recognize(value):
                return isinstance(value, str) and (normalized(value) in known_labels or public_name(value) is not None)

            column_labels = sum(recognize(value) for value in headers)
            row_labels = sum(recognize(row[0]) for row in pairs)
            tabular = bool(body) and all(isinstance(value, str) for value in headers) and (len(headers) > 2 or
                        len(headers) == 2 and column_labels >= row_labels and column_labels > 0)
            if tabular:
                for row in body:
                    result.extend(item for label, value in zip(first, row) if (item := source(label, value)))
            if not tabular or len(headers) == 2 and column_labels == row_labels:
                result.extend(item for row in pairs if (item := source(*row)))
            for item in result[first_item:]:
                item["context"] = sheet.title
            if len(result) > 1000:
                return result[:1000]
        return result
    finally:
        book.close()


def pdf_pairs(path):
    import pymupdf

    chunks = []
    needs_ocr = False
    bundled = Path(__file__).resolve().parent.parent / "tessdata"
    tessdata = os.environ.get("TESSDATA_PREFIX") or (str(bundled) if bundled.is_dir() else None)
    with pymupdf.open(path) as document:
        if document.needs_pass:
            raise ValueError("加密 PDF 需要在本地解锁")
        for index in range(min(document.page_count, 60)):
            page = document[index]
            text = page.get_text(sort=True)
            if not text.strip() and page.get_images():
                try:
                    ocr = page.get_textpage_ocr(language="chi_sim+eng", dpi=150, tessdata=tessdata)
                    text = page.get_text(textpage=ocr, sort=True)
                except (RuntimeError, ValueError):
                    needs_ocr = True
            chunks.append(text)
    text = "\n".join(chunks)
    return text_pairs(text), needs_ocr, text


def resolve(document, instruction, attachments):
    fields = document["fields"]
    aliases = [name for field in fields for name in [field["label"], field["id"], *field.get("aliases", [])]]
    inputs = text_pairs(instruction, aliases)
    notices = []
    has_local_model = local_model_configured()
    local_text = [instruction] if has_local_model else []
    for attachment in attachments:
        path = Path(attachment)
        try:
            if not path.is_absolute() or not path.is_file() or path.stat().st_size > MAX_BYTES:
                raise ValueError("附件不存在或超过 30 MB")
            if path.suffix.lower() == ".xlsx":
                items = excel_pairs(path, [*aliases, *(field["source"] for field in fields if "source" in field)],
                                    evidence=local_text if has_local_model else None)
                inputs.extend(items)
            elif path.suffix.lower() == ".pdf":
                items, needs_ocr, text = pdf_pairs(path)
                inputs.extend(items)
                if local_text:
                    local_text.append(text)
                if needs_ocr:
                    notices.append("有 PDF 页面需要本地 OCR 语言数据，相关字段需人工核对")
            else:
                raise ValueError("只支持 XLSX 和 PDF 附件")
        except (ImportError, OSError, ValueError, RuntimeError, zipfile.BadZipFile):
            notices.append(f"附件 {path.name} 未能在本地解析，请核对格式并补充数据")
    # Deduplication never includes a local value in an external prompt.
    inputs = list({(normalized(item["label"]), normalized(item.get("context", "")), item["value"]): item
                   for item in inputs}.values())
    field_names = Counter(normalized(field["label"]) for field in fields)
    field_scopes = Counter((normalized(field.get("context", "")), normalized(field["label"])) for field in fields)
    provided_names = {normalized(item["label"]) for item in inputs}
    values, issues, candidates = {}, {}, []
    for field in fields:
        key = field["id"]
        name = normalized(field["label"])
        context = normalized(field.get("context", ""))
        shared_name = "source" not in field and field_names[name] > 1
        labels = {normalized(name) for name in ([field["source"]] if "source" in field
                  else [field["label"], key, *field.get("aliases", [])])}
        if shared_name:
            labels.discard(name)
        observed = [item for item in inputs if normalized(item["label"]) in labels]
        if shared_name and context and field_scopes[(context, name)] == 1:
            observed.extend(item for item in inputs if normalized(item["label"]) == name
                            and normalized(item.get("context", "")) == context)
        valid = {value for item in observed if (value := value_for_kind(item["value"], field.get("type", "text"))) is not None}
        if len(valid) == 1 and len(valid) == len({item["value"] for item in observed}):
            values[key] = next(iter(valid))
        elif observed:
            issues[key] = "存在多个候选值或数据类型不符"
        elif shared_name and name in provided_names:
            issues[key] = "有多个同名资料项，请分别核对，或为各项指定来源"
        elif "default" in field:
            value = value_for_kind(field["default"], field.get("type", "text"))
            if value is not None:
                values[key] = value
            else:
                issues[key] = "已保存的默认值与字段类型不符"
        else:
            issues[key] = "未找到确定的输入"
            if "source" not in field:
                candidates.append(field)
    for key, value in external_match(candidates, inputs, require_confirmed_label=True).items():
        field = next(field for field in fields if field["id"] == key)
        if converted := value_for_kind(value, field.get("type", "text")):
            values[key] = converted
            issues.pop(key)
    pending = [{key: field[key] for key in ("id", "label", "type", "aliases", "context") if key in field}
               for field in candidates if field["id"] in issues and not SECRET_LABEL.search(field["label"])]
    for key, value in local_infer(pending, local_text).items():
        field = next(field for field in pending if field["id"] == key)
        if converted := value_for_kind(value, field.get("type", "text")):
            values[key] = converted
            issues.pop(key)
    return values, issues, notices
