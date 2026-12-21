"""Unit tests for the forward-chaining engine and rule-base validation.

Run from the repo root:   python -m unittest ai_analytics.tests.test_forward_chaining -v
No database, network, Gemini or environment variables are required.
"""
import json
import tempfile
import unittest
from pathlib import Path

from ai_analytics.reasoning import (
    InvalidFactError,
    KnowledgeBaseError,
    forward_chain,
    load_knowledge_base,
)

KB = load_knowledge_base()

U, A = "user_statement", "application_data"


def run(*facts):
    """facts: ids; position/stop-loss/take-profit facts automatically use application_data."""
    items = [{"id": f, "origin": A if f in {"position_open", "stop_loss_missing", "take_profit_missing", "both_exit_levels_missing_on_same_position"} else U}
             for f in facts]
    return forward_chain(KB, items)


def write_kb(tmp, facts, rules):
    fp, rp = Path(tmp) / "facts.json", Path(tmp) / "rules.json"
    fp.write_text(json.dumps({"origins": [U], "facts": facts}), encoding="utf-8")
    rp.write_text(json.dumps({"rules": rules}), encoding="utf-8")
    return fp, rp


def fdef(fid, ftype="observable"):
    return {"id": fid, "type": ftype, "allowed_origins": [U] if ftype == "observable" else [], "description": fid}


def rdef(rid, premises, conclusion):
    return {"id": rid, "premises": premises, "conclusion": conclusion, "explanation": "x",
            "provenance": {"basis": "test", "reference": "test"}, "faq_refs": []}


class TestRules(unittest.TestCase):
    # ── valid premise combinations ─────────────────────────────────────
    def test_01_r1_insufficient_funds(self):
        r = run("transfer_failed", "insufficient_available_balance")
        self.assertEqual(r["inferred_facts"], ["likely_insufficient_funds", "check_available_balance"])
        self.assertEqual(r["applied_rules"], ["R1", "R7"])

    def test_02_r2_invalid_recipient(self):
        r = run("transfer_failed", "recipient_account_invalid")
        self.assertEqual(r["inferred_facts"], ["verify_recipient_account"])
        self.assertEqual(r["applied_rules"], ["R2"])

    def test_03_r3_self_transfer(self):
        r = run("transfer_failed", "transfer_to_self")
        self.assertEqual(r["inferred_facts"], ["self_transfer_not_supported"])

    def test_04_r4_stop_loss(self):
        r = run("position_open", "stop_loss_missing")
        self.assertEqual(r["inferred_facts"], ["stop_loss_not_configured"])

    def test_05_r5_take_profit(self):
        r = run("position_open", "take_profit_missing")
        self.assertEqual(r["inferred_facts"], ["take_profit_not_configured"])

    def test_06_r8_order_waiting_for_price(self):
        r = run("order_not_executed", "order_has_target_price", "limit_price_not_reached")
        self.assertEqual(r["inferred_facts"], ["order_waiting_for_price"])

    def test_07_r9_order_waiting_for_liquidity(self):
        r = run("order_not_executed", "insufficient_market_liquidity")
        self.assertEqual(r["inferred_facts"], ["order_waiting_for_liquidity"])

    def test_08_r10_unknown_status(self):
        r = run("order_status_unknown")
        self.assertEqual(r["inferred_facts"], ["check_order_status_in_open_orders"])

    # ── rule chains ────────────────────────────────────────────────────
    def test_09_chain_r4_r5_r6(self):
        r = run("position_open", "stop_loss_missing", "take_profit_missing", "both_exit_levels_missing_on_same_position")
        self.assertEqual(r["applied_rules"], ["R4", "R5", "R6"])
        self.assertIn("no_exit_orders_configured", r["inferred_facts"])

    def test_10_chain_order_in_trace(self):
        r = run("transfer_failed", "insufficient_available_balance")
        self.assertEqual([s["rule_id"] for s in r["trace"]], ["R1", "R7"])
        self.assertEqual([s["step"] for s in r["trace"]], [1, 2])

    # ── missing / unrelated facts (no false positives) ─────────────────
    def test_11_missing_premise_transfer_failed_alone(self):
        self.assertEqual(run("transfer_failed")["inferred_facts"], [])

    def test_12_missing_premise_balance_without_failure(self):
        self.assertEqual(run("insufficient_available_balance")["inferred_facts"], [])

    def test_13_missing_one_of_three_premises(self):
        r = run("order_not_executed", "order_has_target_price")
        self.assertEqual(r["inferred_facts"], [])

    def test_14_unrelated_facts_do_not_cross_fire(self):
        r = run("transfer_to_self", "order_not_executed")
        self.assertEqual(r["inferred_facts"], [])

    def test_15_absence_is_not_negative_evidence(self):
        # position_open alone must NOT imply stop_loss_not_configured.
        r = run("position_open")
        self.assertEqual(r["inferred_facts"], [])

    def test_16_empty_fact_list(self):
        r = forward_chain(KB, [])
        self.assertEqual((r["inferred_facts"], r["applied_rules"]), ([], []))
        self.assertIn("No rule", r["explanation"])

    # ── duplicates / independence / determinism ────────────────────────
    def test_17_duplicate_input_facts_fire_once(self):
        r = run("transfer_failed", "transfer_failed", "transfer_to_self", "transfer_to_self")
        self.assertEqual(r["applied_rules"], ["R3"])
        self.assertEqual(r["initial_facts"], ["transfer_failed", "transfer_to_self"])

    def test_18_multiple_independent_rules(self):
        r = run("transfer_failed", "insufficient_available_balance", "recipient_account_invalid")
        self.assertEqual(set(r["applied_rules"]), {"R1", "R2", "R7"})

    def test_19_input_order_does_not_matter(self):
        a = run("transfer_failed", "insufficient_available_balance", "recipient_account_invalid")
        b = run("recipient_account_invalid", "insufficient_available_balance", "transfer_failed")
        for key in ("initial_facts", "inferred_facts", "applied_rules", "explanation"):
            self.assertEqual(a[key], b[key])

    # ── validation / security ──────────────────────────────────────────
    def test_20_unknown_fact_rejected(self):
        with self.assertRaises(InvalidFactError):
            run("drop_table_users")

    def test_21_derived_fact_cannot_be_asserted(self):
        with self.assertRaises(InvalidFactError):
            run("likely_insufficient_funds")

    def test_22_wrong_origin_rejected(self):
        # The model/user may not assert position facts: they need application_data.
        with self.assertRaises(InvalidFactError):
            forward_chain(KB, [{"id": "stop_loss_missing", "origin": U}])

    def test_23_non_string_fact_rejected(self):
        with self.assertRaises(InvalidFactError):
            forward_chain(KB, [123])

    # ── trace content ──────────────────────────────────────────────────
    def test_24_trace_has_explanation_provenance_and_origins(self):
        r = run("position_open", "stop_loss_missing")
        step = r["trace"][0]
        self.assertTrue(step["explanation"])
        self.assertTrue(step["provenance"]["reference"])
        self.assertEqual(step["premise_origins"], {"position_open": A, "stop_loss_missing": A})
        self.assertEqual(r["faq_refs"], ["faq-028"])

    # ── every shipped rule has a positive test ─────────────────────────
    def test_25_every_rule_fires_from_its_own_premises(self):
        def expand(fact):
            if KB.facts[fact].type == "observable":
                return {fact}
            producer = next(r for r in KB.rules if r.conclusion == fact)
            out = set()
            for p in producer.premises:
                out |= expand(p)
            return out

        for rule in KB.rules:
            base = set()
            for p in rule.premises:
                base |= expand(p)
            r = run(*sorted(base))
            self.assertIn(rule.id, r["applied_rules"], f"{rule.id} did not fire")
            self.assertIn(rule.conclusion, r["inferred_facts"])

    def test_26_every_rule_has_documentation(self):
        for rule in KB.rules:
            self.assertTrue(rule.explanation, rule.id)
            self.assertTrue(rule.provenance.get("reference"), rule.id)
            if rule.provenance.get('basis') == 'faq':
                self.assertTrue(rule.faq_refs, rule.id)


class TestKnowledgeBaseValidation(unittest.TestCase):
    def load(self, facts, rules):
        with tempfile.TemporaryDirectory() as tmp:
            fp, rp = write_kb(tmp, facts, rules)
            return load_knowledge_base(fp, rp)

    def test_shipped_rule_base_is_valid(self):
        self.assertGreaterEqual(len(KB.rules), 25)

    def test_duplicate_rule_ids_detected(self):
        with self.assertRaisesRegex(KnowledgeBaseError, "Duplicate rule"):
            self.load([fdef("a"), fdef("b", "derived")],
                      [rdef("R1", ["a"], "b"), rdef("R1", ["a"], "b")])

    def test_unknown_fact_in_rule_detected(self):
        with self.assertRaisesRegex(KnowledgeBaseError, "unknown premise"):
            self.load([fdef("a"), fdef("b", "derived")], [rdef("R1", ["nope"], "b")])

    def test_invalid_fact_identifier_detected(self):
        with self.assertRaisesRegex(KnowledgeBaseError, "Invalid fact identifier"):
            self.load([fdef("Bad-ID")], [rdef("R1", ["a"], "b")])

    def test_conclusion_must_be_derived(self):
        with self.assertRaisesRegex(KnowledgeBaseError, "must be a derived"):
            self.load([fdef("a"), fdef("b")], [rdef("R1", ["a"], "b")])

    def test_cycle_detected(self):
        facts = [fdef("seed"), fdef("x", "derived"), fdef("y", "derived")]
        rules = [rdef("R1", ["seed", "y"], "x"), rdef("R2", ["x"], "y")]
        with self.assertRaisesRegex(KnowledgeBaseError, "cycle"):
            self.load(facts, rules)

    def test_max_iteration_safeguard(self):
        # Rules listed in reverse dependency order need one pass per link.
        facts = [fdef("a"), fdef("b", "derived"), fdef("c", "derived"), fdef("d", "derived")]
        rules = [rdef("R3", ["c"], "d"), rdef("R2", ["b"], "c"), rdef("R1", ["a"], "b")]
        kb = self.load(facts, rules)
        capped = forward_chain(kb, ["a"], max_iterations=1)
        self.assertTrue(capped["truncated"])
        full = forward_chain(kb, ["a"])
        self.assertFalse(full["truncated"])
        self.assertEqual(full["inferred_facts"], ["b", "c", "d"])


if __name__ == "__main__":
    unittest.main()