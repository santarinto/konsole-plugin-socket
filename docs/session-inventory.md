<!-- SPDX-FileCopyrightText: 2026 Ilya Glazkov <santarinto@gmail.com> -->
<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Read-only session inventory contract

External consumers such as a Plasma tray applet or dashboard can read a
versioned, metadata-only JSON inventory of enabled Konsole Agent Sockets
sessions without becoming an interactive terminal client. The contract is
implemented by the same `AgentSockets` code as MCP and the JSON CLI:

- Python: `AgentSockets().inventory()` and
  `AgentSockets().revalidate_path(path, identity)`;
- CLI: `konsole-agent-discover inventory` and
  `konsole-agent-discover revalidate --path ... --identity ...`.

This is not a web service and has no network listener. A consumer runs the
module or CLI locally as the same user as Konsole and reads `stdout` JSON.

`inventory` **never opens the `in` or `out` sockets** and never reads screen
contents, scrollback, terminal emulation state, command history or foreground
process state. It only reads filesystem metadata and the bounded regular
`meta.json` file, checks ownership and file types, and checks whether
`konsolePid` is alive with `kill(pid, 0)`. `availabilityBasis` is therefore
always `"metadata-only"`.

## Envelope

```json
{
  "inventoryVersion": 1,
  "generatedAt": "2027-01-01T12:34:56.789Z",
  "availabilityBasis": "metadata-only",
  "sessions": []
}
```

- `inventoryVersion`: integer contract version, currently `1`. New additive
  fields do not bump it; breaking changes would bump it.
- `generatedAt`: UTC ISO-8601 timestamp with millisecond precision and `Z`,
  generated once per snapshot.
- `availabilityBasis`: always `"metadata-only"`.
- `sessions`: array sorted by natural directory name, including both present
  and stale discovery entries. A missing runtime root yields an empty array,
  not an error.

Each session object has a stable shape in both `present` and `stale` states:

```json
{
  "session": "ai-server-4c1e9a2b",
  "path": "/run/user/1000/konsole-agent/ai-server-4c1e9a2b",
  "id": 1,
  "sessionId": 1,
  "instanceId": "6f5a4b3c-2d1e-4f0a-9b8c-7d6e5f4a3b2c",
  "identity": "6f5a4b3c-2d1e-4f0a-9b8c-7d6e5f4a3b2c",
  "startedAt": "2027-01-01T12:00:00.000Z",
  "name": "ai-server",
  "title": "fox — ai-server : zsh",
  "animal": "fox",
  "project": "ai-server",
  "role": "deepseek",
  "agent": "deepseek",
  "model": null,
  "labels": {
    "project": "ai-server",
    "role": "deepseek",
    "agent": "deepseek"
  },
  "cwd": "/home/example/projects/ai-server",
  "columns": 120,
  "rows": 34,
  "shellPid": 12345,
  "konsolePid": 12300,
  "windowId": 1,
  "bracketedPaste": false,
  "status": "present",
  "reason": null
}
```

A complete two-session example, including a stale row, is committed at
[`docs/examples/session-inventory.json`](examples/session-inventory.json).

## Field semantics

| Field | Source and meaning |
| --- | --- |
| `session` | Discovery directory name (`<session-base>-<8-hex-hash>` for current plugins, or a legacy name). This is an alias/path component, not a lifetime identity. |
| `path` | Absolute, validated path of that discovery directory. Use it for **Copy socket path**; revalidate before copying (see below). |
| `id`, `sessionId` | Konsole session id from `meta.json` (`sessionId` falls back to legacy `id`). |
| `instanceId` | Plugin-generated non-empty string of one enabled-socket lifetime. `null` only when the field is absent or JSON `null` (legacy metadata). Other types (object/array/number/boolean) and unusable strings (empty, surrounded by whitespace, over 128 UTF-16 code units, or containing control/bidi/line-separator characters) are invalid metadata: the row is `stale`, `instanceId`/`identity` are `null`, and no string coercion is performed. |
| `identity` | Valid `instanceId`; for legacy metadata (absent/null `instanceId`) the weaker `legacy-pid:<konsolePid>` fallback when the pid is usable; `null` when metadata is invalid or the legacy pid is unusable. Compare this value on revalidation. |
| `startedAt` | Plugin enable timestamp string from `meta.json`, or `null`. |
| `name` | Human-readable session name from `meta.json`, or `null`. |
| `title` | Current terminal title from `meta.json` (may include an animal prefix), or `null`. Never infer other fields from it. |
| `animal` | Structured nullable animal label allocated by the plugin for this socket lifetime, e.g. `"fox"`. `null` when the plugin did not allocate one: `AnimalTabTitles=false`, opt-out, a tab renamed manually before allocation, an allocation released after a manual rename, legacy metadata without the additive field, or invalid metadata. Never inferred from `title`. |
| `project`, `role`, `agent` | Explicit labels from `KONSOLE_AGENT_PROJECT`, `KONSOLE_AGENT_ROLE`, `KONSOLE_AGENT_AGENT` at enable time. Unknown labels are `null`; they are never guessed from cwd, title, process or screen. `labels` contains only the non-null keys. |
| `model` | Always `null`. The plugin reads no model identity; consumers must not invent one. |
| `cwd`, `columns`, `rows`, `shellPid`, `konsolePid`, `windowId`, `bracketedPaste` | Existing discovery metadata, with safe defaults (`null` or `0`) when missing/invalid. |
| `status` | `"present"` or `"stale"`. `present` means the entry passed the metadata-only checks below; it does **not** mean the `out` socket answered an interactive probe. |
| `reason` | `null` when `present`; a human-readable stale reason otherwise. |

The contract intentionally has **no busy state, context usage, model or
prompt/command state** field. Those require interactive probing or data the
plugin does not expose; leave them absent rather than fabricating values.

## Presence, validation and stale reasons

An entry is `present` only when all of these metadata-only checks pass:

1. The runtime root is opened by directory descriptor with `O_DIRECTORY |
   O_NOFOLLOW` and owned by the current uid. A root symlink is rejected; if
   the kernel reports `ENOTDIR` for that no-follow open, a no-follow relative
   stat still classifies the path as a symlink rather than as a plain
   non-directory (the failed open is never retried). An actually missing root
   (`ENOENT`) yields an empty `sessions` array, while permission, I/O,
   `ENOTDIR` and other failures propagate as errors instead of being reported
   as an empty inventory.
2. The session entry is opened relative to that root descriptor with
   `O_DIRECTORY | O_NOFOLLOW` and checked by `fstat` for ownership and type;
   pathname replacement by a symlink or a different directory cannot redirect
   the checks. `ENOTDIR` is classified with a no-follow stat relative to the
   same descriptor for the same reason.
3. `meta.json` is stat'ed and opened relative to the checked session directory
   descriptor, with `O_NOFOLLOW` and `O_NONBLOCK` on Unix; the opened file is
   re-checked by `fstat` for owner, regular-file type and size, then read up to
   the 1 MiB limit and parsed as a JSON object. Its `instanceId` must be
   absent/null (legacy) or a usable string; malformed shapes are rejected
   rather than string-coerced.
4. `konsolePid` is a positive in-range pid that is currently alive.
5. `in` and `out` are stat'ed relative to the session directory descriptor as
   owned Unix socket nodes, not symlinks. Neither is connected to or probed.
6. `meta.json` is read again through the same directory descriptor; if
   `instanceId`, `identity`, explicit labels or `animal` changed during
   validation (for example the directory was disabled and re-enabled), or the
   re-read metadata is invalid, the entry is marked stale.
7. Before returning `present`, the runtime-root pathname and the entry name
   under the checked root descriptor are checked to still refer to the opened
   root and session directory inodes. A swap to an outside-root symlink or a
   replacement directory makes the record stale.

Validation failures produce `status: "stale"` and a `reason` such as a
symlink/owner/type error, malformed or oversized metadata, missing metadata,
a dead Konsole process, a missing socket, or a concurrent session change.
`session` and `path` are always populated; fields successfully read before a
later failure may remain populated (for example `identity` of a dead-pid
entry), while missing or malformed fields use `null`/`0` defaults. Stale
entries are never opened, connected to or modified by the inventory call.

### Legacy metadata fallback and malformed instance ids

An absent `instanceId` key or an explicit JSON `null` is legacy metadata. Its
`identity` falls back to `legacy-pid:<konsolePid>` when the Konsole pid is
usable; the same legacy fallback is accepted by `revalidate`. This fallback has
limitations: it only identifies the recorded Konsole process id, not one
enabled-socket lifetime. If the OS later reuses that pid, or metadata is
edited, the legacy identity can coincide with another process and is not as
strong as the per-lifetime `instanceId` written by current plugins. It exists
only for old metadata; current plugins always write `instanceId`.

A present but invalid `instanceId` is **not** legacy and never falls back to
`legacy-pid`: objects, arrays, numbers, booleans, empty/whitespace-only or
whitespace-padded strings, strings over 128 UTF-16 code units, and strings
containing control, bidi, surrogate (`Cs`, including JSON-escaped lone
surrogates) or line-separator characters produce `status: "stale"` with an
`instanceId` explanation, `instanceId: null` and `identity: null`. Such a row
cannot be revalidated as valid, including with a stringified form of the
malformed value (`"{'bad': 'shape'}"` is never an identity), and interactive
listing rejects the same shapes instead of coercing them.
`AgentSockets.resolve()` applies the same validation on every lookup path
(directory, absolute path, name, session id and instance id) and
`Session.identity`/`Session.instance_id` raise a protocol error for malformed
metadata instead of silently using the legacy fallback; only an absent or
`null` `instanceId` uses the legacy fallback.

Surrogate code points in other free-text metadata fields are replaced with
U+FFFD in inventory/revalidate output, and a session directory name/path that
is not valid Unicode text (for example an invalid UTF-8 filename represented
with surrogateescape) is reported stale with a sanitized path rather than
crashing JSON output. Labels and `animal` containing surrogates are rejected
like other invalid label characters. Normal Unicode (Cyrillic, emoji, ...) is
preserved unchanged, and the CLI emits strict UTF-8 JSON for all metadata and
error fields.

The local plugin's `meta.json` version remains `1`: `animal` is an additive
nullable field, and older metadata without it yields `animal: null`. New
consumers must accept absent fields and legacy `identity` values. Existing
`list` output stays additive: `path` and `animal` are added without renaming
or removing old fields. `list_sessions` still probes `out` for its `live`
field; use `inventory` when metadata-only access is required.

## Revalidate before copying a path

A discovery directory path can be removed when sockets are disabled or
Konsole exits, and a later enable/restart can allocate the same path to a
different socket lifetime. A remembered path is therefore a hint, not an
identity. Before putting a path on the clipboard or reusing a stored path:

1. Read it from an inventory row with `status: "present"` and a non-null
   `identity`.
2. Immediately before the copy/use, run the metadata-only revalidation:

```sh
konsole-agent-discover revalidate \
    --path "$INVENTORY_PATH" --identity "$INVENTORY_IDENTITY"
```

or in Python:

```python
result = AgentSockets().revalidate_path(path, identity)
if not (result["valid"] and result["identityMatches"] and result["session"]["status"] == "present"):
    # Refresh inventory; do not copy or use the stale path.
    ...
```

`revalidate` returns:

```json
{
  "inventoryVersion": 1,
  "generatedAt": "2027-01-01T12:34:57.123Z",
  "availabilityBasis": "metadata-only",
  "expectedIdentity": "6f5a4b3c-2d1e-4f0a-9b8c-7d6e5f4a3b2c",
  "identityMatches": true,
  "valid": true,
  "status": "present",
  "reason": null,
  "session": { "...": "same record shape as inventory" }
}
```

The CLI exits `0` only when `valid` is `true` (present and identity matches),
and exits `1` for a stale/mismatched result (it still prints the JSON) or for
a request error. The path must be the exact absolute directory path returned by
inventory, directly under the runtime root; relative paths, traversal,
symlinks and paths outside the root are rejected. A replaced or reused
directory keeps its name but changes `identity` (or disappears), so
`identityMatches` becomes `false`/`valid` becomes `false`. Revalidation is
still a point-in-time check with no lock: the session can close immediately
after it, so a client that later drives a session should verify its identity
again rather than trusting a copied path as durable state.
