#!/usr/bin/env python3
"""Freeze check for docs/call-handoff.md.

The handoff contract is normative for PJ-HO-05, so its transition tables,
bounds and test-oracle mapping are checked mechanically. A missing branch is
a contract gap, not a rendering preference.
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DOC = ROOT / "docs/call-handoff.md"

MESSAGES = ["request", "ready", "complete", "cancel", "reject"]
FAULT_EVENTS = ["loss", "timeout", "trust-change", "partition", "restart",
                "user-leave"]
EVENTS = MESSAGES + FAULT_EVENTS
DUPLICATE_BEHAVIOUR = {"ignore", "respond-same", "resend-ready", "n/a"}
SOURCE_STATES = ["Idle", "Quiescing", "Paused", "Closed"]
TARGET_STATES = ["Idle", "JoiningMuted", "WaitingForReady", "Activating",
                 "Active", "Failed"]
FAULTS = ["loss", "duplication", "reordering", "timeout", "trust-change",
          "partition", "restart"]
INVARIANT_IDS = ["INV-NO-AUTO-RESUME", "INV-FENCE-COMMIT-BEFORE-READY",
                 "INV-NO-TARGET-PUBLISH-BEFORE-READY", "INV-ONE-TARGET",
                 "INV-MEMBER-INSTANCE", "INV-COOPERATIVE-ONLY",
                 "INV-JOIN-ANYWAY-MUTED", "INV-NO-MEDIA-TRANSFER",
                 "INV-BOUNDS"]
CONSTANTS = {
    "wire-type": "org.lightning.call.handoff",
    "wire-version": "1",
    "envelope-cap": "4096",
    "handoff-id": "32",
    "source-epoch": "32",
    "scalar-id-max": "255",
    "target-deadline": "10000",
    "tombstones": "256",
    "tombstone-ttl": "600",
    "max-response-retransmissions": "3",
    "max-accepted-targets": "1",
    "max-outgoing-operations": "1",
}
PROSE_SECTIONS = ["Executor baseline", "Wire envelope", "Scope and trust",
                  "Member instance binding", "Publishing fence",
                  "Threat model", "UI contract", "Rejected alternatives"]
CASE_RE = re.compile(r"^[a-z][a-z0-9-]*\.[a-z][a-z0-9-]*$")


def section(text, title):
    match = re.search(r"^## " + re.escape(title) + r"\s*$", text, re.M)
    return None if match is None else text[match.end():]


def table(text, title):
    body = section(text, title)
    if body is None:
        return None
    lines = body.splitlines()
    rows = []
    started = False
    for line in lines:
        stripped = line.strip()
        if not started:
            if stripped.startswith("|"):
                started = True
            elif stripped.startswith("## "):
                return None
            else:
                continue
        if not stripped.startswith("|"):
            break
        rows.append([cell.strip() for cell in stripped.strip("|").split("|")])
    if len(rows) < 2:
        return None
    header = rows[0]
    data = [row for row in rows[1:]
            if not all(re.fullmatch(r":?-{3,}:?", cell) for cell in row)]
    if any(len(row) != len(header) for row in data):
        return None
    return [dict(zip(header, row)) for row in data]


class CallHandoffContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = DOC.read_text() if DOC.is_file() else ""

    def test_contract_document_exists(self):
        self.assertTrue(DOC.is_file(), "docs/call-handoff.md is missing")

    def test_the_decision_record_is_frozen(self):
        rows = table(self.text, "Decision record")
        self.assertIsNotNone(rows, "Decision record table is missing")
        record = {row["Item"]: row["Value"] for row in rows}
        self.assertIn("Choice", record)
        rejected = [item for item in record
                    if item.startswith("Rejected alternative:")]
        self.assertGreaterEqual(len(rejected), 6)
        for item in ("Matrix SDK", "Matrix SDK UI", "Matrix SDK base"):
            self.assertIn("0.18.0", record.get(item, ""), item)
        branches = record.get("Dependency branches", "")
        self.assertIn("271da705b2f4b9c3fc2dcf48119301152dcf342a", branches)
        self.assertIn("e6772efdf29f22da90377c8a8badfb350f0aa01f", branches)
        self.assertIn("28dcd3ae3854988b5c406529ed2a1ecd156a19f5",
                      record.get("Public baseline", ""))
        self.assertIn("Opus", record.get("Review gate", ""))

    def test_the_documented_sections_are_not_empty(self):
        for title in PROSE_SECTIONS:
            body = section(self.text, title)
            self.assertIsNotNone(body, "missing section: " + title)
            next_heading = re.search(r"^## ", body, re.M)
            prose = body[:next_heading.start()] if next_heading else body
            self.assertGreater(len(prose.strip()), 200,
                               "thin section: " + title)

    def test_states_are_declared_once_per_owner(self):
        rows = table(self.text, "States")
        self.assertIsNotNone(rows, "States table is missing")
        declared = {"source": [], "target": []}
        for row in rows:
            self.assertIn(row["Owner"], declared)
            declared[row["Owner"]].append(row["State"])
            self.assertTrue(row["Meaning"])
        self.assertEqual(declared["source"], SOURCE_STATES)
        self.assertEqual(declared["target"], TARGET_STATES)

    def test_protocol_constants_match_the_frozen_bounds(self):
        rows = table(self.text, "Protocol constants")
        self.assertIsNotNone(rows, "Protocol constants table is missing")
        values = {row["Constant"]: row["Value"] for row in rows}
        for name, value in CONSTANTS.items():
            self.assertEqual(values.get(name), value, name)

    def _transition_rows(self, title, states):
        rows = table(self.text, title)
        self.assertIsNotNone(rows, title + " table is missing")
        for row in rows:
            self.assertIn(row["State"], states, row["State"])
            self.assertIn(row["Event"], EVENTS, row["Event"])
            self.assertTrue(row["Guard"], title + " guard")
            self.assertTrue(row["Action"], title + " action")
            self.assertIn(row["Next state"], states, row["Next state"])
            self.assertIn(row["On duplicate"], DUPLICATE_BEHAVIOUR)
            if row["Event"] in MESSAGES:
                self.assertNotEqual(row["On duplicate"], "n/a",
                                    "message rows need duplicate behaviour")
            else:
                self.assertEqual(row["On duplicate"], "n/a",
                                 "fault rows do not duplicate")
        return rows

    def _assert_every_message_is_handled(self, rows, states, title):
        for state in states:
            for event in MESSAGES:
                matches = [row for row in rows
                           if row["State"] == state and row["Event"] == event]
                self.assertTrue(matches, title + ": no " + event +
                                " handler in " + state)

    def test_source_every_message_has_a_finite_handler(self):
        rows = self._transition_rows("Source transitions", SOURCE_STATES)
        self._assert_every_message_is_handled(rows, SOURCE_STATES, "source")

    def test_target_every_message_has_a_finite_handler(self):
        rows = self._transition_rows("Target transitions", TARGET_STATES)
        self._assert_every_message_is_handled(rows, TARGET_STATES, "target")

    def test_every_fault_has_a_scheduled_branch_and_test(self):
        rows = table(self.text, "Fault schedules")
        self.assertIsNotNone(rows, "Fault schedules table is missing")
        self.assertEqual([row["Fault"] for row in rows], FAULTS)
        for row in rows:
            self.assertTrue(row["Branch it exercises"])
            self.assertTrue(row["Expected outcome"])

    def test_invariants_are_named_and_have_an_oracle(self):
        rows = table(self.text, "Invariants")
        self.assertIsNotNone(rows, "Invariants table is missing")
        self.assertEqual([row["ID"] for row in rows], INVARIANT_IDS)
        for row in rows:
            self.assertGreater(len(row["Statement"]), 40, row["ID"])
            self.assertTrue(row["Enforced by"], row["ID"])

    def test_every_referenced_case_is_planned_once(self):
        planned_rows = table(self.text, "Planned PJ-HO-05 cases")
        self.assertIsNotNone(planned_rows, "Planned cases table is missing")
        planned = {}
        for row in planned_rows:
            case = row["Case"]
            self.assertRegex(case, CASE_RE)
            self.assertNotIn(case, planned, "duplicate case: " + case)
            self.assertTrue(row["Covers"], case)
            planned[case] = row["Covers"]

        referenced = set()
        for title, states in (("Source transitions", SOURCE_STATES),
                              ("Target transitions", TARGET_STATES)):
            for row in table(self.text, title) or []:
                self.assertIn(row["PJ-HO-05 test"], planned,
                              title + " references unknown case " +
                              row["PJ-HO-05 test"])
                referenced.add(row["PJ-HO-05 test"])
        for row in table(self.text, "Fault schedules") or []:
            self.assertIn(row["PJ-HO-05 test"], planned)
            referenced.add(row["PJ-HO-05 test"])
        for row in table(self.text, "Invariants") or []:
            for case in re.split(r",\s*", row["Enforced by"]):
                self.assertIn(case, planned, row["ID"] + " unknown case")
                referenced.add(case)
        for row in table(self.text, "Protocol constants") or []:
            self.assertIn(row["PJ-HO-05 test"], planned)
            referenced.add(row["PJ-HO-05 test"])
        self.assertEqual(set(planned), referenced, "orphan planned cases")


if __name__ == "__main__":
    unittest.main()
