"""Reject MAO test scripts that can flash a Windows console window.

This is intentionally a small source check.  It protects the test harness
itself, where a newly added ``subprocess.run`` or ``Popen`` call is otherwise
easy to miss during review.
"""
from __future__ import annotations

import argparse
import ast
import json
import sys
from pathlib import Path

SUBPROCESS_CALLS = {"run", "Popen", "check_output", "check_call", "call"}


def _dict_names_with_creationflags(tree: ast.AST) -> set[str]:
    names: set[str] = {"WINDOWLESS_SUBPROCESS_KWARGS"}
    aliases: dict[str, str] = {}
    for node in ast.walk(tree):
        if not isinstance(node, (ast.Assign, ast.AnnAssign)):
            continue
        value = node.value
        if not isinstance(value, ast.Dict):
            if isinstance(value, ast.Name):
                targets = node.targets if isinstance(node, ast.Assign) else [node.target]
                for target in targets:
                    if isinstance(target, ast.Name):
                        aliases[target.id] = value.id
            continue
        keys = {key.value for key in value.keys if isinstance(key, ast.Constant)}
        if "creationflags" not in keys:
            continue
        targets = node.targets if isinstance(node, ast.Assign) else [node.target]
        for target in targets:
            if isinstance(target, ast.Name):
                names.add(target.id)
    # ``verify.py`` aliases the shared policy as ``hidden``.  Resolve aliases
    # transitively so the guard remains useful without prescribing a variable
    # name to every test script.
    changed = True
    while changed:
        changed = False
        for alias, source in aliases.items():
            if source in names and alias not in names:
                names.add(alias)
                changed = True
    return names


def violations(paths: list[Path]) -> list[str]:
    errors: list[str] = []
    for path in paths:
        tree = ast.parse(path.read_text(encoding="utf8"), filename=str(path))
        guarded_names = _dict_names_with_creationflags(tree)
        for node in ast.walk(tree):
            if not isinstance(node, ast.Call) or not isinstance(node.func, ast.Attribute):
                continue
            if node.func.attr not in SUBPROCESS_CALLS:
                continue
            owner = node.func.value
            if not isinstance(owner, ast.Name) or owner.id != "subprocess":
                continue
            has_creationflags = any(keyword.arg == "creationflags" for keyword in node.keywords)
            has_guarded_expansion = any(
                keyword.arg is None
                and isinstance(keyword.value, ast.Name)
                and keyword.value.id in guarded_names
                for keyword in node.keywords
            )
            if not has_creationflags and not has_guarded_expansion:
                errors.append(f"{path}:{node.lineno}: subprocess.{node.func.attr} lacks CREATE_NO_WINDOW policy")
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", nargs="*", type=Path)
    args = parser.parse_args(argv)
    paths = args.paths or [Path(__file__).with_name("verify.py"), Path(__file__).with_name("test_release_verify.py")]
    errors = violations(paths)
    print(json.dumps({"ok": not errors, "checked": [str(path) for path in paths], "violations": errors}))
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
