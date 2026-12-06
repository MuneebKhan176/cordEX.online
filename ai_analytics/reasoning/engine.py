"""Deterministic forward-chaining inference engine.

Given a set of validated facts (each with a provenance origin) the engine
repeatedly fires every rule whose COMPLETE premise set is already known,
adds the rule's conclusion, and stops when a full pass adds nothing new or a
defensive iteration limit is hit. It returns the inferred facts and a trace
of exactly which rules fired and why.

No LLM, database, network or randomness is involved: the same input always
produces the same output.
"""
from __future__ import annotations

import time
from typing import Any, Dict, Iterable, List, Mapping, Union

from .fact_schema import DERIVED, InvalidFactError, KnowledgeBase

DEFAULT_MAX_ITERATIONS = 100
DEFAULT_ORIGIN = "user_statement"

FactInput = Union[str, Mapping[str, Any]]


def _normalise_input(kb: KnowledgeBase, facts: Iterable[FactInput]) -> Dict[str, str]:
    """Validate input facts. Returns {fact_id: origin}, de-duplicated."""
    known: Dict[str, str] = {}
    for item in facts:
        if isinstance(item, str):
            fid, origin = item, DEFAULT_ORIGIN
        elif isinstance(item, Mapping):
            fid, origin = item.get("id"), item.get("origin", DEFAULT_ORIGIN)
        else:
            raise InvalidFactError("Each fact must be an identifier or an {id, origin} object")

        definition = kb.facts.get(fid) if isinstance(fid, str) else None
        if definition is None:
            raise InvalidFactError(f"Unknown fact identifier: {fid!r}")
        if definition.type == DERIVED:
            raise InvalidFactError(f"Fact {fid!r} can only be derived by a rule, not asserted")
        if origin not in definition.allowed_origins:
            raise InvalidFactError(
                f"Fact {fid!r} cannot be asserted with origin {origin!r} "
                f"(allowed: {', '.join(definition.allowed_origins)})"
            )
        known.setdefault(fid, origin)  # duplicates are ignored, first origin wins
    return known


def forward_chain(
    kb: KnowledgeBase,
    facts: Iterable[FactInput],
    max_iterations: int = DEFAULT_MAX_ITERATIONS,
) -> Dict[str, Any]:
    """Run forward chaining and return facts, applied rule IDs and a derivation trace."""
    started = time.perf_counter()
    initial = _normalise_input(kb, facts)

    origins: Dict[str, str] = dict(initial)  # known fact -> origin ('derived' for inferred ones)
    inferred: List[str] = []
    applied: List[str] = []
    trace: List[Dict[str, Any]] = []

    iterations = 0
    truncated = False
    changed = True
    while changed:
        if iterations >= max_iterations:
            truncated = True
            break
        iterations += 1
        changed = False
        for rule in kb.rules:  # fixed order -> deterministic traces
            if rule.conclusion in origins:
                continue  # already known: a rule fires at most once per conclusion
            if rule.premises.issubset(origins):
                origins[rule.conclusion] = "derived"
                inferred.append(rule.conclusion)
                applied.append(rule.id)
                trace.append({
                    "step": len(trace) + 1,
                    "rule_id": rule.id,
                    "premises": list(rule.premises_ordered),
                    "premise_origins": {p: origins[p] for p in rule.premises_ordered},
                    "conclusion": rule.conclusion,
                    "conclusion_description": kb.facts[rule.conclusion].description,
                    "explanation": rule.explanation,
                    "provenance": dict(rule.provenance),
                    "faq_refs": list(rule.faq_refs),
                })
                changed = True

    faq_refs = sorted({ref for step in trace for ref in step["faq_refs"]})
    if trace:
        explanation = " ".join(f"[{s['rule_id']}] {s['explanation']}" for s in trace)
    else:
        explanation = "No rule had all of its premises satisfied by the supplied facts."

    return {
        "success": True,
        "initial_facts": sorted(initial),
        "fact_origins": dict(sorted(initial.items())),
        "inferred_facts": inferred,
        "applied_rules": applied,
        "trace": trace,
        "explanation": explanation,
        "faq_refs": faq_refs,
        "iterations": iterations,
        "truncated": truncated,
        "inference_time_ms": round((time.perf_counter() - started) * 1000, 3),
    }