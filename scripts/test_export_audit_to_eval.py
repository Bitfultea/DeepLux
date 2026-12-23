#!/usr/bin/env python3

import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path

from export_audit_to_eval import (
    DOCUMENT_DESCRIPTION,
    build_document,
    extract_scenarios,
    main,
    redact_text,
)


FORBIDDEN_SECRETS = [
    "sk-secret1234567890",
    "Bearer tok_abcdef123456",
    "/home/alice/secret.dproj",
    "C:\\Users\\bob\\proj.dproj",
    "C:/Users/bob",
]


def audit_line(action, result, **extra):
    record = {
        "v": 1,
        "ts": "2026-12-23T08:00:00.000",
        "actor": "agent",
        "action": action,
        "params": {},
        "result": result,
        "undoable": False,
    }
    record.update(extra)
    return json.dumps(record, ensure_ascii=False)


def iter_strings(node):
    if isinstance(node, str):
        yield node
    elif isinstance(node, dict):
        for value in node.values():
            yield from iter_strings(value)
    elif isinstance(node, list):
        for value in node:
            yield from iter_strings(value)


class ExportAuditToEvalTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.tmp = Path(temporary.name)

    def write_audit_dir(self, lines, name="agent-audit-20261223.jsonl"):
        (self.tmp / name).write_text("\n".join(lines) + "\n", encoding="utf-8")
        return str(self.tmp)

    def write_memory_file(self, entries, name="memory.json"):
        path = self.tmp / name
        path.write_text(json.dumps({"entries": entries}, ensure_ascii=False), encoding="utf-8")
        return str(path)

    def test_recurring_audit_failures_become_candidates_and_noise_is_filtered(self):
        audit_dir = self.write_audit_dir(
            [
                audit_line("tune_node_with_rollback", "error", errorCategory="verify_failed"),
                audit_line("tune_node_with_rollback", "error", errorCategory="verify_failed"),
                audit_line("tune_node_with_rollback", "error", errorCategory="verify_failed"),
                audit_line("add_module", "rejected"),
                audit_line("add_module", "rejected"),
                audit_line("set_node_parameter", "error", errorCategory="param_out_of_range"),
                audit_line("find_plugins_by_port", "ok"),
                "not-json{{{",
            ]
        )
        scenarios = extract_scenarios(audit_dir=audit_dir)

        self.assertEqual(len(scenarios), 2)
        by_action = {scenario["expectedTools"][0]: scenario for scenario in scenarios}
        self.assertEqual(set(by_action), {"tune_node_with_rollback", "add_module"})

        tune = by_action["tune_node_with_rollback"]
        self.assertTrue(tune["id"].startswith("eval_audit_tune_node_with_rollback_"))
        self.assertEqual(tune["category"], "regression")
        self.assertEqual(tune["source"], "audit_log")
        self.assertEqual(tune["occurrences"], 3)
        self.assertIn("tune_node_with_rollback", tune["goal"])
        self.assertIn("verify_failed", tune["goal"])

        add = by_action["add_module"]
        self.assertTrue(add["id"].startswith("eval_audit_add_module_"))
        self.assertEqual(add["occurrences"], 2)
        self.assertIn("rejected", add["goal"])

        serialized = json.dumps(scenarios, ensure_ascii=False)
        self.assertNotIn("set_node_parameter", serialized)
        self.assertNotIn("find_plugins_by_port", serialized)

    def test_min_occurrences_threshold_and_max_scenarios_cap(self):
        audit_dir = self.write_audit_dir(
            [
                audit_line("tool_a", "error", errorCategory="boom"),
                audit_line("tool_b", "rejected"),
                audit_line("tool_c", "error"),
            ]
        )
        self.assertEqual(extract_scenarios(audit_dir=audit_dir), [])

        lowered = extract_scenarios(audit_dir=audit_dir, min_occurrences=1)
        self.assertEqual(len(lowered), 3)

        capped = extract_scenarios(audit_dir=audit_dir, min_occurrences=1, max_scenarios=1)
        self.assertEqual(len(capped), 1)
        self.assertEqual(capped[0]["occurrences"], 1)

    def test_memory_entries_filter_by_status_and_kind(self):
        memory_file = self.write_memory_file(
            [
                {
                    "id": "mem_001",
                    "kind": "correction",
                    "rule": "Always confirm write operations before executing them.",
                    "rationale": "Writes are undoable but user-visible.",
                    "source": "post_edit_override",
                    "plugins": [],
                    "tools": ["set_node_parameter"],
                    "status": "active",
                    "evidenceCount": 3,
                },
                {
                    "id": "mem_002",
                    "kind": "failure_lesson",
                    "rule": "Validate port types before linking modules.",
                    "rationale": "",
                    "source": "runtime",
                    "plugins": ["FindCircle"],
                    "tools": ["find_plugins_by_port", "connect_ports"],
                    "status": "pinned",
                    "evidenceCount": 1,
                },
                {
                    "id": "mem_003",
                    "kind": "workflow_recipe",
                    "rule": "Batch parameter edits through transactions.",
                    "source": "user_feedback",
                    "plugins": [],
                    "tools": [],
                    "status": "active",
                    "evidenceCount": 0,
                },
                {
                    "id": "mem_004",
                    "kind": "correction",
                    "rule": "Superseded rule.",
                    "status": "superseded",
                    "tools": [],
                    "evidenceCount": 0,
                },
                {
                    "id": "mem_005",
                    "kind": "failure_lesson",
                    "rule": "Disabled lesson.",
                    "status": "disabled",
                    "tools": [],
                    "evidenceCount": 0,
                },
                {
                    "id": "mem_006",
                    "kind": "note",
                    "rule": "Not an eval-worthy kind.",
                    "status": "active",
                    "tools": [],
                    "evidenceCount": 0,
                },
            ]
        )
        scenarios = extract_scenarios(memory_file=memory_file)

        self.assertEqual([scenario["memoryId"] for scenario in scenarios], ["mem_001", "mem_002", "mem_003"])
        self.assertEqual(
            [scenario["category"] for scenario in scenarios],
            ["learned_correction", "learned_failure_lesson", "learned_workflow_recipe"],
        )
        for scenario in scenarios:
            self.assertEqual(scenario["source"], "agent_memory")
            self.assertTrue(scenario["id"].startswith("eval_mem_"))

        self.assertEqual(scenarios[0]["id"], "eval_mem_mem_001")
        self.assertIn("Always confirm write operations", scenarios[0]["goal"])
        self.assertIn("Rationale: Writes are undoable but user-visible.", scenarios[0]["goal"])
        self.assertEqual(scenarios[0]["expectedTools"], ["set_node_parameter"])
        self.assertEqual(scenarios[1]["expectedTools"], ["find_plugins_by_port", "connect_ports"])
        self.assertNotIn("expectedTools", scenarios[2])

    def test_redact_text_strips_secrets_and_home_paths(self):
        text = (
            "key sk-secret1234567890 used; header 'Bearer tok_abcdef123456'; "
            "project /home/alice/secret.dproj and C:\\Users\\bob\\proj.dproj and C:/Users/bob/notes.txt; "
            'api_key = "abcdef123456"'
        )
        redacted = redact_text(text)
        for forbidden in FORBIDDEN_SECRETS:
            self.assertNotIn(forbidden, redacted)
        self.assertIn("[REDACTED_SECRET]", redacted)
        self.assertIn("<HOME>", redacted)
        self.assertNotIn("abcdef123456", redacted)

    def test_secrets_never_appear_in_serialized_output(self):
        audit_dir = self.write_audit_dir(
            [
                audit_line(
                    "call_llm",
                    "error",
                    errorCategory="auth failed: sk-secret1234567890 while reading /home/alice/secret.dproj",
                ),
                audit_line(
                    "call_llm",
                    "error",
                    errorCategory="auth failed: sk-secret1234567890 while reading /home/alice/secret.dproj",
                ),
                audit_line("read_project", "rejected", errorCategory="denied for C:\\Users\\bob\\proj.dproj"),
                audit_line("read_project", "rejected", errorCategory="denied for C:\\Users\\bob\\proj.dproj"),
            ]
        )
        memory_file = self.write_memory_file(
            [
                {
                    "id": "mem_007",
                    "kind": "correction",
                    "rule": "Never paste Bearer tok_abcdef123456 into prompts.",
                    "rationale": "Leaked from C:/Users/bob/notes.txt",
                    "status": "active",
                    "tools": [],
                    "evidenceCount": 1,
                }
            ]
        )
        document = build_document(audit_dir=audit_dir, memory_file=memory_file)

        serialized = json.dumps(document, ensure_ascii=False)
        for forbidden in FORBIDDEN_SECRETS:
            self.assertNotIn(forbidden, serialized)
        # JSON escaping can mask backslash paths in the raw serialization, so also
        # walk every string value of the parsed document.
        for value in iter_strings(document):
            for forbidden in FORBIDDEN_SECRETS:
                self.assertNotIn(forbidden, value)
        self.assertIn("[REDACTED_SECRET]", serialized)
        self.assertIn("<HOME>", serialized)
        self.assertGreaterEqual(len(document["scenarios"]), 3)

    def test_cli_output_writes_valid_json(self):
        audit_dir = self.write_audit_dir(
            [
                audit_line("tune_node_with_rollback", "error", errorCategory="verify_failed"),
                audit_line("tune_node_with_rollback", "error", errorCategory="verify_failed"),
            ]
        )
        memory_file = self.write_memory_file(
            [
                {
                    "id": "mem_010",
                    "kind": "failure_lesson",
                    "rule": "Re-check port types after plugin upgrades.",
                    "status": "pinned",
                    "tools": ["find_plugins_by_port"],
                    "evidenceCount": 2,
                }
            ]
        )
        output = self.tmp / "candidates.json"
        code = main(["--audit-dir", audit_dir, "--memory-file", memory_file, "--output", str(output)])

        self.assertEqual(code, 0)
        document = json.loads(output.read_text(encoding="utf-8"))
        self.assertEqual(document["version"], 1)
        self.assertEqual(document["description"], DOCUMENT_DESCRIPTION)
        self.assertTrue(document["generatedAt"])
        self.assertIsInstance(document["scenarios"], list)
        self.assertGreater(len(document["scenarios"]), 0)
        for scenario in document["scenarios"]:
            self.assertIn("id", scenario)
            self.assertIn("category", scenario)
            self.assertIn("goal", scenario)
            self.assertIn("source", scenario)
        sources = {scenario["source"] for scenario in document["scenarios"]}
        self.assertEqual(sources, {"audit_log", "agent_memory"})

    def test_cli_prints_json_to_stdout_without_output_flag(self):
        audit_dir = self.write_audit_dir(
            [
                audit_line("add_module", "rejected", errorCategory="permission_denied"),
                audit_line("add_module", "rejected", errorCategory="permission_denied"),
            ]
        )
        buffer = io.StringIO()
        with contextlib.redirect_stdout(buffer):
            code = main(["--audit-dir", audit_dir])

        self.assertEqual(code, 0)
        document = json.loads(buffer.getvalue())
        self.assertEqual(document["version"], 1)
        self.assertEqual(len(document["scenarios"]), 1)
        self.assertEqual(document["scenarios"][0]["occurrences"], 2)

    def test_cli_reports_missing_inputs(self):
        with contextlib.redirect_stderr(io.StringIO()) as stderr:
            code = main(["--audit-dir", str(self.tmp / "missing")])
        self.assertEqual(code, 1)
        self.assertIn("audit directory does not exist", stderr.getvalue())

        missing_memory = self.tmp / "absent.json"
        with contextlib.redirect_stderr(io.StringIO()):
            code = main(["--memory-file", str(missing_memory)])
        self.assertEqual(code, 1)


if __name__ == "__main__":
    unittest.main()