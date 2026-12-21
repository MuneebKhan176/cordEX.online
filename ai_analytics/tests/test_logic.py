"""Tests for lecture-aligned propositional syntax, semantics and inference."""
import unittest
from ai_analytics.reasoning.logic import (
    LogicSyntaxError, ModelLimitError, evaluate, parse, all_models,
    model_check_entails, entails_by_contradiction, theorem_prove,
    satisfiable, valid, logically_equivalent,
)

class TestPropositionalLogic(unittest.TestCase):
    def test_five_connectives_and_precedence(self):
        model={"P":True,"Q":False,"R":True}
        self.assertFalse(evaluate(parse("NOT P"),model))
        self.assertFalse(evaluate(parse("P AND Q"),model))
        self.assertTrue(evaluate(parse("P OR Q"),model))
        self.assertFalse(evaluate(parse("P IMPLIES Q"),model))
        self.assertFalse(evaluate(parse("P IFF Q"),model))
        self.assertEqual(parse("NOT P AND Q OR R IMPLIES P IFF Q")[0],"iff")
    def test_trailing_whitespace_is_accepted(self):
        self.assertTrue(model_check_entails(["P \n"], "P")["entailed"])
    def test_implication_is_not_causation(self):
        self.assertTrue(evaluate(parse("P => Q"),{"P":False,"Q":False}))
    def test_models_and_entailment(self):
        self.assertEqual(len(list(all_models(["P","Q","R"]))),8)
        self.assertTrue(model_check_entails(["P","P => Q"],"Q")["entailed"])
        self.assertFalse(model_check_entails(["P OR Q"],"P")["entailed"])
        self.assertTrue(entails_by_contradiction(["P","P => Q"],"Q")["entailed"])
    def test_validity_and_satisfiability(self):
        self.assertTrue(valid("P OR NOT P")["valid"])
        self.assertTrue(satisfiable(["P OR Q"])["satisfiable"])
        self.assertFalse(satisfiable(["P","NOT P"])["satisfiable"])
    def test_modus_ponens_and_and_elimination(self):
        proof=theorem_prove(["P AND Q","Q => R"],"R")
        self.assertTrue(proof["proven"])
        self.assertIn("AND_ELIMINATION",[x["rule"] for x in proof["proof_steps"]])
        self.assertIn("MODUS_PONENS",[x["rule"] for x in proof["proof_steps"]])
    def test_standard_equivalences(self):
        self.assertTrue(logically_equivalent("P AND Q","Q AND P"))
        self.assertTrue(logically_equivalent("P OR Q","Q OR P"))
        self.assertTrue(logically_equivalent("(P AND Q) AND R","P AND (Q AND R)"))
        self.assertTrue(logically_equivalent("(P OR Q) OR R","P OR (Q OR R)"))
        self.assertTrue(logically_equivalent("NOT (NOT P)","P"))
        self.assertTrue(logically_equivalent("P => Q","NOT Q => NOT P"))
        self.assertTrue(logically_equivalent("P => Q","NOT P OR Q"))
        self.assertTrue(logically_equivalent("P IFF Q","(P => Q) AND (Q => P)"))
        self.assertTrue(logically_equivalent("NOT (P AND Q)","NOT P OR NOT Q"))
        self.assertTrue(logically_equivalent("NOT (P OR Q)","NOT P AND NOT Q"))
        self.assertTrue(logically_equivalent("P AND (Q OR R)","(P AND Q) OR (P AND R)"))
        self.assertTrue(logically_equivalent("P OR (Q AND R)","(P OR Q) AND (P OR R)"))
    def test_invalid_syntax_and_model_limit(self):
        with self.assertRaises(LogicSyntaxError): parse("P AND")
        with self.assertRaises(ModelLimitError):
            model_check_entails([], " AND ".join(f"P{i}" for i in range(17)))
if __name__=="__main__": unittest.main()
