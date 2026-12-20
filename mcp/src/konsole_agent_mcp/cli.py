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
        help="resolve labels to exactly one live session as JSON; ambiguous or replaced sessions are errors",
    )
    _label_arguments(resolve_parser)
    return parser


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
        else:
            try:
                result = _summary(
                    client.resolve_labels(project=args.project, role=args.role, agent=args.agent)
                )
            except AgentSocketError as error:
                candidates = None
                if error.code == "ambiguous-session":
                    candidates = [
                        record
                        for record in client.list_sessions(
                            project=args.project,
                            role=args.role,
                            agent=args.agent,
                        )
                        if record.get("live") and not record.get("stale")
                    ]
                print(json.dumps(_error_payload(error, candidates), ensure_ascii=False, indent=2))
                return 1
    except AgentSocketError as error:
        print(json.dumps(_error_payload(error), ensure_ascii=False, indent=2))
        return 1
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
