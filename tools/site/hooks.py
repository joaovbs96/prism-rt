"""MkDocs hooks for the PrismRT site (mkdocs.yml, `hooks:`).

The site reuses docs/ in place. These things need help:

* The download buttons (home page, Install page and the viewer's page) name the release assets of
  the version that CMakeLists.txt states (project VERSION plus
  PRISM_VERSION_SUFFIX, as tools/ci/package_version.py reads it), so no page
  writes a version. PRISM_SITE_VERSION overrides it for a preview build.

* The sample scenes are packed into zips (tools/package_samples.py) and published under downloads/samples/.
  A page gets the download button of one, with its size, where it has the comment <!-- sample: cornell-box -->,
  and of the zip with every scene with <!-- sample: all -->. A scene without a button on the samples page is a
  warning, which stops the strict build; a zip that cannot be made stops every build.

* The full-size images live in a separate repository. tools/docs/fetch_images.py
  checks it out into docs/images/ at the commit that docs/images.lock pins; the
  build runs it first and fails if it cannot.

* Site-only pages live in docs/site/ but are published at the top level
  (docs/site/gallery.md becomes /gallery/, docs/site/cli.md becomes /cli/).
* Images that live outside docs/ (examples/python, assets/logo) are added to the
  build where the pages refer to them, without copying them into the repository.
* Links from the documents to files that the site does not publish (source
  files, tests, the documents left out of the site) point to the file on GitHub instead.
* Images get their width and height and a link to the image file (the viewer in
  prism.js opens it); comparison images (.pr-compare) get their label instead,
  and long identifiers in tables get break points.
* The gallery, What's new and images that a page shows small (`width` up to half
  of THUMB_WIDTH) use thumbnails (at most THUMB_WIDTH pixels wide, made from
  the fetched images into build/site-thumbs/ and published under
  images/thumbs/); the link, and so the viewer, keeps the full image.
* Videos get controls, and a missing video or poster is a warning, which stops
  the strict build.
"""

import importlib.util
import logging
import os
import posixpath
import re
import struct
import subprocess
import sys
from pathlib import Path
from typing import NamedTuple

from mkdocs.structure.files import File

GITHUB = "https://github.com/joaovbs96/prism-rt"
BRANCH = "main"

_included = set()
_samples = {}  # name of a sample scene, or "all" -> its zip
_thumbs = {}  # site URL of a full image -> site URL of its thumbnail
THUMB_WIDTH = 800
# Pages that show all their images small.
_GALLERY_PAGES = ("site/gallery.md", "site/whats-new.md")
_log = logging.getLogger("mkdocs.hooks.prism")  # below "mkdocs": a warning stops the strict build
# A fetched image in a page's source, with its attributes.
_PAGE_IMAGE = re.compile(r"\]\(((?:\.\./)*images/[A-Za-z0-9_./-]+\.(?:jpg|png|webp))\)(\{[^}]*\})?")
_tracked = None
_sources = {}
_repo_root = ""
_docs_rel = "docs"

# Paths outside docs/ that pages may embed, as written in the page source (not
# the copies of examples/python/ in the fetched images, images/examples/python/).
_OUTSIDE = re.compile(r"(?<!images/)((?:examples/python|assets/logo)/[A-Za-z0-9_./-]+\.(?:png|jpg))")
# The fetched images (docs/images/), which git does not track: only these file types are published.
_FETCHED = re.compile(r"images/.+\.(?:png|jpe?g|webp|mp4)$", re.I)


def release_version(root):
    """The version of the release the download links point at."""
    override = os.environ.get("PRISM_SITE_VERSION")
    if override:
        return override
    with open(os.path.join(root, "CMakeLists.txt"), encoding="utf-8") as fh:
        text = fh.read()
    base = re.search(r"^\s*project\s*\(\s*PrismRT\s+VERSION\s+(\d+\.\d+\.\d+)", text, re.M | re.I)
    suffix = re.search(r'^set\(PRISM_VERSION_SUFFIX\s+"([^"]*)"\)', text, re.M)
    if not base:
        raise ValueError("CMakeLists.txt names no project VERSION")
    return base.group(1) + (suffix.group(1) if suffix else "")


class _Product(NamedTuple):
    name: str
    start: str       # of its packages' file names
    holds: str       # what a button says is in them
    packages: tuple  # (OS key for the script and the icon, name, file suffix), one for each system
    others: tuple = ()  # (text, file suffix, what to use it for)


_PRISMRT = _Product("PrismRT", "prismrt", "usdview + CLI", (
    ("windows", "Windows", "windows-x86_64.zip"),
    ("linux", "Linux", "linux-x86_64.tar.gz"),
    ("macos", "macOS", "macos-arm64.tar.gz"),
))
_VIEWER = _Product("PrismRT Viewer", "prismrt-viewer", "viewer (preview)", (
    ("windows", "Windows", "windows-x86_64-setup.exe"),
    ("linux", "Linux", "linux-x86_64.tar.gz"),
    ("macos", "macOS", "macos-arm64.dmg"),
), (("Windows zip", "windows-x86_64.zip", "to run it without installing"),))
_ICONS = {"windows": "brand-windows", "linux": "brand-linux", "macos": "brand-apple"}


def _icon(root, name, size=18, cls="pr-dl__icon"):
    """A vendored Tabler icon (overrides/.icons/tabler/) as inline SVG, decorative."""
    with open(os.path.join(root, "overrides", ".icons", "tabler", name + ".svg"), encoding="utf-8") as fh:
        svg = re.sub(r"<!--.*?-->\s*", "", fh.read(), flags=re.S)
    svg = re.sub(r"\s+", " ", svg).replace('width="24" height="24"', 'width="%d" height="%d"' % (size, size), 1)
    return svg.replace("<svg ", '<svg class="%s" aria-hidden="true" focusable="false" ' % cls, 1)
_WHEEL_BUNDLES = (("windows", "Windows", "windows-x86_64"), ("linux", "Linux", "linux-x86_64"),
                  ("macos", "macOS", "macos-arm64"))
_SHORT_ARCH = {"windows": "x64", "linux": "x64", "macos": "Apple Silicon"}


def _file_type(suffix):
    return "." + suffix.split(".", 1)[1]


def _label(version, product, key, name, suffix):
    """What a download link says to a screen reader and in its tooltip."""
    return "%s %s for %s %s, %s, %s" % (product.name, version, name, _ARCH[key], product.holds, _file_type(suffix))


def _files(version, product):
    """What the addresses of a product's release files start with."""
    return "%s/releases/download/v%s/%s-%s-" % (GITHUB, version, product.start, version)


def buttons_html(version, root, product):
    """One button per system, and a line for each other file."""
    out = ['<ul class="pr-downloads__main">']
    for key, name, suffix in product.packages:
        label = _label(version, product, key, name, suffix)
        out.append('<li><a class="pr-dl" href="%s%s" data-os="%s" title="%s" aria-label="%s">%s'
                   '<span class="pr-dl__text"><strong>%s <span class="pr-dl__arch">&middot; %s</span></strong>'
                   '<span class="pr-dl__what">%s &middot; %s</span></span></a></li>'
                   % (_files(version, product), suffix, key, label, label, _icon(root, _ICONS[key]), name,
                      _SHORT_ARCH[key], product.holds, _file_type(suffix)))
    out.append("</ul>")
    for text, suffix, use in product.others:
        out.append('<p class="pr-downloads__row"><a class="pr-sb" href="%s%s" aria-label="%s %s %s">%s</a> %s</p>'
                   % (_files(version, product), suffix, product.name, version, text, text, use))
    return "\n".join(out)


def downloads_html(version, root, viewer_only=False):
    """The download area: the packages, the wheels and pip line, and the other release files."""
    base = _files(version, _PRISMRT)
    out = ['<div class="pr-downloads" id="download-files">']
    if viewer_only:
        out.append(buttons_html(version, root, _VIEWER))
    else:
        for product, text in ((_PRISMRT, "usdview, the command line, Python and the C++ SDK"),
                              (_VIEWER, "a small window to look at a scene or a material (preview)")):
            out.append('<p class="pr-downloads__name"><strong>%s</strong>: %s</p>' % (product.name, text))
            out.append(buttons_html(version, root, product))
        out.append('<p class="pr-downloads__row"><span>Python wheels</span> '
                   + " ".join('<a class="pr-sb" href="%spython-%s.zip">%s%s</a>'
                              % (base, bundle, _icon(root, _ICONS[key], 14, "pr-sb__icon"), name)
                              for key, name, bundle in _WHEEL_BUNDLES)
                   + ' <span class="pr-chipwrap"><span class="pr-chip">'
                   '<a class="pr-chip__text" href="https://pypi.org/project/prismrt/" title="prismrt on PyPI" '
                   'aria-label="prismrt on PyPI"><code>pip install prismrt</code></a>'
                   '<button type="button" class="pr-chip__copy" data-clipboard-text="pip install prismrt" '
                   'title="Copy" aria-label="Copy the install command"></button></span></span></p>')
    out.append('<p class="pr-downloads__row pr-downloads__row--end">'
               '<a class="pr-sb" href="%sSHA256SUMS.txt">SHA256SUMS</a> '
               '<a class="pr-sb" href="%s/releases/tag/v%s">All release files</a></p>' % (base, GITHUB, version))
    out.append("</div>")
    return "\n".join(out)


_ARCH = {"windows": "x86_64", "linux": "x86_64", "macos": "Apple silicon"}


def download_button_html(version, root, page, viewer_page):
    """The hero's compound button. Without a script it links to the download page; prism.js points
    the main part at the visitor's package and makes the caret open the menu of all three and of the
    viewer's page."""
    out = ['<div class="pr-dlbtn" data-page="%s">' % page,
           '<div class="pr-dlbtn__top">',
           '<a class="pr-dlbtn__main" href="%s"><span class="pr-dlbtn__label">Download v%s</span></a>' % (page, version),
           '<button type="button" class="pr-dlbtn__caret" aria-haspopup="menu" aria-expanded="false" '
           'aria-controls="pr-dlmenu" aria-label="Other downloads" hidden>%s</button>' % _icon(root, "chevron-down", 16, "pr-dlbtn__chevron"),
           "</div>",
           '<ul class="pr-dlbtn__menu" id="pr-dlmenu" role="menu" aria-label="Downloads" hidden>']
    for key, name, suffix in _PRISMRT.packages:
        label = _label(version, _PRISMRT, key, name, suffix)
        out.append('<li role="none"><a role="menuitem" tabindex="-1" href="%s%s" data-os="%s" title="%s" aria-label="%s">%s'
                   '<span>%s</span><em>%s</em></a></li>'
                   % (_files(version, _PRISMRT), suffix, key, label, label, _icon(root, _ICONS[key], 18, "pr-dlbtn__icon"), name,
                      _PRISMRT.holds))
    out.append('<li role="separator" class="pr-dlbtn__sep"></li>')
    out.append('<li role="none"><a role="menuitem" tabindex="-1" href="%s" aria-label="%s (preview)">'
               '<span>%s</span><em>preview</em></a></li>' % (viewer_page, _VIEWER.name, _VIEWER.name))
    out.append('<li role="none"><a role="menuitem" tabindex="-1" class="pr-dlbtn__other" href="%s">Other downloads</a></li>' % page)
    out.append("</ul>")
    out.append("</div>")
    return "\n".join(out)


# Comments: GitHub shows nothing in their place.
_DOWNLOADS_MARK = "<!-- downloads -->"
_VIEWER_DOWNLOADS_MARK = "<!-- viewer downloads -->"  # its packages alone
_SAMPLE_MARK = re.compile(r"<!-- sample: ([a-z0-9-]+) -->")
_SAMPLES_PAGE = "site/samples.md"
_SAMPLES_FOLDER = "downloads/samples"


def _repo_root_of(config):
    return os.path.dirname(os.path.abspath(config.config_file_path))


def on_config(config):
    root = os.path.dirname(os.path.abspath(config.config_file_path))
    config.extra["version"] = release_version(root)
    # Fetch the pinned images, or check those already there (no network then).
    root = os.path.dirname(os.path.abspath(config.config_file_path))
    path = os.path.join(root, "tools", "docs", "fetch_images.py")
    spec = importlib.util.spec_from_file_location("prism_fetch_images", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    try:
        module.ensure()
    except module.FetchError as e:
        from mkdocs.exceptions import PluginError
        raise PluginError("fetch_images.py: " + str(e))
    return config


_INLINE = re.compile(r"(\]\()([^)\s]+)(\))")
_REFDEF = re.compile(r"^(\s{0,3}\[[^\]]+\]:\s*)(\S+)", re.M)


def on_env(env, config, files):
    # The home page's code samples get the colours of the other pages.
    from pygments import highlight
    from pygments.formatters import HtmlFormatter
    from pygments.lexers import get_lexer_by_name

    def code(text, language):
        return highlight(text.strip(), get_lexer_by_name(language), HtmlFormatter(nowrap=True)).rstrip()

    env.filters["pr_code"] = code
    env.globals["pr_viewer_buttons"] = lambda: buttons_html(config.extra["version"], _repo_root_of(config), _VIEWER)
    env.globals["pr_download_button"] = lambda page, viewer_page: download_button_html(
        config.extra["version"], _repo_root_of(config), page, viewer_page)
    return env


def on_files(files, config):
    global _repo_root, _docs_rel, _included
    _repo_root = os.path.dirname(os.path.abspath(config.config_file_path))
    _docs_rel = os.path.relpath(config.docs_dir, _repo_root).replace(os.sep, "/")

    # Only files that git tracks are part of the site: a checkout may hold
    # untracked documents in docs/ that are not meant to be published.
    tracked = _tracked_docs()
    if tracked is not None:
        docs_dir = os.path.normcase(os.path.abspath(config.docs_dir)) + os.sep
        # The collection also holds the theme's own files: only docs/ is filtered.
        skipped = [f for f in files
                   if f.abs_src_path and os.path.normcase(os.path.abspath(f.abs_src_path)).startswith(docs_dir)
                   and f.src_uri not in tracked and not _FETCHED.match(f.src_uri)]
        for f in skipped:
            files.remove(f)
        if skipped:
            print("INFO    -  Left out %d file(s) in %s/ that git does not track" % (len(skipped), _docs_rel))

    # Publish docs/site/<page> at the top level.
    for f in files:
        if f.src_uri.startswith("site/") and f.is_documentation_page():
            name = f.src_uri[len("site/"):]
            f.dest_uri = _dest(name, config.use_directory_urls)
            f.abs_dest_path = os.path.normpath(os.path.join(config.site_dir, f.dest_uri))
            f.url = _url(f.dest_uri, config.use_directory_urls)

    # Images from outside docs/, found by reading the pages and the theme
    # overrides (the home page template).
    wanted = set()
    for f in files:
        if f.is_documentation_page():
            with open(f.abs_src_path, encoding="utf-8") as fh:
                wanted.update(_OUTSIDE.findall(fh.read()))
    overrides = os.path.join(_repo_root, "overrides")
    if os.path.isdir(overrides):
        for name in sorted(os.listdir(overrides)):
            if name.endswith(".html"):
                with open(os.path.join(overrides, name), encoding="utf-8") as fh:
                    wanted.update(_OUTSIDE.findall(fh.read()))
    # Image paths set in mkdocs.yml (extra.home).
    with open(config.config_file_path, encoding="utf-8") as fh:
        wanted.update(_OUTSIDE.findall(fh.read()))
    for rel in sorted(wanted):
        src = os.path.join(_repo_root, rel.replace("/", os.sep))
        if not os.path.exists(src):
            raise FileNotFoundError("The site refers to " + rel + ", which does not exist")
        files.append(File(rel, _repo_root, config.site_dir, config.use_directory_urls))

    _add_thumbnails(files, config)
    _add_samples(files, config)

    _included = {f.src_uri for f in files if not f.inclusion.is_excluded()}
    _sources.clear()
    _sources.update((f.url, f.abs_src_path) for f in files if f.is_media_file())
    return files


def _shown_small(attrs):
    """Whether an image's attributes (Markdown or HTML) give it a width that a thumbnail covers."""
    width = re.search(r'\swidth="?(\d+)', attrs)
    return bool(width) and int(width.group(1)) * 2 <= THUMB_WIDTH


def _add_thumbnails(files, config):
    """Make (when missing or stale) and publish the thumbnails of images that pages show small."""
    from PIL import Image

    _thumbs.clear()
    wanted = set()
    for page in files.documentation_pages():
        with open(page.abs_src_path, encoding="utf-8") as fh:
            for src, attrs in _PAGE_IMAGE.findall(fh.read()):
                if page.src_uri in _GALLERY_PAGES or _shown_small(attrs):
                    wanted.add(posixpath.normpath(posixpath.join(posixpath.dirname(page.src_uri), src)))
    cache = os.path.join(_repo_root, "build", "site-thumbs")
    for rel in sorted(wanted):
        full = files.get_file_from_path(rel)
        if full is None:
            continue  # the strict build reports the missing image
        thumb_rel = "images/thumbs/" + posixpath.splitext(rel[len("images/"):])[0] + ".jpg"
        dest = os.path.join(cache, thumb_rel.replace("/", os.sep))
        if not os.path.exists(dest) or os.path.getmtime(dest) < os.path.getmtime(full.abs_src_path):
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            with Image.open(full.abs_src_path) as im:
                im = im.convert("RGB")
                if im.width > THUMB_WIDTH:
                    im = im.resize((THUMB_WIDTH, round(im.height * THUMB_WIDTH / im.width)), Image.LANCZOS)
                im.save(dest + ".tmp", "JPEG", quality=85, optimize=True, progressive=True)
            os.replace(dest + ".tmp", dest)
        files.append(File(thumb_rel, cache, config.site_dir, config.use_directory_urls))
        _thumbs[full.url] = files.get_file_from_path(thumb_rel).url


def _add_samples(files, config):
    """Pack the sample scenes and publish the zips."""
    from mkdocs.exceptions import PluginError

    tools = os.path.join(_repo_root, "tools")
    if tools not in sys.path:
        sys.path.append(tools)
    import package_samples

    cache = os.path.join(_repo_root, "build", "site-samples")
    _samples.clear()
    try:
        _samples.update(package_samples.pack(config.extra["version"], Path(cache, _SAMPLES_FOLDER), Path(_repo_root)))
    except package_samples.PackError as e:
        raise PluginError("package_samples.py: " + str(e))
    for archive in _samples.values():
        files.append(File("%s/%s" % (_SAMPLES_FOLDER, archive.name), cache, config.site_dir, config.use_directory_urls))


def _size(count):
    return "%.1f MB" % (count / 1e6) if count >= 1e6 else "%d KB" % max(1, round(count / 1e3))


def _sample_button(m, page_src):
    """The download button of a sample scene, as a Markdown link, which MkDocs checks and makes relative."""
    archive = _samples.get(m.group(1))
    if archive is None:
        _log.warning("%s has a button for the sample scene %s, which does not exist", page_src, m.group(1))
        return ""
    target = posixpath.relpath("%s/%s" % (_SAMPLES_FOLDER, archive.name), posixpath.dirname(page_src))
    text = "Download all" if m.group(1) == "all" else "Download"
    return '<span class="pr-downloads pr-sample">[%s (%s)](%s){ .pr-sb title="%s" }</span>' % (
        text, _size(archive.stat().st_size), target, archive.name)


def _tracked_docs():
    """The docs-relative paths git tracks, or None outside a git checkout."""
    global _tracked
    try:
        out = subprocess.run(["git", "ls-files", "-z", "--", _docs_rel], cwd=_repo_root,
                             capture_output=True, check=True).stdout.decode("utf-8")
    except (OSError, subprocess.CalledProcessError):
        _tracked = None
        return None
    prefix = _docs_rel + "/"
    _tracked = {p[len(prefix):] for p in out.split("\0") if p.startswith(prefix)}
    return _tracked


def _dest(name, directory_urls):
    if name == "index.md" or name.endswith("/index.md"):
        return name[:-3] + ".html"
    base = name[:-3]
    return base + "/index.html" if directory_urls else base + ".html"


def _url(dest_uri, directory_urls):
    url = dest_uri
    if url == "index.html":
        return ""
    if directory_urls and url.endswith("/index.html"):
        url = url[: -len("index.html")]
    return url


def _github(page_src, target):
    """Rewrite one link target, or return it unchanged."""
    if re.match(r"([a-z][a-z0-9+.-]*:|#|/)", target, re.I):
        return target
    path, hash_, anchor = target.partition("#")
    if not path:
        return target
    virtual = posixpath.normpath(posixpath.join(posixpath.dirname(page_src), path))
    if virtual in _included:
        return target
    repo_path = posixpath.normpath(posixpath.join(_docs_rel, virtual))
    full = os.path.join(_repo_root, repo_path.replace("/", os.sep))
    if not os.path.exists(full):
        return target
    if _tracked is not None and virtual not in _tracked and repo_path.startswith(_docs_rel + "/"):
        return target  # an untracked document has no page on GitHub
    kind = "tree" if os.path.isdir(full) else "blob"
    return "%s/%s/%s/%s%s%s" % (GITHUB, kind, BRANCH, repo_path, hash_, anchor)


# Pages that are a file from the repository root (their own source is a stub): its
# links are written relative to the root, so `docs/x.md` means this site's x.md.
_ROOT_PAGES = {"site/changelog.md": "CHANGELOG.md"}


def _from_root(target):
    m = re.match(r"docs/([^#]+)(#.*)?$", target)
    if m and m.group(1) in _included:
        return "../" + m.group(1) + (m.group(2) or "")
    if m and os.path.exists(os.path.join(_repo_root, "docs", m.group(1).replace("/", os.sep))):
        return "%s/blob/%s/docs/%s%s" % (GITHUB, BRANCH, m.group(1), m.group(2) or "")
    # Any other file of the repository (assets/ATTRIBUTION.md, LICENSE): its page on GitHub.
    path, hash_, anchor = target.partition("#")
    if path and not re.match(r"([a-z][a-z0-9+.-]*:|/)", path, re.I):
        full = os.path.join(_repo_root, path.replace("/", os.sep))
        if os.path.exists(full):
            kind = "tree" if os.path.isdir(full) else "blob"
            return "%s/%s/%s/%s%s%s" % (GITHUB, kind, BRANCH, posixpath.normpath(path), hash_, anchor)
    return target


def on_page_markdown(markdown, page, config, files):
    base = page.file.src_uri
    for mark, viewer_only in ((_DOWNLOADS_MARK, False), (_VIEWER_DOWNLOADS_MARK, True)):
        if mark in markdown:
            markdown = markdown.replace(mark, downloads_html(config.extra["version"], _repo_root_of(config), viewer_only))
    if base == _SAMPLES_PAGE:
        for name in sorted(_samples.keys() - set(_SAMPLE_MARK.findall(markdown))):
            _log.warning("%s has no button for the sample scene %s (<!-- sample: %s -->)", base, name, name)
    markdown = _SAMPLE_MARK.sub(lambda m: _sample_button(m, base), markdown)
    if base in _ROOT_PAGES:
        # Read the file here, so that its links are rewritten with the page's.
        with open(os.path.join(_repo_root, _ROOT_PAGES[base]), encoding="utf-8") as fh:
            markdown = fh.read()
        markdown =_INLINE.sub(lambda m: m.group(1) + _from_root(m.group(2)) + m.group(3), markdown)

    def inline(m):
        return m.group(1) + _github(base, m.group(2)) + m.group(3)

    def refdef(m):
        return m.group(1) + _github(base, m.group(2))

    markdown = _INLINE.sub(inline, markdown)
    return _REFDEF.sub(refdef, markdown)


def _image_size(path):
    """(width, height) from the header of a PNG, JPEG or WebP file, or None."""
    with open(path, "rb") as fh:
        data = fh.read()
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return struct.unpack(">II", data[16:24])
    if data[:4] == b"RIFF" and data[8:12] == b"WEBP":
        kind = data[12:16]
        if kind == b"VP8 ":
            width, height = struct.unpack("<HH", data[26:30])
            return width & 0x3FFF, height & 0x3FFF
        if kind == b"VP8L":
            bits = struct.unpack("<I", data[21:25])[0]
            return (bits & 0x3FFF) + 1, (bits >> 14 & 0x3FFF) + 1
        if kind == b"VP8X":
            return (int.from_bytes(data[24:27], "little") + 1,
                    int.from_bytes(data[27:30], "little") + 1)
    if data[:2] == b"\xff\xd8":
        at = 2
        while at + 9 < len(data) and data[at] == 0xFF:
            marker, length = data[at + 1], struct.unpack(">H", data[at + 2:at + 4])[0]
            # Start of frame; C4, C8 and CC are other segments.
            if 0xC0 <= marker <= 0xCF and marker not in (0xC4, 0xC8, 0xCC):
                height, width = struct.unpack(">HH", data[at + 5:at + 9])
                return width, height
            at += 2 + length
    return None


_IMG = re.compile(r"<img\b[^>]*>")
_VIDEO = re.compile(r"<video\b[^>]*>")
_SOURCE = re.compile(r"<source\b[^>]*>")
_VIDEO_ELEMENT = re.compile(r"<video\b[^>]*>.*?</video>", re.S)
# An image that is not yet a link: not in a link, not a comparison image (the
# slider has its own control), and a picture file.
_LOOSE_IMG = re.compile(r'<a\b[^>]*>.*?</a>|<span class="pr-compare__item"><img\b[^>]*>|<img\b[^>]*>', re.S)
_FIGURE = re.compile(r"<figure(?P<attrs>[^>]*)>(?P<body>.*?)</figure>", re.S)
_TABLE = re.compile(r"<table>.*?</table>", re.S)
_CODE = re.compile(r"(<code>)([^<]+)(</code>)")


def _attr(tag, name):
    m = re.search(r'\s%s="([^"]*)"' % name, tag)
    return m.group(1) if m else None


def _ratio(img):
    width, height = _attr(img, "width"), _attr(img, "height")
    return "%.4f" % (int(width) / int(height)) if width and height else "1.7778"


def _with_thumb(tag, page_url):
    """The image tag with its thumbnail, if there is one. The link around it opens the full image."""
    src = _attr(tag, "src")
    thumb = _thumbs.get(posixpath.normpath(posixpath.join(page_url or ".", src)))
    return tag.replace(' src="%s"' % src, ' src="%s"' % posixpath.relpath(thumb, page_url or "."), 1) if thumb else tag


def _figure(m, page_url=None):
    attrs, body = m.group("attrs"), m.group("body")
    images = _IMG.findall(body)
    if not images:
        # A video does not open in the viewer; it only needs its ratio for the row layout.
        video = _VIDEO.search(body)
        if video:
            return '<figure%s style="--pr-r:%s">%s</figure>' % (attrs, _ratio(video.group(0)), body)
        return m.group(0)
    if "pr-compare" in attrs:
        def item(im):
            return ('<span class="pr-compare__item">%s<span class="pr-compare__label">%s</span></span>'
                    % (im.group(0), _attr(im.group(0), "data-label") or ""))
        body = _IMG.sub(item, body)
    else:
        def link(im):
            tag, src = im.group(0), _attr(im.group(0), "src")
            if page_url is not None:
                tag = _with_thumb(tag, page_url)
            return '<a class="pr-gallery__open" href="%s">%s</a>' % (src, tag)
        body = _IMG.sub(link, body)
    body = re.sub(r"<br />\s*(?=<figcaption)", "", body)  # left by md_in_html
    return '<figure%s style="--pr-r:%s">%s</figure>' % (attrs, _ratio(images[0]), body)


def _flag(m):
    # Browsers break after any hyphen, "--" included: keep a short flag whole,
    # and the first word of a long one.
    flag = m.group(0)
    end = len(flag) if len(flag) <= 16 else flag.index("-", 2) + 1
    return '<span class="pr-flag">%s</span>%s' % (flag[:end], flag[end:])


def _breakable(m):
    # A name too long for a narrow column breaks after a separator, not inside a word.
    text = m.group(2)
    if max(map(len, text.split()), default=0) > 14:
        text = re.sub(r"(?<!^prism)(::|[/:_.,=|])(?=[^\s/:_.,=|])", r"\1<wbr>", text)
        # And between the words of a long camelCase name.
        text = re.sub(r"\w{18,}", lambda n: re.sub(r"(?<=[a-z])(?=[A-Z])", "<wbr>", n.group(0)), text)
    text = re.sub(r"(?<![\w-])--[a-z]+(?:-[a-z]+)+", _flag, text)
    return m.group(1) + text + m.group(3)


def _open_link(m, page_url):
    # Every picture in a page opens full size in the viewer (prism.js).
    tag = m.group(0)
    src = _attr(tag, "src") if tag.startswith("<img") else None
    if not src or not re.search(r"\.(?:png|jpe?g|webp)$", src, re.I):
        return tag
    if _shown_small(tag):
        tag = _with_thumb(tag, page_url)
    return '<a class="pr-gallery__open" href="%s">%s</a>' % (src, tag)


def _video(m, page):
    """A video of a page with controls; warns about files that the site does not have."""
    tag = m.group(0)
    video = _VIDEO.match(tag).group(0)
    for src in [_attr(video, "poster"), _attr(video, "src")] + [_attr(t, "src") for t in _SOURCE.findall(tag)]:
        if src and posixpath.normpath(posixpath.join(page.url or ".", src)) not in _sources:
            _log.warning("%s shows the video file %s, which the site does not have", page.file.src_uri, src)
    if not re.search(r"\scontrols\b", video):
        tag = tag.replace("<video", "<video controls", 1)
    return tag


def on_page_content(html, page, config, files):
    if page.file.src_uri == "site/get-started/install.md":
        # The version beside the Download heading, added after the table of contents is built.
        html = html.replace('<h2 id="download">Download',
                            '<h2 id="download">Download <span class="pr-version">v%s</span>' % config.extra["version"], 1)
    def size(m):
        tag = m.group(0)
        width, height = _attr(tag, "width"), _attr(tag, "height")
        if height:
            return tag
        url = posixpath.normpath(posixpath.join(page.url or ".", _attr(tag, "src") or ""))
        found = _image_size(_sources[url]) if url in _sources else None
        if width:
            # Shown at a width of its own: the height keeps its place on the page, and the viewer needs the file's size.
            return tag if not found else tag[:4] + ' height="%d" data-size="%dx%d"' % (
                (round(int(width) * found[1] / found[0]),) + tuple(found)) + tag[4:]
        return tag[:4] + ' width="%d" height="%d"' % found + tag[4:] if found else tag

    html = _IMG.sub(size, html)
    # md_in_html leaves a line break on each side of a raw video tag in a figure.
    html = re.sub(r"<br />\s*(?=<video)|(?<=</video>)\s*<br />", "", html)
    if "pr-gallery" in html:
        html = _FIGURE.sub(lambda m: _figure(m, page.url), html)
    else:
        html = _FIGURE.sub(lambda m: _figure(m) if "pr-compare" in m.group("attrs") else m.group(0), html)
    html = _LOOSE_IMG.sub(lambda m: _open_link(m, page.url), html)
    html = _VIDEO_ELEMENT.sub(lambda m: _video(m, page), html)
    return _TABLE.sub(lambda m: _CODE.sub(_breakable, m.group(0)), html)
