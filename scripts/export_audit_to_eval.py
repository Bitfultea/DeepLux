#!/usr/bin/env python3
"""Export offline Agent audit logs and memory entries into eval scenario candidates.

Reads ``agent-audit-*.jsonl`` records and an optional ``memory.json`` produced by
the DeepLux Agent runtime, and emits redacted regression-eval candidates that are
schema-compatible with ``docs/baseline/agent-eval-scenarios.json``.

Everything runs offline against local files only: no network access, no
third-party packages. Every emitted text field passes through ``redact_text`` so
API keys and user home paths never reach the output document.
"""

import argparse
from datetime import datetime, timezone
import json
import re
import sys
from pathlib import Path


AUDIT_FILE_GLOB = "agent-audit-*.jsonl"
DOCUMENT_VERSION = 1
DOCUMENT_DESCRIPTION = "Auto-extracted DeepLux Agent Regression Eval Candidates (redacted)"
DEFAULT_MIN_OCCURRENCES = 2
DEFAULT_MAX_SCENARIOS = 20
FAILURE_RESULTS = ("error", "rejected")
MEMORY_STATUSES = ("active", "pinned")
MEMORY_KINDS = ("correction", "failure_lesson", "workflow_recipe")

SECRET_PLACEHOLDER = "[REDACTED_SECRET]"
HOME_PLACEHOLDER = "<HOME>"

_SECRET_PATTERNS = (
    re.compile(r"sk-[A-Za-z0-9_-]{8,}"),
    re.compile(r"Bearer\s+[A-Za-z0-9._-]{8,}", re.IGNORECASE),
    re.compile(r"api[_-]?key\s*[:=]\s*[\"']?[A-Za-z0-9._-]{6,}[\"']?", re.IGNORECASE),
)
_HOME_PATTERNS = (
    re.compile(r"/home/[^/\s\"']+"),
    re.compile(r"/Users/[^/\s\"']+"),
    re.compile(r"C:\\Users\\[^\\\s\"']+"),
    re.compile(r"C:/Users/[^/\s\"']+"),
)
_ID_SANITIZER = re.compile(r"[^0-9A-Za-z]+")


def redact_text(text: str) -> str:
    """Strip API-key-like secrets and user home paths from free text."""
    result = text
    for pattern in _SECRET_PATTERNS:
        result = pattern.sub(SECRET_PLACEHOLDER, result)
    for pattern in _HOME_PATTERNS:
        result = pattern.sub(HOME_PLACEHOLDER, result)
    return result


def _sanitize_id_part(value) -> str:
    """Redact then reduce an identifier to a safe ``[0-9A-Za-z_]`` fragment."""
    sanitized = _ID_SANITIZER.sub("_", redact_text(str(value))).strip("_")
    return sanitized or "unknown"


def iter_audit_records(audit_dir):
    """Yield parsed objects from ``agent-audit-*.jsonl``, skipping malformed lines."""
    directory = Path(audit_dir)
    for path in sorted(directory.glob(AUDIT_FILE_GLOB)):
        with path.open("r", encoding="utf-8", errors="replace") as handle:
            for line in handle:
                line = line.strip()
                if not line:
                    continue
                try:
                    record = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if isinstance(record, dict):
                    yield record


def load_memory_entries(memory_file):
    """Load the ``entries`` array from a ``memory.json`` file."""
    path = Path(memory_file)
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (json.JSONDecodeError, UnicodeDecodeError) as exc:
        raise ValueError(f"memory file is not valid JSON: {path} ({exc})") from exc
    entries = document.get("entries") if isinstance(document, dict) else None
    if not isinstance(entries, list):
        raise ValueError(f"memory file has no `entries` array: {path}")
    return [entry for entry in entries if isinstance(entry, dict)]


def scenarios_from_audit(records, min_occurrences=DEFAULT_MIN_OCCURRENCES):
    """Group recurring error/rejected audit records and emit candidate scenarios."""
    counts = {}
    for record in records:
        result = record.get("result")
        if result not in FAILURE_RESULTS:
            continue
        action = record.get("action")
        if not isinstance(action, str) or not action:
            continue
        detail = record.get("errorCategory")
        if not isinstance(detail, str) or not detail:
            detail = result
        key = (action, detail)
        counts[key] = counts.get(key, 0) + 1

    scenarios = []
    per_action = {}
    for (action, detail), count in sorted(counts.items(), key=lambda item: (-item[1], item[0])):
        if count < min_occurrences:
            continue
        per_action[action] = per_action.get(action, 0) + 1
        goal = redact_text(
            f"Agent tool action '{action}' repeatedly ended as {detail} "
            f"({count} occurrences in the audit log); add a regression eval that prevents "
            f"this failure or rejection from recurring."
        )
        scenarios.append(
            {
                "id": f"eval_audit_{_sanitize_id_part(action)}_{per_action[action]}",
                "category": "regression",
                "goal": goal,
                "expectedTools": [redact_text(action)],
                "source": "audit_log",
                "occurrences": count,
            }
        )
    return scenarios


def scenarios_from_memory(entries):
    """Emit candidate scenarios from active/pinned learned-memory entries."""
    scenarios = []
    for entry in entries:
        if entry.get("status") not in MEMORY_STATUSES or entry.get("kind") not in MEMORY_KINDS:
            continue

        goal_parts = []
        rule = entry.get("rule")
        if isinstance(rule, str) and rule.strip():
            goal_parts.append(redact_text(rule))
        rationale = entry.get("rationale")
        if isinstance(rationale, str) and rationale.strip():
            goal_parts.append("Rationale: " + redact_text(rationale))

        scenario = {
            "id": f"eval_mem_{_sanitize_id_part(entry.get('id'))}",
            "category": f"learned_{entry.get('kind')}",
            "goal": " ".join(goal_parts),
        }
        tools = entry.get("tools")
        if isinstance(tools, list):
            cleaned_tools = [redact_text(str(tool)) for tool in tools if isinstance(tool, str) and tool]
            if cleaned_tools:
                scenario["expectedTools"] = cleaned_tools
        scenario["source"] = "agent_memory"
        scenario["memoryId"] = redact_text(str(entry.get("id") or ""))
        scenarios.append(scenario)
    return scenarios


def extract_scenarios(
    audit_dir=None,
    memory_file=None,
    min_occurrences=DEFAULT_MIN_OCCURRENCES,
    max_scenarios=DEFAULT_MAX_SCENARIOS,
):
    """Build the candidate scenario list from an audit directory and/or memory file."""
    scenarios = []
    if audit_dir:
        directory = Path(audit_dir)
        if not directory.is_dir():
            raise FileNotFoundError(f"audit directory does not exist: {audit_dir}")
        scenarios.extend(scenarios_from_audit(iter_audit_records(directory), min_occurrences))
    if memory_file:
        path = Path(memory_file)
        if not path.is_file():
            raise FileNotFoundError(f"memory file does not exist: {memory_file}")
        scenarios.extend(scenarios_from_memory(load_memory_entries(path)))
    return scenarios[: max(0, int(max_scenarios))]


def build_document(
    audit_dir=None,
    memory_file=None,
    min_occurrences=DEFAULT_MIN_OCCURRENCES,
    max_scenarios=DEFAULT_MAX_SCENARIOS,
):
    """Build the full eval-candidates document (baseline-compatible schema)."""
    return {
        "version": DOCUMENT_VERSION,
        "description": DOCUMENT_DESCRIPTION,
        "generatedAt": datetime.now(timezone.utc).isoformat(timespec="seconds").replace("+00:00", "Z"),
        "scenarios": extract_scenarios(audit_dir, memory_file, min_occurrences, max_scenarios),
    }


def build_parser():
    parser = argparse.ArgumentParser(
        description="Export offline Agent audit logs / memory entries to redacted eval scenario candidates."
    )
    parser.add_argument("--audit-dir", help="directory containing agent-audit-*.jsonl files")
    parser.add_argument("--memory-file", help="path to a memory.json exported by the Agent memory store")
    parser.add_argument(
        "--min-occurrences",
        type=int,
        default=DEFAULT_MIN_OCCURRENCES,
        help="minimum recurring count for an audit failure group (default: %(default)s)",
    )
    parser.add_argument("--output", help="output JSON path (default: print the document to stdout)")
    parser.add_argument(
        "--max-scenarios",
        type=int,
        default=DEFAULT_MAX_SCENARIOS,
        help="maximum number of scenarios to emit (default: %(default)s)",
    )
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    try:
        document = build_document(args.audit_dir, args.memory_file, args.min_occurrences, args.max_scenarios)
    except (OSError, ValueError) as exc:
        print(f"export_audit_to_eval: {exc}", file=sys.stderr)
        return 1

    payload = json.dumps(document, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        try:
            Path(args.output).write_text(payload, encoding="utf-8")
        except OSError as exc:
            print(f"export_audit_to_eval: cannot write output file: {exc}", file=sys.stderr)
            return 1
        print(f"Wrote {len(document['scenarios'])} scenario(s) to {args.output}")
    else:
        try:
            sys.stdout.write(payload)
        except UnicodeEncodeError:
            # Console cannot represent the text (e.g. non-UTF8 Windows code page).
            sys.stdout.write(json.dumps(document, ensure_ascii=True, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())