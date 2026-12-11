#!/usr/bin/env python3
"""Regenerates src/config_template.hpp from config.ini (run from the repo root)."""
import pathlib

root = pathlib.Path(__file__).resolve().parent.parent
src = (root / "config.ini").read_text(encoding="ascii")
out = (
    "// Generated from config.ini by tools/embed_config.py. Do not edit by hand.\n"
    "#pragma once\n\nnamespace opentb {\n"
    'inline constexpr char kConfigTemplate[] = R"INI('
    + src
    + ')INI";\n}  // namespace opentb\n'
)
(root / "src" / "config_template.hpp").write_text(out, encoding="ascii", newline="\n")
