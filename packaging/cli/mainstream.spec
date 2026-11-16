# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from pathlib import Path

ROOT = Path(SPECPATH).parents[1]
CLI = ROOT / "tools" / "mainstream_cli"

analysis = Analysis(
    [str(ROOT / "mainstream")],
    pathex=[str(CLI)],
    datas=[(str(CLI / "mainstream_cli" / "templates"), "mainstream_cli/templates")],
)
archive = PYZ(analysis.pure)
EXE(
    archive,
    analysis.scripts,
    analysis.binaries,
    analysis.datas,
    name="mainstream",
    console=True,
)
