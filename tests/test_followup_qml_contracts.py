#!/usr/bin/env python3
"""Reply and Space placement entry points must use their presentation gates."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]


class FollowupQmlContracts(unittest.TestCase):
    def test_reply_entry_points_use_the_reply_preview(self):
        for name in ("MessageDelegate.qml", "TimelinePane.qml"):
            with self.subTest(qml=name):
                source = (ROOT / "qml" / name).read_text()
                self.assertRegex(
                    source,
                    r"\bpreviewText\s*=\s*(?:root\s*\.\s*)?timelineModel\s*\.\s*"
                    r"replyPreviewForEvent\s*\(\s*eventId\s*\)",
                    name + " must use the dedicated reply preview",
                )

    def test_automation_panel_can_scope_a_rule_to_a_room(self):
        source = (ROOT / "qml" / "AutomationPanel.qml").read_text()
        self.assertIn('objectName: "automationRuleRoomScope"', source)
        self.assertRegex(
            source,
            r'(?s)property string roomScope: "any".*?'
            r'readonly property string scopedRoomId:\s*'
            r'root\.roomScope === "current" \? root\.currentRoomId : ""',
            "the current-room scope must resolve to app.currentRoomId",
        )
        self.assertRegex(source, r'enabled: root\.currentRoomId !== ""')
        add = re.search(r"addRule\((.*?)\)\s*!== \"\"", source, re.S)
        self.assertIsNotNone(add)
        self.assertIn("root.scopedRoomId", add.group(1))
        self.assertNotIn('""', add.group(1))
        preview = re.search(r"previewRule\((.*?)\)\s*\n", source, re.S)
        self.assertIsNotNone(preview)
        self.assertEqual(preview.group(1).count("root.scopedRoomId"), 2)
        self.assertNotIn('""', preview.group(1))
        self.assertIn("root.roomNameFor(modelData.roomId)", source)
        # Segment labels may carry a room name, which is untrusted text.
        segmented = (ROOT / "qml" / "SegmentedControl.qml").read_text()
        self.assertIn("textFormat: Text.PlainText", segmented)
        # A "current" scope with no current room must not submit.
        self.assertRegex(
            source,
            r'readonly property bool scopeAvailable:\s*'
            r'root\.roomScope !== "current" \|\| root\.currentRoomId !== ""',
        )
        for button in ("automationAddRule", "automationPreviewRule"):
            with self.subTest(button=button):
                block = re.search(
                    rf'objectName: "{button}".*?enabled:(.*?)onClicked:',
                    source, re.S)
                self.assertIsNotNone(block)
                self.assertIn("root.scopeAvailable", block.group(1))
        # Room names arrive after load; bindings must re-evaluate on changes.
        self.assertIn("property int roomListRevision: 0", source)
        for handler in ("onDataChanged", "onModelReset", "onRowsInserted"):
            self.assertIn(f"function {handler}() {{ root.roomListRevision++ }}",
                          source)
        self.assertGreaterEqual(source.count("var _rev = root.roomListRevision"), 2)

    def test_both_creation_modes_gate_placement_on_the_space_permission(self):
        source = (ROOT / "qml/NewConversationDialog.qml").read_text()
        gate = re.search(r"readonly property bool spacePlacementAvailable:(.*?)(?=\n\n)", source, re.S)
        self.assertIsNotNone(gate)
        self.assertIn("app.spaces.activeSpaceCanManageChildren", gate.group(1))
        self.assertIn("visible: root.spacePlacementAvailable", source)
        self.assertIn("active: root.spacePlacementAvailable", source)
        # A stale checked toggle cannot submit placement after permission is revoked.
        self.assertEqual(source.count("spaceId: (spacePlacementAvailable && addToSpaceChecked)"), 2)


if __name__ == "__main__":
    unittest.main()
