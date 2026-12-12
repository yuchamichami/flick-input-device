"""Bundle only the demo assets. The resulting HTML needs no network resources."""
from pathlib import Path
import re

root = Path(__file__).resolve().parent.parent
source = root / "host" / "web"
target = root / "build" / "web" / "Flick-Kana.html"
page = (source / "index.html").read_text(encoding="utf-8")


def inline(match):
    js = (source / match[1]).read_text(encoding="utf-8")
    assert "</script" not in js.lower()
    return "<script>\n" + js + "</script>"


page = re.sub(r'<script src="([a-z]+\.js)(?:\?v=\d+)?"></script>', inline, page)
assert '<script src=' not in page
target.parent.mkdir(exist_ok=True, parents=True)
target.write_text(page, encoding="utf-8")
print(target)
