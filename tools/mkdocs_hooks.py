"""MkDocs hook: links from the docs to files of the repository.

The pages link to source files with relative paths (../app/src/ble/adv.c), so
the links work when the Markdown is read on GitHub or in an editor. MkDocs
cannot resolve such links (the target is outside docs/), so on the built site
they are rewritten to GitHub URLs. Links inside docs/ are left alone and are
still checked by "mkdocs build --strict".
"""

import posixpath
import re

LINK = re.compile(r"\]\((?P<path>\.\./[^)#\s]*)(?P<anchor>#[^)\s]*)?\)")


def on_page_markdown(markdown, page, config, files):
    repo_url = (config.get("repo_url") or "").rstrip("/")
    ref = (config.get("extra") or {}).get("repo_ref", "main")
    page_dir = posixpath.dirname(page.file.src_uri)

    def rewrite(match):
        target = posixpath.normpath(posixpath.join(page_dir, match.group("path")))
        if not target.startswith(".."):
            return match.group(0)  # points into docs/
        repo_path = posixpath.normpath(posixpath.join("docs", page_dir, match.group("path")))
        kind = "tree" if match.group("path").endswith("/") else "blob"
        return "](%s/%s/%s/%s%s)" % (repo_url, kind, ref, repo_path, match.group("anchor") or "")

    return LINK.sub(rewrite, markdown)
