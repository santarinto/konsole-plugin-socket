# SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com>
# SPDX-License-Identifier: GPL-2.0-or-later
"""Client for the Konsole Agent Sockets protocol.

The module talks to the Unix sockets created by the Konsole plugin. It never
imports Konsole: the only contract is ``meta.json`` plus the newline-delimited
JSON frames on the ``in`` and ``out`` channels.
"""

from __future__ import annotations

import errno
import json
import math
import os
import re
import select
import shutil
import socket
import stat
import subprocess
import time
import unicodedata
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Iterable

MAX_FRAME_SIZE = 8 * 1024 * 1024
MAX_META_BYTES = 1024 * 1024
MAX_RESPONSE_CHARS = 200_000
INVENTORY_VERSION = 1
INVENTORY_AVAILABILITY_BASIS = "metadata-only"
MAX_LINES = 2_000
MAX_COMMAND_TIMEOUT = 600.0
CONNECT_TIMEOUT = 2.0
READ_TIMEOUT = 2.0
# How long send_text waits for the plugin to accept the text before Enter.
ACK_TIMEOUT = 2.0
BUSY_RETRY_TIMEOUT = 0.5
BUSY_RETRY_DELAY = 0.05

KNOWN_KEYS = (
    "enter",
    "tab",
    "escape",
    "backspace",
    "up",
    "down",
    "left",
    "right",
    "home",
    "end",
    "pageup",
    "pagedown",
    "ctrl-c",
    "ctrl-d",
    "ctrl-z",
)

_KNOWN_KEYS = frozenset(KNOWN_KEYS)

_SURROGATE_START = 0xD800
_SURROGATE_END = 0xDFFF


def _has_surrogate(text: str) -> bool:
    return any(_SURROGATE_START <= ord(character) <= _SURROGATE_END for character in text)


def _safe_text(text: str) -> str:
    """Replace lone surrogates with U+FFFD; normal Unicode is unchanged."""
    if not _has_surrogate(text):
        return text
    return "".join(
        "\ufffd"
        if _SURROGATE_START <= ord(character) <= _SURROGATE_END
        else character
        for character in text
    )


def _sanitize_output(value: Any) -> Any:
    if isinstance(value, str):
        return _safe_text(value)
    if isinstance(value, list):
        return [_sanitize_output(item) for item in value]
    if isinstance(value, tuple):
        return [_sanitize_output(item) for item in value]
    if isinstance(value, dict):
        return {
            _safe_text(key) if isinstance(key, str) else key: _sanitize_output(item)
            for key, item in value.items()
        }
    return value


class AgentSocketError(Exception):
    """A protocol, permission or session error with a stable machine code."""

    def __init__(
        self,
        code: str,
        message: str,
        *,
        candidates: list[dict[str, Any]] | None = None,
        os_errno: int | None = None,
    ):
        self.message = _safe_text(message)
        super().__init__(self.message)
        self.code = code
        self.candidates = candidates
        self.os_errno = os_errno

    def as_dict(self) -> dict[str, str]:
        return {"error": self.code, "message": self.message}


def runtime_root() -> Path:
    base = os.environ.get("XDG_RUNTIME_DIR")
    if not base:
        base = f"/run/user/{os.getuid()}"
    return Path(base) / "konsole-agent"


def _truncate(text: str, limit: int = MAX_RESPONSE_CHARS) -> tuple[str, bool]:
    if len(text) <= limit:
        return text, False
    removed = len(text) - limit
    return text[:limit] + f"\n… [truncated {removed} characters]", True


def _truncate_tail(text: str, limit: int = MAX_RESPONSE_CHARS) -> tuple[str, bool]:
    """Keep the end of long command output: the newest lines matter most."""
    if len(text) <= limit:
        return text, False
    removed = len(text) - limit
    return f"… [truncated {removed} characters]\n" + text[-limit:], True


def _is_control(character: str) -> bool:
    if unicodedata.category(character) in ("Cc", "Cs"):
        return True
    code = ord(character)
    return 0x202A <= code <= 0x202E or 0x2066 <= code <= 0x2069


LABEL_KEYS = ("project", "role", "agent")
MAX_LABEL_LENGTH = 128
MAX_INSTANCE_ID_LENGTH = 128
_BAD_LABEL_CODEPOINTS = frozenset({0x061C, 0x200E, 0x200F, 0x2028, 0x2029})


def _is_qt_space(character: str) -> bool:
    """Whitespace trimmed by QString::trimmed (not U+001C..U+001F)."""
    if character in "\t\n\v\f\r" or character == "\u0085":
        return True
    return unicodedata.category(character) in ("Zs", "Zl", "Zp")


def _trim_label(value: str) -> str:
    start = 0
    end = len(value)
    while start < end and _is_qt_space(value[start]):
        start += 1
    while end > start and _is_qt_space(value[end - 1]):
        end -= 1
    return value[start:end]


def _utf16_length(text: str) -> int:
    """Length in UTF-16 code units, matching QString::size()."""
    return sum(2 if ord(character) > 0xFFFF else 1 for character in text)


def _normalize_label(value: Any) -> str | None:
    """Validate an explicit discovery label; mirrors AgentRuntime::normalizeLabel."""
    if not isinstance(value, str):
        return None
    text = _trim_label(value)
    if not text or _utf16_length(text) > MAX_LABEL_LENGTH:
        return None
    if any(_is_control(character) or ord(character) in _BAD_LABEL_CODEPOINTS for character in text):
        return None
    return text


def _inventory_timestamp() -> str:
    """UTC ISO-8601 timestamp for one inventory snapshot."""
    return datetime.now(timezone.utc).isoformat(timespec="milliseconds").replace("+00:00", "Z")


def _meta_animal(meta: dict[str, Any]) -> str | None:
    """Nullable structured animal label; legacy/absent/invalid metadata yields None."""
    raw = meta.get("animal")
    if raw is None:
        return None
    return _normalize_label(raw)


def _valid_instance_id(value: Any) -> str | None:
    """Return a usable instanceId string, or None for invalid values."""
    if not isinstance(value, str) or not value:
        return None
    if value != _trim_label(value) or _utf16_length(value) > MAX_INSTANCE_ID_LENGTH:
        return None
    if any(_is_control(character) or ord(character) in _BAD_LABEL_CODEPOINTS for character in value):
        return None
    return value


def _meta_instance_id(meta: dict[str, Any]) -> str | None:
    """Validate present instanceId; absent/null is legacy, invalid value raises.

    The plugin writes an instanceId for every current enabled-socket lifetime.
    Old metadata has no instanceId (or explicit null); that is handled by the
    documented legacy-pid fallback. Any other value (object/array/number/bool,
    empty/whitespace/control/too-long string) is malformed metadata and must
    never be coerced into an identity string.
    """
    if "instanceId" not in meta or meta["instanceId"] is None:
        return None
    value = _valid_instance_id(meta["instanceId"])
    if value is None:
        raise AgentSocketError(
            "protocol",
            "meta.json instanceId must be a non-empty string of at most "
            f"{MAX_INSTANCE_ID_LENGTH} UTF-16 code units without control, bidi or surrogate characters, "
            "or absent/null for legacy metadata",
        )
    return value


def _meta_labels(meta: dict[str, Any]) -> dict[str, str]:
    raw = meta.get("labels")
    if not isinstance(raw, dict):
        return {}
    labels: dict[str, str] = {}
    for key in LABEL_KEYS:
        normalized = _normalize_label(raw.get(key))
        if normalized is not None:
            labels[key] = normalized
    return labels


def _normalize_label_filters(
    project: str | None = None,
    role: str | None = None,
    agent: str | None = None,
) -> dict[str, str]:
    filters: dict[str, str] = {}
    for key, value in (("project", project), ("role", role), ("agent", agent)):
        if value is None:
            continue
        normalized = _normalize_label(value)
        if normalized is None:
            raise AgentSocketError(
                "bad-request",
                f"label filter {key!r} must be a non-empty label of at most "
                f"{MAX_LABEL_LENGTH} UTF-16 code units without control, bidi, surrogate or line-separator characters",
            )
        filters[key] = normalized
    return filters


_PASTE_END = "\x1b[201~"


def strip_paste_terminators(text: str) -> str:
    """Remove every ESC[201~, including terminators formed by a removal.

    Mirrors the plugin (``AgentProtocol::pasteSafeText``): the same fixed point,
    linear in the input.
    """
    result: list[str] = []
    for character in text:
        result.append(character)
        if len(result) >= len(_PASTE_END) and "".join(result[-len(_PASTE_END) :]) == _PASTE_END:
            del result[-len(_PASTE_END) :]
    return "".join(result)


def _validate_text(text: str) -> None:
    # Paste terminators are stripped by the plugin before delivery, so they do
    # not make the payload invalid. Newlines are allowed; every other control
    # character still needs an explicit key event. The text itself is unchanged.
    probe = strip_paste_terminators(text)
    for character in probe:
        if character in "\n\r":
            continue
        if _is_control(character):
            raise AgentSocketError(
                "bad-request",
                f"the plugin rejects control character U+{ord(character):04X}; "
                "only newlines are allowed in text, send other keys with send_key",
            )


@dataclass(frozen=True)
class Session:
    name: str
    directory: Path
    meta: dict[str, Any]

    @property
    def session_id(self) -> str:
        return str(self.meta.get("id", self.name))

    @property
    def instance_id(self) -> str | None:
        return _meta_instance_id(self.meta)

    @property
    def started_at(self) -> str | None:
        value = self.meta.get("startedAt")
        return str(value) if value else None

    @property
    def session_name(self) -> str | None:
        """Human-readable session name from the plugin (``name`` in meta.json)."""
        value = self.meta.get("name")
        return str(value) if value else None

    @property
    def animal(self) -> str | None:
        """Structured animal label from the plugin, or None when unknown/absent."""
        return _meta_animal(self.meta)

    @property
    def identity(self) -> str:
        """Identity of this enabled-socket lifetime.

        New plugins write ``instanceId``. Older ones only have ``konsolePid``,
        which still changes when the discovery directory is reused by a new
        Konsole process.
        """
        instance_id = self.instance_id
        if instance_id is not None:
            return instance_id
        pid = _meta_pid(self.meta)
        return f"legacy-pid:{pid if pid > 0 else -1}"

    @property
    def title(self) -> str:
        return str(self.meta.get("title", ""))

    @property
    def cwd(self) -> str | None:
        value = self.meta.get("cwd")
        return str(value) if value else None

    @property
    def labels(self) -> dict[str, str]:
        """Explicit project/role/agent labels attached to this socket lifetime."""
        return _meta_labels(self.meta)

    @property
    def columns(self) -> int:
        return _safe_int(self.meta.get("columns"))

    @property
    def rows(self) -> int:
        return _safe_int(self.meta.get("rows"))

    @property
    def window_id(self) -> int:
        # Missing or malformed metadata must not become window 1: create_session
        # would open the tab in the wrong Konsole window and leave it there.
        return _safe_int(self.meta.get("windowId"))

    def socket(self, channel: str) -> Path:
        return self.directory / channel


class FrameConnection:
    """Newline-delimited JSON frames over one Unix socket."""

    def __init__(self, path: Path):
        self.path = path
        self._socket: socket.socket | None = None
        self._buffer = bytearray()

    def connect(self, timeout: float = CONNECT_TIMEOUT) -> "FrameConnection":
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(timeout)
        try:
            sock.connect(str(self.path))
        except OSError as error:
            sock.close()
            raise AgentSocketError("not-found", f"cannot connect to {self.path}: {error.strerror or error}") from error
        self._socket = sock
        return self

    def close(self) -> None:
        if self._socket is not None:
            try:
                self._socket.close()
            finally:
                self._socket = None

    def __enter__(self) -> "FrameConnection":
        return self.connect()

    def __exit__(self, *_exc: object) -> None:
        self.close()

    @property
    def socket(self) -> socket.socket:
        if self._socket is None:
            raise AgentSocketError("closed", "the socket is not connected")
        return self._socket

    def send(self, frame: dict[str, Any]) -> None:
        payload = json.dumps(frame, ensure_ascii=False, separators=(",", ":")).encode() + b"\n"
        try:
            self.socket.sendall(payload)
        except OSError as error:
            # A busy peer writes the error and disconnects without reading, so
            # this write fails with EPIPE while the busy frame is already
            # queued. Only that frame becomes busy. Any other failure stays
            # closed, and closed is not retried: an accepted write must not be
            # sent twice.
            if error.errno in (errno.EPIPE, errno.ECONNRESET, errno.ECONNABORTED):
                pending = self._take_pending_busy()
                if pending is not None:
                    raise pending from error
            raise AgentSocketError("closed", f"cannot write to {self.path}: {error.strerror or error}") from error

    def _take_pending_busy(self) -> AgentSocketError | None:
        """Return busy when that error frame is already readable, else None.

        Bytes that are not a complete busy frame stay in the buffer. The
        caller then reports closed.
        """
        self._pull_available(0.05)
        if b"\n" not in self._buffer:
            return None
        raw = bytes(self._buffer)
        line, _, rest = raw.partition(b"\n")
        if line.endswith(b"\r"):
            line = line[:-1]
        try:
            frame = json.loads(line)
        except (UnicodeDecodeError, json.JSONDecodeError):
            return None
        if not isinstance(frame, dict) or frame.get("type") != "error" or frame.get("code") != "busy":
            return None
        self._buffer = bytearray(rest)
        return AgentSocketError("busy", _error_message("busy"))

    def _pull_available(self, timeout: float) -> None:
        deadline = time.monotonic() + max(0.0, timeout)
        while b"\n" not in self._buffer:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return
            try:
                ready, _, _ = select.select([self.socket], [], [], remaining)
            except OSError:
                return
            if not ready:
                return
            try:
                chunk = self.socket.recv(65536)
            except OSError:
                return
            if not chunk:
                return
            self._buffer.extend(chunk)

    def read_frame(self, timeout: float) -> dict[str, Any] | None:
        """Return the next frame, or None when the timeout expires."""
        deadline = time.monotonic() + max(0.0, timeout)
        while b"\n" not in self._buffer:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            try:
                ready, _, _ = select.select([self.socket], [], [], remaining)
            except OSError as error:
                raise AgentSocketError("closed", f"select failed on {self.path}: {error}") from error
            if not ready:
                return None
            try:
                chunk = self.socket.recv(65536)
            except OSError as error:
                raise AgentSocketError("closed", f"cannot read {self.path}: {error.strerror or error}") from error
            if not chunk:
                raise AgentSocketError("closed", f"{self.path} was closed by the peer")
            self._buffer.extend(chunk)
            if len(self._buffer) > MAX_FRAME_SIZE and b"\n" not in self._buffer:
                raise AgentSocketError("protocol", f"frame from {self.path} exceeds {MAX_FRAME_SIZE} bytes")
        line, _, rest = bytes(self._buffer).partition(b"\n")
        self._buffer = bytearray(rest)
        if line.endswith(b"\r"):
            line = line[:-1]
        if len(line) > MAX_FRAME_SIZE:
            raise AgentSocketError("protocol", f"frame from {self.path} exceeds {MAX_FRAME_SIZE} bytes")
        try:
            frame = json.loads(line)
        except (UnicodeDecodeError, json.JSONDecodeError) as error:
            raise AgentSocketError("protocol", f"invalid JSON frame from {self.path}: {error}") from error
        if not isinstance(frame, dict):
            raise AgentSocketError("protocol", f"frame from {self.path} is not a JSON object")
        if frame.get("type") == "error":
            code = str(frame.get("code", "bad-request"))
            raise AgentSocketError(code, _error_message(code))
        return frame


def _error_message(code: str) -> str:
    return {
        "busy": "another client already writes to this session's in socket",
        "bad-request": "the plugin rejected the request (invalid frame or control characters)",
        "paste-unavailable": (
            "multiline text needs bracketed paste, but the application in the terminal "
            "has not enabled it (DECSET 2004); enable it or send lines separately"
        ),
        "unknown-key": "the plugin does not know this key name",
        "not-ready": "the session has no terminal emulation to receive input",
    }.get(code, f"the plugin answered with error {code!r}")


def _check_owner(path: Path) -> None:
    try:
        info = path.lstat()
    except OSError as error:
        raise AgentSocketError("not-found", f"{path} is not accessible: {error.strerror or error}") from error
    if stat.S_ISLNK(info.st_mode):
        raise AgentSocketError("forbidden", f"{path} is a symlink")
    if info.st_uid != os.getuid():
        raise AgentSocketError("forbidden", f"{path} belongs to uid {info.st_uid}, not {os.getuid()}")


def _same_inode(left: os.stat_result, right: os.stat_result) -> bool:
    return left.st_dev == right.st_dev and left.st_ino == right.st_ino


def _open_directory_nofollow(
    path: Path | str,
    *,
    dir_fd: int | None = None,
    label: Path | str | None = None,
) -> tuple[int, os.stat_result]:
    """Open an owned real directory without following a symlink.

    Opening by fd and checking fstat() closes the pathname replacement window
    for the root and each session directory; all later meta/socket operations
    are relative to the returned fd.
    """
    display = path if label is None else label
    flags = (
        os.O_RDONLY
        | getattr(os, "O_DIRECTORY", 0)
        | getattr(os, "O_NOFOLLOW", 0)
        | getattr(os, "O_CLOEXEC", 0)
    )
    try:
        if dir_fd is None:
            descriptor = os.open(path, flags)
        else:
            descriptor = os.open(path, flags, dir_fd=dir_fd)
    except OSError as error:
        error_number = error.errno
        if error_number is None and isinstance(error, FileNotFoundError):
            error_number = errno.ENOENT
        if error_number == errno.ELOOP:
            raise AgentSocketError(
                "forbidden", f"{display} is a symlink", os_errno=error_number
            ) from error
        if error_number == errno.ENOTDIR:
            # Some kernels/filesystems report ENOTDIR instead of ELOOP for a
            # symlink with O_DIRECTORY|O_NOFOLLOW. Classify with a no-follow
            # stat relative to the same dir_fd; the failed open is not retried,
            # so the race-safety of the directory fd remains intact.
            try:
                if dir_fd is None:
                    info = os.stat(path, follow_symlinks=False)
                else:
                    info = os.stat(path, dir_fd=dir_fd, follow_symlinks=False)
            except OSError:
                info = None
            if info is not None and stat.S_ISLNK(info.st_mode):
                raise AgentSocketError(
                    "forbidden", f"{display} is a symlink", os_errno=error_number
                ) from error
            raise AgentSocketError(
                "protocol", f"{display} is not a directory", os_errno=error_number
            ) from error
        raise AgentSocketError(
            "not-found",
            f"{display} is not accessible: {error.strerror or error}",
            os_errno=error_number,
        ) from error
    try:
        info = os.fstat(descriptor)
        if not stat.S_ISDIR(info.st_mode):
            raise AgentSocketError("protocol", f"{display} is not a directory")
        if info.st_uid != os.getuid():
            raise AgentSocketError(
                "forbidden", f"{display} belongs to uid {info.st_uid}, not {os.getuid()}"
            )
    except BaseException:
        os.close(descriptor)
        raise
    return descriptor, info


def _path_matches_directory(path: Path, expected: os.stat_result) -> bool:
    try:
        current = os.stat(path, follow_symlinks=False)
    except OSError:
        return False
    return (
        stat.S_ISDIR(current.st_mode)
        and current.st_uid == os.getuid()
        and _same_inode(current, expected)
    )


def _dir_entry_matches(parent_fd: int, name: str, expected: os.stat_result) -> bool:
    try:
        current = os.stat(name, dir_fd=parent_fd, follow_symlinks=False)
    except OSError:
        return False
    return (
        stat.S_ISDIR(current.st_mode)
        and current.st_uid == os.getuid()
        and _same_inode(current, expected)
    )


def _read_meta_at(directory_fd: int, directory: Path) -> dict[str, Any]:
    """Read meta.json relative to an already-open session directory fd."""
    meta_path = directory / "meta.json"
    meta_name = "meta.json"
    try:
        info = os.stat(meta_name, dir_fd=directory_fd, follow_symlinks=False)
        if stat.S_ISLNK(info.st_mode):
            raise AgentSocketError("forbidden", f"{meta_path} is a symlink")
        if info.st_uid != os.getuid():
            raise AgentSocketError(
                "forbidden", f"{meta_path} belongs to uid {info.st_uid}, not {os.getuid()}"
            )
        if not stat.S_ISREG(info.st_mode):
            raise AgentSocketError("protocol", f"{meta_path} is not a regular file")
        if info.st_size > MAX_META_BYTES:
            raise AgentSocketError(
                "protocol", f"{meta_path} exceeds the {MAX_META_BYTES}-byte metadata limit"
            )
        # O_NONBLOCK prevents a regular meta.json swapped to a FIFO between
        # stat() and open() from blocking forever; fstat() then rejects it.
        descriptor = os.open(
            meta_name,
            os.O_RDONLY
            | os.O_NOFOLLOW
            | getattr(os, "O_NONBLOCK", 0)
            | getattr(os, "O_CLOEXEC", 0),
            dir_fd=directory_fd,
        )
        try:
            opened = os.fstat(descriptor)
            if opened.st_uid != os.getuid():
                raise AgentSocketError(
                    "forbidden", f"{meta_path} belongs to uid {opened.st_uid}, not {os.getuid()}"
                )
            if not stat.S_ISREG(opened.st_mode):
                raise AgentSocketError("protocol", f"{meta_path} is not a regular file")
            if opened.st_size > MAX_META_BYTES:
                raise AgentSocketError(
                    "protocol", f"{meta_path} exceeds the {MAX_META_BYTES}-byte metadata limit"
                )
            raw = os.read(descriptor, MAX_META_BYTES + 1)
        finally:
            os.close(descriptor)
    except OSError as error:
        if error.errno == errno.ELOOP:
            raise AgentSocketError(
                "forbidden", f"{meta_path} is a symlink", os_errno=error.errno
            ) from error
        raise AgentSocketError(
            "not-found",
            f"{meta_path} is not accessible: {error.strerror or error}",
            os_errno=error.errno,
        ) from error
    if len(raw) > MAX_META_BYTES:
        raise AgentSocketError("protocol", f"{meta_path} exceeds the {MAX_META_BYTES}-byte metadata limit")
    try:
        meta = json.loads(raw)
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise AgentSocketError("protocol", f"{meta_path} is not valid JSON: {error}") from error
    if not isinstance(meta, dict):
        raise AgentSocketError("protocol", f"{meta_path} is not a JSON object")
    return meta


def _read_meta(directory: Path) -> dict[str, Any]:
    directory_fd, _ = _open_directory_nofollow(directory, label=directory)
    try:
        return _read_meta_at(directory_fd, directory)
    finally:
        os.close(directory_fd)


_MAX_PID = 2**31 - 1


def _safe_int(value: Any, default: int = 0) -> int:
    """int() of untrusted JSON: 1e999 parses as inf and raises OverflowError."""
    try:
        return int(value)
    except (TypeError, ValueError, OverflowError):
        return default


def _finite_number(value: Any) -> Any:
    """A JSON number that is safe to re-serialize: inf and nan become None."""
    if isinstance(value, float) and not math.isfinite(value):
        return None
    if isinstance(value, list):
        return [_finite_number(item) for item in value]
    if isinstance(value, dict):
        return {key: _finite_number(item) for key, item in value.items()}
    return value


def _meta_pid(meta: dict[str, Any]) -> int:
    """konsolePid from meta.json, or 0 for a missing, broken or out-of-range value.

    A directory with a broken pid is not alive: it must never turn a name lookup
    into an exception or an ambiguity with a live session.
    """
    pid = _safe_int(meta.get("konsolePid"))
    return pid if 0 < pid <= _MAX_PID else 0


def _meta_identity(meta: dict[str, Any]) -> tuple[str | None, str | None]:
    """Return (instanceId, identity) for metadata-only validation.

    Absent/null instanceId is legacy metadata and falls back to
    ``legacy-pid:<konsolePid>`` when the pid is usable. A present but invalid
    instanceId raises instead of falling back or becoming a string.
    """
    instance_id = _meta_instance_id(meta)
    if instance_id is not None:
        return instance_id, instance_id
    pid = _meta_pid(meta)
    if pid <= 0:
        return None, None
    return None, f"legacy-pid:{pid}"


def _pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


_RESERVED_NAME = re.compile(
    r"^(?:\d+-\d+|\d+|[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}|"
    r"[a-z0-9_][a-z0-9._-]{0,31}-[0-9a-f]{8})$"
)


def _reserved_name(name: str) -> bool:
    """A name that could shadow a directory name, a session id or an instance id."""
    return bool(_RESERVED_NAME.match(name))


def _entry_live(directory: Path, meta: dict[str, Any]) -> bool:
    """Whether a discovery entry belongs to a running Konsole with both sockets."""
    if not _pid_alive(_meta_pid(meta)):
        return False
    return all(_socket_ok(directory / channel) for channel in ("in", "out"))


def _socket_ok(path: Path) -> bool:
    try:
        info = path.lstat()
    except OSError:
        return False
    return stat.S_ISSOCK(info.st_mode) and info.st_uid == os.getuid()


def _socket_ok_at(directory_fd: int, channel: str) -> bool:
    """Stat a socket relative to an open session directory fd without connecting."""
    try:
        info = os.stat(channel, dir_fd=directory_fd, follow_symlinks=False)
    except OSError:
        return False
    return stat.S_ISSOCK(info.st_mode) and info.st_uid == os.getuid()


class AgentSockets:
    """Discovery and terminal control for sessions of the current user."""

    def __init__(self, root: Path | None = None):
        self.root = Path(root) if root is not None else runtime_root()
        self.uid = os.getuid()
        # Requested name -> (directory name, instance identity) of the session
        # this server last resolved it to. A different value means the name now
        # points at another Konsole process or another socket lifetime.
        self._identities: dict[str, tuple[str, str]] = {}

    # -- discovery -----------------------------------------------------

    def _root(self) -> Path:
        if not self.root.exists():
            raise AgentSocketError(
                "not-found",
                f"{self.root} does not exist; enable Agent sockets in a Konsole tab",
            )
        _check_owner(self.root)
        if not self.root.is_dir():
            raise AgentSocketError("protocol", f"{self.root} is not a directory")
        return self.root

    def _entries(self) -> list[Path]:
        try:
            return sorted(
                (entry for entry in self.root.iterdir() if not entry.name.startswith(".")),
                key=lambda entry: _natural_key(entry.name),
            )
        except FileNotFoundError:
            return []
        except OSError as error:
            raise AgentSocketError("not-found", f"cannot list {self.root}: {error.strerror or error}") from error

    def _session(self, name: str) -> Session:
        root = self._root()
        if not name or "/" in name or name in (".", ".."):
            raise AgentSocketError("bad-request", f"invalid session name {name!r}")
        directory = root / name
        try:
            directory.lstat()
        except OSError as error:
            raise AgentSocketError("not-found", f"session {name!r} does not exist") from error
        _check_owner(directory)
        if not directory.is_dir():
            raise AgentSocketError("not-found", f"session {name!r} is not a directory")
        resolved = directory.resolve()
        if not resolved.is_relative_to(root.resolve()):
            raise AgentSocketError("forbidden", f"session {name!r} escapes {root}")
        meta = _read_meta(directory)
        _meta_instance_id(meta)
        for channel in ("in", "out"):
            path = directory / channel
            if not _socket_ok(path):
                raise AgentSocketError("not-found", f"session {name!r} has no live {channel} socket")
        return Session(name=name, directory=directory, meta=meta)

    def resolve(self, session: str) -> Session:
        """Accept a directory name, a discovery path, a session id or an instance id."""
        key = str(session)
        try:
            target = self._resolve(session)
        except AgentSocketError as error:
            previous = self._identities.get(key)
            if previous is not None and error.code == "not-found":
                raise AgentSocketError(
                    "session-changed",
                    f"session {key!r} no longer resolves to {previous[0]!r} "
                    f"(instance {previous[1]}): it was closed, restarted or replaced. "
                    "Call list_sessions and use the new directory name or instanceId.",
                ) from error
            raise
        self._check_identity(key, target)
        return target

    def _resolve(self, session: str) -> Session:
        candidate = Path(session)
        if candidate.is_absolute() or "/" in session:
            root = self._root().resolve()
            try:
                resolved = candidate.resolve()
            except OSError as error:
                raise AgentSocketError("not-found", f"cannot resolve {session!r}: {error}") from error
            if not resolved.is_relative_to(root):
                raise AgentSocketError("forbidden", f"{session!r} is outside {root}")
            return self._session(resolved.name)
        try:
            return self._session(session)
        except AgentSocketError as original:
            if original.code != "not-found":
                raise
            matches: list[Path] = []
            name_matches: list[Path] = []
            for entry in self._entries():
                try:
                    _check_owner(entry)
                    if not entry.is_dir():
                        continue
                    meta = _read_meta(entry)
                    instance_id = _meta_instance_id(meta)
                except (AgentSocketError, OSError):
                    continue
                if session in (
                    str(meta.get("id", "")),
                    str(meta.get("sessionId", "")),
                ) or (instance_id is not None and session == instance_id):
                    matches.append(entry)
                elif (
                    session == str(meta.get("name", ""))
                    and not _reserved_name(session)
                    and _entry_live(entry, meta)
                ):
                    # A name is not an identity: stale directories of a crashed
                    # Konsole (which the plugin ignores when it picks a name)
                    # must not turn a live name into an ambiguity.
                    name_matches.append(entry)
            matches = matches or name_matches
            if len(matches) > 1:
                names = ", ".join(sorted(entry.name for entry in matches))
                raise AgentSocketError(
                    "ambiguous-session",
                    f"{session!r} matches several sessions ({names}); "
                    "pass the discovery directory name or the instanceId from list_sessions",
                ) from original
            if matches:
                return self._session(matches[0].name)
            raise original

    def _find_live_session(self, konsole_pid: int, session_id: int) -> Session | None:
        """Find a live session by Konsole pid and session id, whatever its directory is named."""
        for entry in self._entries():
            try:
                _check_owner(entry)
                if not entry.is_dir():
                    continue
                meta = _read_meta(entry)
                _meta_instance_id(meta)
            except (AgentSocketError, OSError):
                continue
            if _meta_pid(meta) != konsole_pid:
                continue
            if _safe_int(meta.get("sessionId", meta.get("id"))) != session_id:
                continue
            try:
                return self._session(entry.name)
            except AgentSocketError:
                continue
        return None

    def _check_identity(self, key: str, target: Session) -> None:
        current = (target.name, target.identity)
        previous = self._identities.get(key)
        if previous is not None and previous != current:
            raise AgentSocketError(
                "session-changed",
                f"session {key!r} was {previous[0]!r} (instance {previous[1]}) and is now "
                f"{current[0]!r} (instance {current[1]}): it belongs to another Konsole "
                "process or a new socket lifetime. Call list_sessions and use the new "
                "directory name or instanceId.",
            )
        self._identities[key] = current

    def list_sessions(
        self,
        project: str | None = None,
        role: str | None = None,
        agent: str | None = None,
    ) -> list[dict[str, Any]]:
        """List discovery entries, optionally filtered by explicit labels.

        Labels come from meta.json only; filtering does not inspect screen
        contents or history. Liveness of matching entries is still probed by
        connecting to `out` and discarding the initial snapshot frame, as
        before. Entries without labels (old plugins or unlabeled tabs) never
        match a label filter. Multiple live matches are returned as separate
        entries; this method never picks one of them.
        """
        filters = _normalize_label_filters(project, role, agent)
        if self.root.exists():
            _check_owner(self.root)
        sessions: list[dict[str, Any]] = []
        for entry in self._entries():
            record: dict[str, Any] = {
                "session": entry.name,
                "path": os.path.abspath(entry),
                "stale": False,
                "labels": {},
                "animal": None,
            }
            try:
                _check_owner(entry)
                if not entry.is_dir():
                    raise AgentSocketError("protocol", "not a directory")
                meta = _read_meta(entry)
                instance_id = _meta_instance_id(meta)
                labels = _meta_labels(meta)
                session = Session(name=entry.name, directory=entry, meta=meta)
                record.update(
                    {
                        # Numeric meta.json fields never leave as inf/nan: a
                        # strict JSON client would fail to serialize them.
                        "id": _finite_number(meta.get("id")),
                        "sessionId": _finite_number(meta.get("sessionId", meta.get("id"))),
                        "instanceId": instance_id,
                        "startedAt": meta.get("startedAt"),
                        "name": meta.get("name"),
                        "animal": session.animal,
                        "labels": labels,
                        "identity": session.identity,
                        "title": meta.get("title"),
                        "cwd": meta.get("cwd"),
                        "columns": _safe_int(meta.get("columns")),
                        "rows": _safe_int(meta.get("rows")),
                        "shellPid": _safe_int(meta.get("shellPid")),
                        "konsolePid": _meta_pid(meta),
                        "windowId": _safe_int(meta.get("windowId")),
                        "bracketedPaste": meta.get("bracketedPaste"),
                        "framing": meta.get("framing"),
                        "docs": meta.get("docs", {}),
                        "in": meta.get("in", {}),
                    }
                )
            except AgentSocketError as error:
                record["stale"] = True
                record["reason"] = error.message
                record["live"] = False
                if not filters:
                    sessions.append(record)
                continue
            if filters and any(labels.get(key) != value for key, value in filters.items()):
                continue
            try:
                if not _pid_alive(_meta_pid(meta)):
                    raise AgentSocketError("stale", "the Konsole process is not running")
                for channel in ("in", "out"):
                    if not _socket_ok(entry / channel):
                        raise AgentSocketError("stale", f"the {channel} socket is missing")
                record["live"] = self._probe(entry / "out")
                if record["live"]:
                    # The directory may be re-enabled between the metadata
                    # read and the probe, so the probe could have talked to a
                    # successor. Only report live when its identity and labels
                    # still match the record being returned.
                    current_meta = _read_meta(entry)
                    current_instance_id, current_identity = _meta_identity(current_meta)
                    current_labels = _meta_labels(current_meta)
                    if (
                        current_instance_id != record["instanceId"]
                        or current_identity != record["identity"]
                        or current_labels != labels
                    ):
                        raise AgentSocketError(
                            "stale",
                            "the session changed while its out socket was probed",
                        )
                if not record["live"]:
                    record["stale"] = True
                    record["reason"] = "the out socket did not answer with a snapshot"
            except AgentSocketError as error:
                record["stale"] = True
                record["reason"] = error.message
                record["live"] = False
            sessions.append(record)
        return sessions

    def _metadata_only_record(
        self,
        entry: Path,
        *,
        root_fd: int | None = None,
        root_info: os.stat_result | None = None,
    ) -> dict[str, Any]:
        """Validate one discovery directory without opening in/out sockets.

        The returned record has a stable shape for both present and stale
        entries. Presence is a metadata-only judgement: owner and file checks
        through no-follow directory fds, a bounded regular meta.json read, a
        live konsolePid and owned socket nodes (``in`` and ``out``) without
        connecting to either socket. The directory path must still point to
        the checked inode before the entry can be present.
        """
        path = os.path.abspath(entry)
        entry_name = Path(path).name
        record: dict[str, Any] = {
            "session": entry.name,
            "path": path,
            "id": None,
            "sessionId": None,
            "instanceId": None,
            "identity": None,
            "startedAt": None,
            "name": None,
            "title": None,
            "animal": None,
            "project": None,
            "role": None,
            "agent": None,
            "model": None,
            "labels": {},
            "cwd": None,
            "columns": 0,
            "rows": 0,
            "shellPid": 0,
            "konsolePid": 0,
            "windowId": 0,
            "bracketedPaste": None,
            "status": "stale",
            "reason": None,
        }
        owns_root_fd = False
        child_fd: int | None = None
        try:
            if _has_surrogate(path) or _has_surrogate(entry_name):
                raise AgentSocketError(
                    "protocol", "the session directory name is not valid Unicode text"
                )
            root_abs = Path(os.path.abspath(self.root))
            if (
                Path(path).parent != root_abs
                or entry_name.startswith(".")
                or entry_name in ("", ".", "..")
            ):
                raise AgentSocketError("forbidden", "session path is outside the discovery root")
            if root_fd is None or root_info is None:
                root_fd, root_info = _open_directory_nofollow(self.root, label=self.root)
                owns_root_fd = True
            child_fd, child_info = _open_directory_nofollow(
                entry_name, dir_fd=root_fd, label=entry
            )
            meta = _read_meta_at(child_fd, entry)
            instance_id, identity = _meta_identity(meta)
            labels = _meta_labels(meta)
            session = Session(name=entry.name, directory=entry, meta=meta)
            record.update(
                {
                    "id": _finite_number(meta.get("id")),
                    "sessionId": _finite_number(meta.get("sessionId", meta.get("id"))),
                    "instanceId": instance_id,
                    "identity": identity,
                    "startedAt": meta.get("startedAt") if isinstance(meta.get("startedAt"), str) else None,
                    "name": meta.get("name") if isinstance(meta.get("name"), str) else None,
                    "title": meta.get("title") if isinstance(meta.get("title"), str) else None,
                    "animal": session.animal,
                    "project": labels.get("project"),
                    "role": labels.get("role"),
                    "agent": labels.get("agent"),
                    "model": None,
                    "labels": labels,
                    "cwd": meta.get("cwd") if isinstance(meta.get("cwd"), str) and meta.get("cwd") else None,
                    "columns": _safe_int(meta.get("columns")),
                    "rows": _safe_int(meta.get("rows")),
                    "shellPid": _safe_int(meta.get("shellPid")),
                    "konsolePid": _meta_pid(meta),
                    "windowId": _safe_int(meta.get("windowId")),
                    "bracketedPaste": meta.get("bracketedPaste")
                    if isinstance(meta.get("bracketedPaste"), bool)
                    else None,
                }
            )
            if not _pid_alive(record["konsolePid"]):
                raise AgentSocketError("stale", "the Konsole process is not running")
            for channel in ("in", "out"):
                if not _socket_ok_at(child_fd, channel):
                    raise AgentSocketError("stale", f"the {channel} socket is missing")
            # A directory can be disabled and re-enabled while metadata is
            # being validated. Re-read only metadata through the same fd;
            # never open the sockets.
            current_meta = _read_meta_at(child_fd, entry)
            current_instance_id, current_identity = _meta_identity(current_meta)
            current_session = Session(name=entry.name, directory=entry, meta=current_meta)
            current_labels = _meta_labels(current_meta)
            if (
                current_instance_id != record["instanceId"]
                or current_identity != record["identity"]
                or current_labels != labels
                or current_session.animal != record["animal"]
            ):
                raise AgentSocketError("stale", "the session changed while inventory was read")
            # Verify the checked pathnames still resolve to the opened dirs.
            if not _path_matches_directory(self.root, root_info):
                raise AgentSocketError("stale", "the runtime root changed while inventory was read")
            if not _dir_entry_matches(root_fd, entry_name, child_info):
                raise AgentSocketError(
                    "stale", "the session directory changed while inventory was read"
                )
            record["status"] = "present"
            record["reason"] = None
        except AgentSocketError as error:
            record["status"] = "stale"
            record["reason"] = error.message
        finally:
            if child_fd is not None:
                os.close(child_fd)
            if owns_root_fd and root_fd is not None:
                os.close(root_fd)
        return _sanitize_output(record)

    def inventory(self) -> dict[str, Any]:
        """Return the versioned metadata-only JSON inventory contract.

        Never opens the ``in`` or ``out`` sockets and never reads terminal
        contents. Each record carries the exact absolute discovery directory
        path, structured nullable animal label, explicit project/role/agent
        labels (null when unknown), always-null model, stable identity and a
        ``present``/``stale`` status with a reason.
        """
        root_fd: int | None = None
        root_info: os.stat_result | None = None
        try:
            root_lstat = self.root.lstat()
        except FileNotFoundError:
            root_lstat = None
        except OSError as error:
            raise AgentSocketError(
                "not-found",
                f"{self.root} is not accessible: {error.strerror or error}",
                os_errno=error.errno,
            ) from error
        if root_lstat is not None:
            if stat.S_ISLNK(root_lstat.st_mode):
                raise AgentSocketError("forbidden", f"{self.root} is a symlink")
            try:
                root_fd, root_info = _open_directory_nofollow(self.root, label=self.root)
            except AgentSocketError as error:
                if error.os_errno != errno.ENOENT:
                    raise
                root_fd = None
                root_info = None
        records: list[dict[str, Any]] = []
        try:
            if root_fd is not None:
                try:
                    names = os.listdir(root_fd)
                except OSError as error:
                    raise AgentSocketError(
                        "not-found", f"cannot list {self.root}: {error.strerror or error}"
                    ) from error
                root_abs = Path(os.path.abspath(self.root))
                for name in sorted(
                    (name for name in names if not name.startswith(".")),
                    key=_natural_key,
                ):
                    records.append(
                        self._metadata_only_record(
                            root_abs / name, root_fd=root_fd, root_info=root_info
                        )
                    )
        finally:
            if root_fd is not None:
                os.close(root_fd)
        return {
            "inventoryVersion": INVENTORY_VERSION,
            "generatedAt": _inventory_timestamp(),
            "availabilityBasis": INVENTORY_AVAILABILITY_BASIS,
            "sessions": records,
        }

    def revalidate_path(self, path: str, expected_identity: str) -> dict[str, Any]:
        """Revalidate one absolute discovery path against an expected identity.

        This is the pre-Copy-path check for inventory consumers: it validates
        the path is a direct non-hidden child of the runtime root, re-runs the
        metadata-only validation and compares the current lifetime identity
        (instanceId or legacy identity) without opening either socket. A
        reused or replaced directory returns a stale record with valid=false.
        """
        if not isinstance(path, str) or not path or not isinstance(expected_identity, str) or not expected_identity:
            raise AgentSocketError("bad-request", "path and a non-empty expected identity are required")
        root_abs = Path(os.path.abspath(self.root))
        candidate = Path(os.path.abspath(path))
        if (
            not Path(path).is_absolute()
            or str(candidate) != path
            or candidate.parent != root_abs
            or candidate.name.startswith(".")
            or candidate.name in ("", ".", "..")
        ):
            raise AgentSocketError("forbidden", f"{path!r} is not an exact session directory path under {self.root}")
        root_fd: int | None = None
        root_info: os.stat_result | None = None
        try:
            root_fd, root_info = _open_directory_nofollow(self.root, label=self.root)
        except AgentSocketError as error:
            if error.os_errno != errno.ENOENT:
                raise
        try:
            record = self._metadata_only_record(candidate, root_fd=root_fd, root_info=root_info)
        finally:
            if root_fd is not None:
                os.close(root_fd)
        identity_matches = record["identity"] == expected_identity
        if record["status"] == "present" and not identity_matches:
            record = {
                **record,
                "status": "stale",
                "reason": (
                    f"session identity is {record['identity']!r}, expected {expected_identity!r}"
                ),
            }
        valid = record["status"] == "present" and identity_matches
        return _sanitize_output(
            {
                "inventoryVersion": INVENTORY_VERSION,
                "generatedAt": _inventory_timestamp(),
                "availabilityBasis": INVENTORY_AVAILABILITY_BASIS,
                "expectedIdentity": expected_identity,
                "identityMatches": identity_matches,
                "valid": valid,
                "status": record["status"],
                "reason": record["reason"],
                "session": record,
            }
        )

    def resolve_labels(
        self,
        *,
        project: str | None = None,
        role: str | None = None,
        agent: str | None = None,
    ) -> Session:
        """Resolve explicit labels to exactly one live session.

        At least one label is required. Ambiguous live matches raise
        ``ambiguous-session`` and list the candidates; a session previously
        resolved for the same labels that was closed, restarted or replaced
        raises ``session-changed`` instead of silently moving to the new one.
        """
        filters = _normalize_label_filters(project, role, agent)
        if not filters:
            raise AgentSocketError("bad-request", "provide at least one of project, role or agent")
        key = "labels:" + json.dumps(filters, sort_keys=True, separators=(",", ":"))
        records = self.list_sessions(**filters)
        live = [record for record in records if record.get("live") and not record.get("stale")]
        if len(live) > 1:
            names = ", ".join(
                f"{record['session']} (instance {record.get('instanceId') or record.get('identity')})"
                for record in live
            )
            raise AgentSocketError(
                "ambiguous-session",
                f"labels {filters!r} match several live sessions ({names}); "
                "pass the discovery directory name or the instanceId from list_sessions",
                candidates=live,
            )

        def session_changed(previous: tuple[str, str]) -> AgentSocketError:
            return AgentSocketError(
                "session-changed",
                f"labeled session {filters!r} no longer resolves to {previous[0]!r} "
                f"(instance {previous[1]}): it was closed, restarted or replaced. "
                "Call list_sessions and use the new directory name or instanceId.",
            )

        previous = self._identities.get(key)
        if not live:
            if previous is not None:
                raise session_changed(previous)
            stale = [record for record in records if record.get("stale")]
            if stale:
                names = ", ".join(record["session"] for record in stale)
                raise AgentSocketError(
                    "not-found",
                    f"no live session matches labels {filters!r}; stale entries: {names}",
                )
            raise AgentSocketError("not-found", f"no live session matches labels {filters!r}")
        listed = live[0]
        try:
            target = self._session(listed["session"])
        except AgentSocketError as error:
            if previous is not None and error.code == "not-found":
                raise session_changed(previous) from error
            raise
        # The directory can be disabled and re-enabled between the listing
        # and the reread, replacing the instance and its labels. Never return
        # a target that no longer matches what was listed and filtered.
        if (
            target.identity != listed.get("identity")
            or target.labels != listed.get("labels")
            or any(target.labels.get(name) != value for name, value in filters.items())
        ):
            raise AgentSocketError(
                "session-changed",
                f"labeled session {filters!r} changed while resolving: listed "
                f"{listed['session']!r} (instance {listed.get('identity')}, labels {listed.get('labels')!r}) "
                f"is now {target.name!r} (instance {target.identity}, labels {target.labels!r}). "
                "Call list_sessions and use the new directory name or instanceId.",
            )
        self._check_identity(key, target)
        return target

    @staticmethod
    def _probe(out_path: Path, timeout: float = 0.3) -> bool:
        connection = FrameConnection(out_path)
        try:
            connection.connect(timeout=timeout)
            frame = connection.read_frame(timeout)
            return bool(frame and frame.get("type") in ("snapshot", "update"))
        except AgentSocketError:
            return False
        finally:
            connection.close()

    # -- session creation ----------------------------------------------

    @staticmethod
    def _dbus_call(service: str, path: str, method: str, *args: str) -> str:
        executable = shutil.which("qdbus6")
        if executable is None:
            raise AgentSocketError(
                "dbus-unavailable",
                "qdbus6 is required to create a Konsole tab; install Qt 6 D-Bus tools",
            )
        # qdbus6 needs a session bus address. MCP clients often launch the
        # server with a scrubbed environment (no DBUS_SESSION_BUS_ADDRESS),
        # which makes qdbus6 fall back to X11 autolaunch and fail while every
        # socket-based tool keeps working. Default to the standard user bus
        # under the same runtime dir discovery uses; an explicit address in
        # the environment always wins.
        env = dict(os.environ)
        if not env.get("DBUS_SESSION_BUS_ADDRESS"):
            runtime = env.get("XDG_RUNTIME_DIR") or f"/run/user/{os.getuid()}"
            env["DBUS_SESSION_BUS_ADDRESS"] = f"unix:path={runtime}/bus"
        try:
            result = subprocess.run(
                [executable, service, path, method, *args],
                capture_output=True,
                text=True,
                timeout=5,
                check=False,
                env=env,
            )
        except (OSError, subprocess.TimeoutExpired) as error:
            raise AgentSocketError("dbus-error", f"D-Bus call {method} failed: {error}") from error
        if result.returncode != 0:
            detail = result.stderr.strip() or result.stdout.strip() or f"exit status {result.returncode}"
            raise AgentSocketError("dbus-error", f"D-Bus call {method} failed: {detail}")
        return result.stdout.strip()

    def create_session(self, session: str, cwd: str, command: str = "", profile: str = "") -> dict[str, Any]:
        parent = self.resolve(session)
        directory = Path(cwd).expanduser()
        if not directory.is_absolute():
            raise AgentSocketError("bad-request", f"cwd must be an absolute existing directory: {cwd!r}")
        try:
            directory = directory.resolve(strict=True)
        except OSError as error:
            raise AgentSocketError("bad-request", f"cwd is not accessible: {error}") from error
        if not directory.is_dir():
            raise AgentSocketError("bad-request", f"cwd is not a directory: {directory}")

        pid = _meta_pid(parent.meta)
        if pid <= 0 or parent.window_id <= 0:
            raise AgentSocketError("protocol", "the parent session has no valid Konsole pid or windowId")
        service = f"org.kde.konsole-{pid}"
        window_path = f"/Windows/{parent.window_id}"
        raw_id = self._dbus_call(service, window_path, "org.kde.konsole.Window.newSession", profile, str(directory))
        try:
            session_id = int(raw_id)
        except ValueError as error:
            raise AgentSocketError("protocol", f"newSession returned an invalid session id: {raw_id!r}") from error

        enable_error = self._dbus_call(
            service,
            "/AgentSockets",
            "org.kde.konsole.AgentSockets.enableSession",
            str(session_id),
        )
        if enable_error:
            raise AgentSocketError("create-failed", f"session {session_id} was created, but Agent sockets: {enable_error}")

        # New plugins name the directory <session-base>-<hash>, not
        # <konsolePid>-<sessionId>, so find the new tab by its metadata.
        deadline = time.monotonic() + 5
        while True:
            target = self._find_live_session(pid, session_id)
            if target is not None:
                break
            if time.monotonic() >= deadline:
                raise AgentSocketError(
                    "timeout",
                    f"session {session_id} was created, but its Agent sockets did not become ready",
                )
            time.sleep(0.05)

        # Remember the created session even when no command is sent, so later
        # calls on its returned identifier detect a closed or replaced session.
        self._check_identity(target.name, target)

        if command:
            try:
                self.send_text(target.name, command, enter=True)
            except AgentSocketError as error:
                raise AgentSocketError(
                    error.code,
                    f"session {target.name} was created, but the command was not sent: {error.message}",
                ) from error
        return {
            "session": target.name,
            "sessionId": _safe_int(target.meta.get("sessionId", target.meta.get("id")), session_id),
            "instanceId": target.instance_id,
            "path": str(target.directory),
            "name": target.session_name,
            "cwd": target.cwd,
            "commandSent": bool(command),
        }

    # -- input ---------------------------------------------------------

    @staticmethod
    def _with_busy_retry(function: Callable[[], Any]) -> Any:
        deadline = time.monotonic() + BUSY_RETRY_TIMEOUT
        while True:
            try:
                return function()
            except AgentSocketError as error:
                if error.code != "busy" or time.monotonic() >= deadline:
                    raise
                time.sleep(BUSY_RETRY_DELAY)

    def _in(self, session: Session) -> FrameConnection:
        return FrameConnection(session.socket("in"))

    @staticmethod
    def _in_reply(connection: FrameConnection, expected: str, timeout: float = READ_TIMEOUT) -> dict[str, Any]:
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AgentSocketError("timeout", f"no {expected} reply from the in socket")
            frame = connection.read_frame(remaining)
            if frame is None:
                continue
            if frame.get("type") == expected:
                return frame
            if frame.get("type") == "bye":
                raise AgentSocketError("closed", "sockets were disabled in the session")

    @staticmethod
    def _await_text_accepted(connection: FrameConnection, deadline: float) -> None:
        """Wait until the in socket processed everything sent before the call.

        The snapshot reply is ordered after the earlier frames, so an error
        written while processing the text (for example paste-unavailable)
        arrives first and raises from read_frame. Only then may the caller
        proceed - on the fallback path that means sending Enter; on the atomic
        submit path the Enter already rode inside the confirmed frame, so a
        timeout here must not be read as "nothing was delivered".
        A peer that stays connected but never answers is bounded by
        ``deadline`` (monotonic time); nothing is sent after it expires.
        """
        request_id = f"ack-{time.time_ns()}"
        connection.send({"type": "snapshot", "id": request_id})
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AgentSocketError(
                    "timeout",
                    "the in socket did not confirm the text before the deadline",
                )
            frame = connection.read_frame(min(remaining, READ_TIMEOUT))
            if frame is None:
                continue
            if frame.get("type") == "snapshot" and frame.get("id") == request_id:
                return
            if frame.get("type") == "bye":
                raise AgentSocketError("closed", "sockets were disabled in the session")

    @staticmethod
    def _supports_ok(target: Session) -> bool:
        input_meta = target.meta.get("in", {})
        hints = input_meta.get("hints", []) if isinstance(input_meta, dict) else []
        return isinstance(hints, list) and any("{type:ok,id}" in str(hint) for hint in hints)

    @staticmethod
    def _supports_submit(target: Session) -> bool:
        input_meta = target.meta.get("in", {})
        hints = input_meta.get("hints", []) if isinstance(input_meta, dict) else []
        return isinstance(hints, list) and any("{submit:true}" in str(hint) for hint in hints)

    @staticmethod
    def _await_ok(connection: FrameConnection, request_id: str, deadline: float) -> None:
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise AgentSocketError("timeout", f"the in socket did not acknowledge {request_id}")
            frame = connection.read_frame(min(remaining, READ_TIMEOUT))
            if frame is None:
                continue
            if frame.get("type") == "ok" and frame.get("id") == request_id:
                return
            if frame.get("type") == "bye":
                raise AgentSocketError("closed", "sockets were disabled in the session")

    def send_text(self, session: str, text: str, enter: bool = False) -> dict[str, Any]:
        return self._with_busy_retry(lambda: self._send_text(session, text, enter))

    def _send_text(self, session: str, text: str, enter: bool = False) -> dict[str, Any]:
        """Send text as one frame; with bracketed paste enabled in the terminal, non-empty text (multiline included) becomes one bracketed paste.

        A trailing newline is content, not an implicit Enter. Every non-empty
        text is acknowledged by the plugin first, so a refusal such as
        paste-unavailable is always reported. With ``enter``, a plugin that
        advertises atomic submit (``{submit:true}`` in its meta hints) gets a
        single text frame carrying ``submit: true`` - the plugin inserts the
        text and presses Enter as one unit, the preferred path for TUI chats.
        Older plugins keep the two-frame path: the Enter key follows the
        acknowledgement as a separate key frame.
        """
        text = text.replace("\r\n", "\n").replace("\r", "\n")
        _validate_text(text)
        target = self.resolve(session)
        use_ok = self._supports_ok(target)
        use_submit = enter and self._supports_submit(target)
        with self._in(target) as connection:
            if use_submit:
                frame: dict[str, Any] = {"type": "text", "text": text, "submit": True}
                if use_ok:
                    request_id = f"text-{time.time_ns()}"
                    frame["id"] = request_id
                    connection.send(frame)
                    self._await_ok(connection, request_id, time.monotonic() + ACK_TIMEOUT)
                else:
                    connection.send(frame)
                    self._await_text_accepted(connection, time.monotonic() + ACK_TIMEOUT)
            elif text:
                if use_ok:
                    request_id = f"text-{time.time_ns()}"
                    connection.send({"type": "text", "text": text, "id": request_id})
                    self._await_ok(connection, request_id, time.monotonic() + ACK_TIMEOUT)
                else:
                    connection.send({"type": "text", "text": text})
                    self._await_text_accepted(connection, time.monotonic() + ACK_TIMEOUT)
            if enter and not use_submit:
                if use_ok:
                    request_id = f"key-{time.time_ns()}"
                    connection.send({"type": "key", "key": "enter", "id": request_id})
                    self._await_ok(connection, request_id, time.monotonic() + ACK_TIMEOUT)
                else:
                    connection.send({"type": "key", "key": "enter"})
            if not text and not enter:
                if use_ok:
                    request_id = f"text-{time.time_ns()}"
                    connection.send({"type": "text", "text": "", "id": request_id})
                    self._await_ok(connection, request_id, time.monotonic() + ACK_TIMEOUT)
                else:
                    connection.send({"type": "text", "text": ""})
            self._raise_input_error(connection, 0.15)
        return {
            "session": target.name,
            "lines": len(text.split("\n")) if text else 0,
            "enter": enter,
            "multiline": "\n" in text,
        }

    def send_key(self, session: str, key: str) -> dict[str, Any]:
        return self._with_busy_retry(lambda: self._send_key(session, key))

    def _send_key(self, session: str, key: str) -> dict[str, Any]:
        if key not in _KNOWN_KEYS:
            raise AgentSocketError(
                "unknown-key",
                f"unknown key {key!r}; valid: {', '.join(KNOWN_KEYS)}",
            )
        target = self.resolve(session)
        with self._in(target) as connection:
            if self._supports_ok(target):
                request_id = f"key-{time.time_ns()}"
                connection.send({"type": "key", "key": key, "id": request_id})
                self._await_ok(connection, request_id, time.monotonic() + ACK_TIMEOUT)
            else:
                connection.send({"type": "key", "key": key})
            self._raise_input_error(connection, 0.15)
        return {"session": target.name, "key": key}

    @staticmethod
    def _raise_input_error(connection: FrameConnection, timeout: float) -> None:
        """Surface immediate busy/bad-request/unknown-key errors, ignore silence."""
        try:
            frame = connection.read_frame(timeout)
        except AgentSocketError:
            raise
        if frame and frame.get("type") == "bye":
            raise AgentSocketError("closed", "sockets were disabled in the session")

    # -- output --------------------------------------------------------

    def read_screen(self, session: str) -> dict[str, Any]:
        target = self.resolve(session)
        with FrameConnection(target.socket("out")) as connection:
            frame = connection.read_frame(READ_TIMEOUT)
            if frame is None:
                raise AgentSocketError("timeout", "the out socket sent no snapshot")
            if frame.get("type") not in ("snapshot", "update"):
                raise AgentSocketError("protocol", f"unexpected {frame.get('type')!r} frame from out")
            return _screen_result(target, frame)

    def run_command(
        self,
        session: str,
        command: str,
        timeout_s: float = 30.0,
    ) -> dict[str, Any]:
        return self._with_busy_retry(lambda: self._run_command(session, command, timeout_s))

    def _run_command(
        self,
        session: str,
        command: str,
        timeout_s: float = 30.0,
    ) -> dict[str, Any]:
        if not command:
            raise AgentSocketError("bad-request", "command must not be empty")
        # Normalize first, then drop the trailing newline: "echo ok\r\n" is one
        # line, not a multiline paste.
        normalized = command.replace("\r\n", "\n").replace("\r", "\n").rstrip("\n")
        _validate_text(normalized)
        try:
            timeout = max(0.1, min(float(timeout_s), MAX_COMMAND_TIMEOUT))
        except (TypeError, ValueError) as error:
            raise AgentSocketError("bad-request", f"invalid timeout_s: {error}") from error
        target = self.resolve(session)
        started = time.monotonic()
        deadline = started + timeout
        lines: dict[int, str] = {}
        gap_reason: str | None = None
        completion = "timeout"
        silence_source: str | None = None
        may_still_run = False
        command_status: str | None = None
        exit_code: int | None = None
        command_id: int | None = None
        active_id: int | None = None
        finished = False
        drained_max = 0
        local_quiet = 2.5

        with FrameConnection(target.socket("out")) as out:
            first = out.read_frame(READ_TIMEOUT)
            if first is None:
                raise AgentSocketError("timeout", "the out socket sent no snapshot")
            # Drain already queued command frames so a stale finished/silence is not ours.
            while True:
                frame = out.read_frame(0.05)
                if frame is None:
                    break
                if frame.get("type") == "command":
                    drained_max = max(drained_max, _safe_int(frame.get("commandId")))

            with self._in(target) as input_connection:
                input_connection.send({"type": "lines", "enabled": True})
                reply = self._in_reply(input_connection, "lines")
                head = _safe_int(reply.get("head"))
                try:
                    # One text frame: a multiline command stays a single paste
                    # instead of being submitted line by line. Do not press Enter
                    # before the text was accepted; the wait stays inside the
                    # caller's timeout. A plugin advertising atomic submit gets
                    # the Enter inside that same frame instead of a second one.
                    if self._supports_submit(target):
                        # An expired deadline must not submit: unlike the
                        # fallback path (text typed, Enter withheld until the
                        # acknowledgement checks the deadline), the atomic
                        # frame carries Enter with it, so check first.
                        if time.monotonic() >= deadline:
                            raise AgentSocketError(
                                "timeout", "run_command deadline expired before sending the command"
                            )
                        frame: dict[str, Any] = {"type": "text", "text": normalized, "submit": True}
                        if self._supports_ok(target):
                            request_id = f"text-{time.time_ns()}"
                            frame["id"] = request_id
                            input_connection.send(frame)
                            self._await_ok(input_connection, request_id, deadline)
                        else:
                            input_connection.send(frame)
                            self._await_text_accepted(input_connection, deadline)
                    else:
                        if self._supports_ok(target):
                            request_id = f"text-{time.time_ns()}"
                            input_connection.send({"type": "text", "text": normalized, "id": request_id})
                            self._await_ok(input_connection, request_id, deadline)
                        else:
                            input_connection.send({"type": "text", "text": normalized})
                            self._await_text_accepted(input_connection, deadline)
                        if self._supports_ok(target):
                            request_id = f"key-{time.time_ns()}"
                            input_connection.send({"type": "key", "key": "enter", "id": request_id})
                            self._await_ok(input_connection, request_id, deadline)
                        else:
                            input_connection.send({"type": "key", "key": "enter"})
                    self._raise_input_error(input_connection, 0.05)
                    sent_at = time.monotonic()
                    quiet_since = sent_at
                    while time.monotonic() < deadline:
                        remaining = deadline - time.monotonic()
                        frame = out.read_frame(min(remaining, 0.5))
                        if frame is None:
                            if time.monotonic() - quiet_since >= local_quiet:
                                completion = "silence"
                                silence_source = "local"
                                may_still_run = active_id is not None and not finished
                                break
                            continue
                        quiet_since = time.monotonic()
                        kind = frame.get("type")
                        if kind == "lines":
                            for item in frame.get("lines", []):
                                index = _safe_int(item.get("index"))
                                if index >= head:
                                    lines[index] = str(item.get("text", ""))
                        elif kind == "gap":
                            gap_reason = str(frame.get("reason", "unknown"))
                        elif kind == "command":
                            current_id = _safe_int(frame.get("commandId"))
                            event = frame.get("event")
                            if event == "started" and current_id > drained_max:
                                active_id = current_id
                                command_id = current_id
                                command_status = frame.get("status")
                                exit_code = frame.get("exitCode")
                            elif event == "finished":
                                ours = (
                                    (active_id is not None and current_id == active_id)
                                    or (active_id is None and current_id > drained_max)
                                )
                                if ours:
                                    completion = "event"
                                    finished = True
                                    command_id = current_id
                                    command_status = frame.get("status")
                                    exit_code = frame.get("exitCode")
                                    break
                            elif event == "silence":
                                ours = current_id > 0 and (
                                    (active_id is not None and current_id == active_id)
                                    or (active_id is None and current_id > drained_max)
                                )
                                if ours:
                                    completion = "silence"
                                    silence_source = "plugin"
                                    break
                        elif kind == "bye":
                            raise AgentSocketError("closed", "sockets were disabled in the session")
                    # Give the line stream a moment to flush the final output.
                    drain_until = time.monotonic() + 0.2
                    while time.monotonic() < drain_until:
                        frame = out.read_frame(drain_until - time.monotonic())
                        if frame is None:
                            break
                        if frame.get("type") == "lines":
                            for item in frame.get("lines", []):
                                index = _safe_int(item.get("index"))
                                if index >= head:
                                    lines[index] = str(item.get("text", ""))
                finally:
                    try:
                        input_connection.send({"type": "lines", "enabled": False})
                    except AgentSocketError:
                        pass

        ordered = [lines[index] for index in sorted(lines)]
        while ordered and not ordered[-1].strip():
            ordered.pop()
        truncated = len(ordered) > MAX_LINES
        if truncated:
            ordered = ordered[-MAX_LINES:]
        output, text_truncated = _truncate_tail("\n".join(ordered))
        result: dict[str, Any] = {
            "session": target.name,
            "output": output,
            "lines": len(ordered),
            "completion": completion,
            "status": command_status,
            "exitCode": exit_code,
            "commandId": command_id,
            "duration_s": round(time.monotonic() - started, 3),
            "truncated": truncated or text_truncated,
        }
        if silence_source:
            result["silence_source"] = silence_source
            result["may_still_run"] = may_still_run
        if gap_reason:
            result["gap"] = gap_reason
            result["truncated"] = True
        return result

    def wait_for(
        self,
        session: str,
        pattern: str | None = None,
        silence: bool = False,
        timeout_s: float = 30.0,
        quiet_s: float = 1.0,
    ) -> dict[str, Any]:
        if bool(pattern) == bool(silence):
            raise AgentSocketError("bad-request", "pass exactly one of pattern or silence")
        if silence and quiet_s <= 0:
            raise AgentSocketError("bad-request", "quiet_s must be positive")
        try:
            timeout = max(0.1, min(float(timeout_s), MAX_COMMAND_TIMEOUT))
        except (TypeError, ValueError) as error:
            raise AgentSocketError("bad-request", f"invalid timeout_s: {error}") from error
        target = self.resolve(session)
        try:
            regex = re.compile(pattern) if pattern else None
        except re.error as error:
            raise AgentSocketError("bad-request", f"invalid regular expression: {error}") from error
        started = time.monotonic()
        deadline = started + timeout
        with FrameConnection(target.socket("out")) as connection:
            frame = connection.read_frame(READ_TIMEOUT)
            if frame is None:
                raise AgentSocketError("timeout", "the out socket sent no snapshot")
            last_activity = time.monotonic()
            if regex is not None:
                matched = _match_frame(regex, frame)
                if matched is not None:
                    return _wait_result(target, True, "pattern", matched, started)
            while time.monotonic() < deadline:
                frame = connection.read_frame(min(0.2, max(0.0, deadline - time.monotonic())))
                now = time.monotonic()
                if frame is not None:
                    last_activity = now
                    if frame.get("type") == "bye":
                        raise AgentSocketError("closed", "sockets were disabled in the session")
                    if regex is not None:
                        matched = _match_frame(regex, frame)
                        if matched is not None:
                            return _wait_result(target, True, "pattern", matched, started)
                if silence and now - last_activity >= quiet_s:
                    return _wait_result(target, True, "silence", None, started)
        return _wait_result(target, False, "timeout", None, started)

    def tail_lines(self, session: str, n: int = 20, grace_s: float = 0.5) -> dict[str, Any]:
        return self._with_busy_retry(lambda: self._tail_lines(session, n, grace_s))

    def _tail_lines(self, session: str, n: int = 20, grace_s: float = 0.5) -> dict[str, Any]:
        try:
            count = max(1, min(int(n), MAX_LINES))
            grace = max(0.0, min(float(grace_s), 5.0))
        except (TypeError, ValueError, OverflowError) as error:
            raise AgentSocketError("bad-request", f"invalid n or grace_s: {error}") from error
        target = self.resolve(session)
        with self._in(target) as input_connection:
            request_id = f"tail-{time.time_ns()}"
            input_connection.send({"type": "snapshot", "id": request_id, "history": count})
            reply = self._in_reply(input_connection, "snapshot")
            history = reply.get("history")
            if isinstance(history, dict) and isinstance(history.get("lines"), list):
                items = history["lines"][-count:]
                selected = [str(item.get("text", "")) for item in items]
                text, truncated = _truncate_tail("\n".join(selected))
                return {
                    "session": target.name,
                    "lines": text.split("\n") if text else [],
                    "count": len(selected),
                    "source": "history",
                    "dropped": history.get("dropped"),
                    "next": history.get("next"),
                    "truncated": truncated,
                }

        snapshot_lines: list[str] = []
        streamed: dict[int, str] = {}
        with FrameConnection(target.socket("out")) as connection:
            frame = connection.read_frame(READ_TIMEOUT)
            if frame is None:
                raise AgentSocketError("timeout", "the out socket sent no snapshot")
            snapshot_lines = [str(line) for line in frame.get("lines", [])]
            with self._in(target) as input_connection:
                input_connection.send({"type": "lines", "enabled": True})
                reply = self._in_reply(input_connection, "lines")
                head = _safe_int(reply.get("head"))
                try:
                    deadline = time.monotonic() + grace
                    while time.monotonic() < deadline and len(streamed) < count:
                        frame = connection.read_frame(deadline - time.monotonic())
                        if frame is None:
                            break
                        if frame.get("type") == "lines":
                            for item in frame.get("lines", []):
                                index = _safe_int(item.get("index"))
                                if index >= head:
                                    streamed[index] = str(item.get("text", ""))
                        elif frame.get("type") == "bye":
                            raise AgentSocketError("closed", "sockets were disabled in the session")
                finally:
                    try:
                        input_connection.send({"type": "lines", "enabled": False})
                    except AgentSocketError:
                        pass
        snapshot = [line for line in snapshot_lines if line.strip()]
        fresh = [streamed[index] for index in sorted(streamed)]
        overlap = 0
        for size in range(min(len(snapshot), len(fresh)), 0, -1):
            if snapshot[-size:] == fresh[:size]:
                overlap = size
                break
        combined = snapshot + fresh[overlap:]
        selected = combined[-count:]
        text, truncated = _truncate("\n".join(selected))
        return {
            "session": target.name,
            "lines": text.split("\n") if text else [],
            "count": len(selected),
            "source": "lines" if streamed else "snapshot",
            "truncated": truncated,
        }


def _natural_key(name: str) -> tuple[Any, ...]:
    return tuple(int(part) if part.isdigit() else part for part in re.split(r"(\d+)", name))


def _screen_result(target: Session, frame: dict[str, Any]) -> dict[str, Any]:
    lines = [str(line) for line in frame.get("lines", [])]
    text, truncated = _truncate("\n".join(lines))
    return {
        "session": target.name,
        "title": target.title,
        "cwd": target.cwd,
        "columns": frame.get("columns"),
        "rows": frame.get("rows"),
        "buffer": frame.get("buffer", "primary"),
        # The out snapshot carries the live flag. meta.json is refreshed on a
        # 500 ms timer and can still say the previous DECSET 2004 state.
        "bracketedPaste": frame["bracketedPaste"] if "bracketedPaste" in frame else target.meta.get("bracketedPaste"),
        "framing": target.meta.get("framing"),
        "docs": target.meta.get("docs", {}),
        "in": target.meta.get("in", {}),
        "cursor": frame.get("cursor"),
        "seq": frame.get("seq"),
        "epoch": frame.get("epoch"),
        "lines": text.split("\n") if text else [],
        "truncated": truncated,
    }


def _match_frame(regex: re.Pattern[str], frame: dict[str, Any]) -> str | None:
    if frame.get("type") in ("snapshot", "update"):
        for line in frame.get("lines", []):
            if regex.search(str(line)):
                return str(line)
    elif frame.get("type") == "lines":
        for item in frame.get("lines", []):
            if regex.search(str(item.get("text", ""))):
                return str(item.get("text", ""))
    return None


def _wait_result(
    target: Session,
    matched: bool,
    reason: str,
    line: str | None,
    started: float,
) -> dict[str, Any]:
    result: dict[str, Any] = {
        "session": target.name,
        "matched": matched,
        "reason": reason,
        "elapsed_s": round(time.monotonic() - started, 3),
    }
    if line is not None:
        result["line"] = line
    return result
