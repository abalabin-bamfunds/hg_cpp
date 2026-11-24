from pathlib import Path
import sys
import tomllib

DOCS = Path(__file__).resolve().parent
ROOT = DOCS.parents[1]
sys.path.insert(0, str(DOCS.parent / "tools"))

from example_sources import collect_examples, write_downloads


def generate_example_downloads(app):
    """Build downloads from the same collected sources as the example checker."""
    write_downloads(collect_examples(ROOT), DOCS)


def setup(app):
    app.connect("builder-inited", generate_example_downloads)
    return {"parallel_read_safe": True}


project = "HG"
release = tomllib.loads((ROOT / "pyproject.toml").read_text())["project"]["version"]

extensions = ["myst_parser", "sphinxcontrib.mermaid", "sphinx_design", "sphinx_copybutton"]
copybutton_selector = "div:not(.highlight-text) > div.highlight > pre"
source_suffix = {".md": "markdown"}
root_doc = "index"

exclude_patterns = ["_generated/**"]
nitpicky = True
myst_heading_anchors = 3
myst_enable_extensions = ["colon_fence"]
myst_fence_as_directive = ["mermaid"]
mermaid_height = "auto"

html_theme = "furo"
html_title = "HG documentation"
html_show_copyright = False
html_theme_options = {"navigation_with_keys": True}
html_static_path = ["_static"]
html_css_files = ["documentation.css"]
html_js_files = ["target-tabs.js"]
