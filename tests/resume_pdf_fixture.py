"""Generate synthetic one-page text PDFs for end-to-end tests."""

from pypdf import PdfWriter
from pypdf.generic import DecodedStreamObject, DictionaryObject, NameObject


def write_resume_pdf(path, lines):
    writer = PdfWriter()
    page = writer.add_blank_page(612, 792)
    font = DictionaryObject({
        NameObject("/Type"): NameObject("/Font"),
        NameObject("/Subtype"): NameObject("/Type1"),
        NameObject("/BaseFont"): NameObject("/Helvetica"),
    })
    page[NameObject("/Resources")] = DictionaryObject({
        NameObject("/Font"): DictionaryObject({NameObject("/F1"): font}),
    })
    content = DecodedStreamObject()
    escaped = [line.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)") for line in lines]
    operators = " T*\n".join(f"({line}) Tj" for line in escaped)
    content.set_data(("BT /F1 14 Tf 18 TL 56 730 Td\n" + operators + "\nET").encode("ascii"))
    page[NameObject("/Contents")] = writer._add_object(content)
    writer.write(path)
