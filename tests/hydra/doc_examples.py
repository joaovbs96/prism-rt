"""The C++ examples of a documentation page are the regions of a test between
"// [docs: <name>]" and "// [docs: end]".

doc_examples.py <page.md> <test.cpp>
"""
import re
import sys
import textwrap

page, test = (open(path, encoding="utf-8").read() for path in sys.argv[1:3])
regions = re.findall(r"^ *// \[docs: (?!end\])(.+?)\]\n(.*?)^ *// \[docs: end\]", test, re.S | re.M)
missing = [name for name, code in regions if f"```cpp\n{textwrap.dedent(code)}```" not in page]
print(f"{len(regions)} examples, not in the page: {missing or 'none'}")
sys.exit(bool(missing) or not regions)
