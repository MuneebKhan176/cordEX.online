"""Tests for the CORDEX trading knowledge-agent cycle."""
import unittest
from ai_analytics.reasoning import KnowledgeBasedAgent, load_knowledge_base

class TestKnowledgeBasedTradingAgent(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.agent=KnowledgeBasedAgent(load_knowledge_base())
    def test_limit_buy_cycle(self):
        result=self.agent.run([
            {"id":"limit_buy_order","origin":"user_statement"},
            {"id":"market_price_above_limit","origin":"user_statement"},
        ])
        self.assertIn("limit_buy_waiting_for_price",result["inferred_facts"])
        self.assertEqual([s["operation"] for s in result["agent_cycle"]["steps"]],["TELL","ASK","TELL"])
        self.assertFalse(result["agent_cycle"]["action_executed"])
    def test_long_adverse_move_and_leverage(self):
        result=self.agent.run([
            {"id":"long_position","origin":"user_statement"},
            {"id":"market_price_falling","origin":"user_statement"},
            {"id":"leverage_in_use","origin":"user_statement"},
        ])
        self.assertIn("long_position_adverse_move",result["inferred_facts"])
        self.assertIn("loss_sensitivity_amplified_by_leverage",result["inferred_facts"])
    def test_absence_is_not_negation(self):
        result=self.agent.run([{"id":"position_open","origin":"application_data"}])
        self.assertNotIn("stop_loss_not_configured",result["inferred_facts"])
        self.assertTrue(result["inference_metadata"]["absence_is_not_negation"])
    def test_missing_exit_levels_must_belong_to_same_position(self):
        result=self.agent.run([
            {"id":"position_open","origin":"application_data"},
            {"id":"stop_loss_missing","origin":"application_data"},
            {"id":"take_profit_missing","origin":"application_data"},
        ])
        self.assertNotIn("no_exit_orders_configured",result["inferred_facts"])
    def test_user_cannot_assert_derived_fact(self):
        from ai_analytics.reasoning import InvalidFactError
        with self.assertRaises(InvalidFactError):
            self.agent.run([{"id":"limit_buy_waiting_for_price","origin":"user_statement"}])
if __name__=="__main__": unittest.main()
