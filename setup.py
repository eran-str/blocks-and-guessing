"""Compiles squares.c while the package is built. Everything else is in pyproject.toml."""
import re
import runpy
from pathlib import Path

from setuptools import Distribution, setup
from setuptools.command.bdist_wheel import bdist_wheel
from setuptools.command.build_py import build_py

HERE = Path(__file__).resolve().parent
C = runpy.run_path(str(HERE / "blocks_and_guessing" / "compile_c.py"))


def readme():
    """README.md for PyPI, where links to files of the repository need the full address."""
    text, repository = (HERE / "README.md").read_text(encoding="utf-8"), "eran-str/blocks-and-guessing"
    text = re.sub(r"\]\((images/)", rf"](https://raw.githubusercontent.com/{repository}/main/\1", text)
    return re.sub(r"\]\((?!https?:|#)", rf"](https://github.com/{repository}/blob/main/", text)


class Build(build_py):
    def run(self):
        super().run()
        if not self.editable_mode:
            C["compile_c"](Path(self.build_lib).resolve() / "blocks_and_guessing" / C["NAME"])


class Wheel(bdist_wheel):
    """The C code does not use the Python interface, so one package serves every Python 3 on this system."""

    def get_tag(self):
        return "py3", "none", super().get_tag()[2]


class Compiled(Distribution):
    def has_ext_modules(self):
        return True


setup(
    distclass=Compiled,
    cmdclass={"build_py": Build, "bdist_wheel": Wheel},
    long_description=readme(),
    long_description_content_type="text/markdown",
)
