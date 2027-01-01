# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""JSON discovery CLI over the same AgentSockets code as the MCP server."""

from __future__ import annotations

import argparse
import json
import sys
from typing import Any, Sequence

from .protocol import AgentSocketError, AgentSockets


def _label_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--project", help="explicit project label (exact match)")
    parser.add_argument("--role", help="explicit role label (exact match)")
    parser.add_argument("--agent", help="explicit agent label (exact match)")


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="konsole-agent-discover",
        description="Discover Konsole Agent Sockets sessions by explicit project/role/agent labels.",
    )
    subparsers = parser.add_subparsers(dest="command", required=True)
    list_parser = subparsers.add_parser("list", help="list matching discovery entries as JSON")
    _label_arguments(list_parser)
    resolve_parser = subparsers.add_parser(
        "resolve",
        help="resolve labels to exactly one live session as JSON; ambiguous matches are errors",
    )
    _label_arguments(resolve_parser)
    subparsers.add_parser(
        "inventory",
        help="read-only metadata-only inventory contract (no socket connections or terminal reads)",
    )
    revalidate_parser = subparsers.add_parser(
        "revalidate",
        help="revalidate one absolute inventory path and its expected identity without sockets",
    )
    revalidate_parser.add_argument("--path", required=True, help="absolute session directory path from inventory")
    revalidate_parser.add_argument("--identity", required=True, help="expected identity from the inventory row")
    return parser


def _print_json(value: Any) -> None:
    """Write strict UTF-8 JSON even for corrupt surrogate metadata/paths."""
    text = json.dumps(value, ensure_ascii=False, indent=2)
    # backslashreplace turns any residual lone surrogate into a valid JSON
    # \uXXXX escape while leaving normal Unicode (Cyrillic, emoji, ...) intact.
    print(text.encode("utf-8", "backslashreplace").decode("utf-8"))


def _error_payload(error: AgentSocketError, candidates: list[dict[str, Any]] | None = None) -> dict[str, Any]:
    payload: dict[str, Any] = {"error": error.code, "message": error.message}
    if candidates is not None:
        payload["candidates"] = candidates
    return payload


def _summary(target: Any) -> dict[str, Any]:
    return {
        "session": target.name,
        "name": target.session_name,
        "instanceId": target.instance_id,
        "identity": target.identity,
        "live": True,
        "labels": target.labels,
        "animal": target.animal,
        "path": str(target.directory),
        "title": target.title,
        "cwd": target.cwd,
    }


def main(argv: Sequence[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    client = AgentSockets()
    try:
        if args.command == "list":
            result: Any = client.list_sessions(project=args.project, role=args.role, agent=args.agent)
        elif args.command == "inventory":
            result = client.inventory()
            _print_json(result)
            return 0
        elif args.command == "revalidate":
            result = client.revalidate_path(args.path, args.identity)
            _print_json(result)
            return 0 if result.get("valid") else 1
        else:
            try:
                result = _summary(
                    client.resolve_labels(project=args.project, role=args.role, agent=args.agent)
                )
            except AgentSocketError as error:
                _print_json(_error_payload(error, error.candidates))
                return 1
    except AgentSocketError as error:
        _print_json(_error_payload(error))
        return 1
    _print_json(result)
    return 0


if __name__ == "__main__":
    sys.exit(main())
