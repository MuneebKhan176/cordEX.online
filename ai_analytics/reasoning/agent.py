"""CORDEX trading Knowledge-Based Agent: TELL percepts, ASK action, TELL action."""
from typing import Any, Iterable, Mapping
from .engine import forward_chain
from .fact_schema import KnowledgeBase

ACTIONS = {
    "no_exit_orders_configured": ("review_both_exit_levels", 10, "Review both stop-loss and take-profit levels in the Futures panel."),
    "stop_loss_not_configured": ("review_stop_loss", 20, "Review whether a stop-loss level should be configured."),
    "take_profit_not_configured": ("review_take_profit", 30, "Review whether a take-profit level should be configured."),
    "likely_insufficient_funds": ("check_available_balance", 40, "Compare the requested transfer with available balance."),
    "verify_recipient_account": ("verify_recipient", 50, "Verify the recipient account number."),
    "self_transfer_not_supported": ("explain_self_transfer", 60, "Transfers to the same account are not supported."),
    "order_waiting_for_price": ("explain_limit_order", 70, "The order's limit-price condition has not been reached."),
    "limit_buy_waiting_for_price": ("explain_limit_buy", 71, "A buy limit order normally waits while market price is above its limit."),
    "limit_sell_waiting_for_price": ("explain_limit_sell", 72, "A sell limit order normally waits while market price is below its limit."),
    "order_waiting_for_liquidity": ("explain_liquidity", 80, "Insufficient compatible liquidity can leave an order unfilled."),
    "check_order_status_in_open_orders": ("check_order_status", 90, "Check Open Orders and trade history for the current status."),
    "leverage_amplifies_exposure": ("explain_leverage", 100, "Leverage increases exposure relative to margin and can amplify gains and losses."),
    "loss_sensitivity_amplified_by_leverage": ("explain_leverage_downside", 110, "Leverage amplifies sensitivity to adverse price moves; this is not a liquidation prediction."),
    "gain_sensitivity_amplified_by_leverage": ("explain_leverage_upside", 120, "Leverage also amplifies sensitivity to favourable price moves; gains are not guaranteed."),
    "cross_margin_shared_collateral": ("explain_cross_margin", 130, "Cross margin uses eligible account margin as shared collateral, subject to platform rules."),
    "isolated_margin_position_collateral": ("explain_isolated_margin", 140, "Isolated margin assigns collateral to an individual position, subject to platform rules."),
}

class KnowledgeBasedAgent:
    """A stateless request step over a persistent declarative fact/rule base."""
    def __init__(self, knowledge_base: KnowledgeBase):
        self.knowledge_base = knowledge_base

    def run(self, percepts: Iterable[Mapping[str, Any] | str]) -> dict[str, Any]:
        result = forward_chain(self.knowledge_base, list(percepts))
        for step in result["trace"]:
            premises = " ∧ ".join(p.upper() for p in step["premises"])
            step["inference_rule"] = "GENERALIZED_MODUS_PONENS"
            step["logical_sentence"] = f"({premises}) ⇒ {step['conclusion'].upper()}"
        result["inference_metadata"] = {
            "method": "forward_chaining_with_generalized_modus_ponens",
            "sound": True, "complete_for_definite_horn_rule_base": True,
            "absence_is_not_negation": True,
        }
        known = set(result["initial_facts"]) | set(result["inferred_facts"])
        recommendations = [
            {"derived_from": fact, "action": action, "priority": priority, "recommendation": message}
            for fact in known if fact in ACTIONS
            for action, priority, message in [ACTIONS[fact]]
        ]
        recommendations.sort(key=lambda x: (x["priority"], x["action"]))
        selected = recommendations[0] if recommendations else {
            "derived_from": None, "action": "request_clarifying_information", "priority": 999,
            "recommendation": "No rule has enough supported premises; ask for one missing fact rather than guessing.",
        }
        action_sentence = "ACTION_" + selected["action"].upper()
        result.update({
            "agent": "CORDEX Trading Knowledge-Based Agent",
            "recommendations": recommendations,
            "agent_cycle": {
                "steps": [
                    {"number": 1, "operation": "TELL", "purpose": "Add current percept sentences to working knowledge.", "sentences": [
                        {"sentence": fid.upper(), "truth_value": True, "origin": origin}
                        for fid, origin in sorted(result["fact_origins"].items())]},
                    {"number": 2, "operation": "ASK", "purpose": "Query which support action follows from known facts.",
                     "result": {"selected_action": selected, "other_recommendations": recommendations[1:]}},
                    {"number": 3, "operation": "TELL", "purpose": "Record the chosen advisory action sentence.",
                     "sentence": action_sentence, "executed": False,
                     "note": "Advisory only; no trade or account mutation was performed."},
                ],
                "selected_action": selected["action"], "action_executed": False,
                "working_memory_after_action": {
                    "known_fact_sentences": sorted(fid.upper() for fid in known),
                    "chosen_action_sentence": action_sentence,
                },
            },
        })
        return result
