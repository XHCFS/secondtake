import re
from pathlib import Path

import pytest

ROOT = Path(__file__).parent.parent


def code(name):
    return "\n".join(re.findall(r"^```python\n(.*?)^```", (ROOT / name).read_text(), re.M | re.S))


@pytest.mark.parametrize("name", ["README.md", "docs/index.md", "docs/guide.md"])
def test_examples(name, tmp_path, monkeypatch):
    """Runs every example of a page in order, as printed, on the movie of docs/index.md."""
    monkeypatch.chdir(tmp_path)
    exec(re.search(r"^```python\n(.*?)^```", (ROOT / "docs/index.md").read_text(), re.M | re.S)[1], {})
    exec(code(name), {})


def test_changelog_has_the_version():
    version = re.search(r'^version = "(.*)"', (ROOT / "pyproject.toml").read_text(), re.M)[1]
    assert f"## {version}" in (ROOT / "CHANGELOG.md").read_text()
    assert f"\nversion: {version}\n" in (ROOT / "CITATION.cff").read_text()
