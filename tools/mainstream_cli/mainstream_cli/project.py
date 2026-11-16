# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import shutil
import tomllib
from dataclasses import dataclass
from importlib import resources
from pathlib import Path

from .util import CliError


@dataclass(frozen=True)
class Project:
    root: Path
    config: Path
    template: str
    name: str


def create_project(path: Path, template: str, source: str | None = None) -> Project:
    path = path.expanduser().resolve()
    if path.exists() and any(path.iterdir()):
        raise CliError(f"Destination is not empty: {path}. Choose a new or empty directory.")
    source_tree = resources.files("mainstream_cli").joinpath("templates", template)
    if not source_tree.is_dir():
        raise CliError(f"Unknown project template: {template}", 2)
    try:
        with resources.as_file(source_tree) as template_dir:
            shutil.copytree(template_dir, path, dirs_exist_ok=True)
    except Exception:
        if path.exists() and not any(path.iterdir()):
            path.rmdir()
        raise
    if source:
        config_path = path / "pipeline.txt"
        content = config_path.read_text()
        if "uri=" in content:
            lines = [
                f"uri={source}" if line.startswith("uri=") else line
                for line in content.splitlines()
            ]
            config_path.write_text("\n".join(lines) + "\n")
        else:
            content = content.replace(
                "[streammux]", f"[source0]\nenable=1\ntype=2\nuri={source}\n\n[streammux]", 1
            )
            config_path.write_text(content)
    return Project(path, path / "pipeline.txt", template, path.name)


def load_project(path: Path, config: str | None = None) -> Project:
    root = path.expanduser().resolve()
    if root.is_file():
        root = root.parent
    if config:
        config_path = Path(config).expanduser()
        if not config_path.is_absolute():
            config_path = root / config_path
        if not config_path.is_file():
            raise CliError(f"Config not found: {config_path}")
        return Project(root, config_path.resolve(), "external", root.name)
    manifest = root / "mainstream.toml"
    if not manifest.is_file():
        candidates = sorted(
            path for path in root.glob("*") if path.suffix in (".txt", ".yml", ".yaml")
        )
        if len(candidates) == 1:
            return Project(root, candidates[0].resolve(), "external", root.name)
        raise CliError(
            f"No mainstream.toml in {root}. Pass --config FILE or run `mainstream migrate {root} --apply`."
        )
    try:
        data = tomllib.loads(manifest.read_text())
        project = data["project"]
        relative_config = project["config"]
        template = project.get("template", "external")
        name = project.get("name", root.name)
    except (KeyError, TypeError, tomllib.TOMLDecodeError) as exc:
        raise CliError(f"Invalid {manifest}: {exc}") from exc
    config_path = (root / relative_config).resolve()
    if not config_path.is_file():
        raise CliError(f"Project config not found: {config_path}")
    return Project(root, config_path, template, name)
