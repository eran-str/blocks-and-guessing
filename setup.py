"""Compiles squares.c while the package is built. Everything else is in pyproject.toml."""
import runpy
from pathlib import Path

from setuptools import Distribution, setup
from setuptools.command.bdist_wheel import bdist_wheel
from setuptools.command.build_py import build_py

C = runpy.run_path(str(Path(__file__).resolve().parent / "blocks_and_guessing" / "compile_c.py"))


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


setup(distclass=Compiled, cmdclass={"build_py": Build, "bdist_wheel": Wheel})
