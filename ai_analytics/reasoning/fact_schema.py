"""Fact vocabulary, rule model, and load-time validation for the rule base.

The knowledge base is data (JSON), never code: nothing loaded from it is ever
evaluated. Rules are positive Horn-style implications:
    premise_1 AND premise_2 AND ... -> conclusion
There is deliberately no negation: the absence of a fact is never evidence of
its opposite (e.g. no 'stop_loss_configured' fact does NOT imply
'stop_loss_missing'; that fact must be reported explicitly by its source).
"""
from __future__ import annotations

import json
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, FrozenSet, Optional, Tuple

KB_DIR = Path(__file__).resolve().parent.parent / "knowledge_base"
FACTS_PATH = KB_DIR / "facts.json"
RULES_PATH = KB_DIR / "rules.json"

FACT_ID_RE = re.compile(r"^[a-z][a-z0-9_]{0,63}$")
RULE_ID_RE = re.compile(r"^R[0-9]{1,4}$")
FAQ_REF_RE = re.compile(r"^faq-[0-9]{3}$")

OBSERVABLE = "observable"  # may be asserted as input, from an allowed origin
DERIVED = "derived"        # may only ever be produced by a rule


class KnowledgeBaseError(Exception):
    """The rule base itself is malformed (developer error, found at load time)."""


class InvalidFactError(ValueError):
    """An input fact is unknown, not assertable, or has a disallowed origin."""


@dataclass(frozen=True)
class FactDef:
    id: str
    type: str
    allowed_origins: Tuple[str, ...]
    description: str


@dataclass(frozen=True)
class Rule:
    id: str
    premises: FrozenSet[str]
    premises_ordered: Tuple[str, ...]
    conclusion: str
    explanation: str
    provenance: Dict[str, str]
    faq_refs: Tuple[str, ...]


@dataclass(frozen=True)
class KnowledgeBase:
    facts: Dict[str, FactDef]
    rules: Tuple[Rule, ...]
    origins: Tuple[str, ...]


def _read_json(path: Path) -> dict:
    try:
        with open(path, "r", encoding="utf-8") as fh:
            data = json.load(fh)
    except (OSError, json.JSONDecodeError) as exc:
        raise KnowledgeBaseError(f"Cannot read {path.name}: {exc}") from exc
    if not isinstance(data, dict):
        raise KnowledgeBaseError(f"{path.name} must contain a JSON object")
    return data


def _parse_facts(raw: dict) -> Tuple[Dict[str, FactDef], Tuple[str, ...]]:
    origins = tuple(raw.get("origins") or ())
    if not origins:
        raise KnowledgeBaseError("facts.json must declare a non-empty 'origins' list")

    facts: Dict[str, FactDef] = {}
    for item in raw.get("facts") or []:
        fid = item.get("id")
        if not isinstance(fid, str) or not FACT_ID_RE.match(fid):
            raise KnowledgeBaseError(f"Invalid fact identifier: {fid!r}")
        if fid in facts:
            raise KnowledgeBaseError(f"Duplicate fact identifier: {fid}")
        ftype = item.get("type")
        if ftype not in (OBSERVABLE, DERIVED):
            raise KnowledgeBaseError(f"Fact {fid}: type must be '{OBSERVABLE}' or '{DERIVED}'")
        allowed = tuple(item.get("allowed_origins") or ())
        for o in allowed:
            if o not in origins:
                raise KnowledgeBaseError(f"Fact {fid}: unknown origin {o!r}")
        if ftype == OBSERVABLE and not allowed:
            raise KnowledgeBaseError(f"Observable fact {fid} needs at least one allowed origin")
        if ftype == DERIVED and allowed:
            raise KnowledgeBaseError(f"Derived fact {fid} must not allow any input origin")
        facts[fid] = FactDef(fid, ftype, allowed, str(item.get("description", "")))
    if not facts:
        raise KnowledgeBaseError("facts.json defines no facts")
    return facts, origins


def _parse_rules(raw: dict, facts: Dict[str, FactDef]) -> Tuple[Rule, ...]:
    rules = []
    seen = set()
    for item in raw.get("rules") or []:
        rid = item.get("id")
        if not isinstance(rid, str) or not RULE_ID_RE.match(rid):
            raise KnowledgeBaseError(f"Invalid rule identifier: {rid!r}")
        if rid in seen:
            raise KnowledgeBaseError(f"Duplicate rule identifier: {rid}")
        seen.add(rid)

        premises = item.get("premises")
        if not isinstance(premises, list) or not premises:
            raise KnowledgeBaseError(f"Rule {rid}: needs at least one premise")
        if len(set(premises)) != len(premises):
            raise KnowledgeBaseError(f"Rule {rid}: duplicate premise")
        for p in premises:
            if p not in facts:
                raise KnowledgeBaseError(f"Rule {rid}: unknown premise fact {p!r}")

        conclusion = item.get("conclusion")
        if conclusion not in facts:
            raise KnowledgeBaseError(f"Rule {rid}: unknown conclusion fact {conclusion!r}")
        if facts[conclusion].type != DERIVED:
            raise KnowledgeBaseError(f"Rule {rid}: conclusion {conclusion!r} must be a derived fact")
        if conclusion in premises:
            raise KnowledgeBaseError(f"Rule {rid}: conclusion appears among its own premises")

        explanation = item.get("explanation")
        if not isinstance(explanation, str) or not explanation.strip():
            raise KnowledgeBaseError(f"Rule {rid}: missing explanation")
        provenance = item.get("provenance")
        if not isinstance(provenance, dict) or not provenance.get("basis") or not provenance.get("reference"):
            raise KnowledgeBaseError(f"Rule {rid}: provenance needs 'basis' and 'reference'")
        faq_refs = tuple(item.get("faq_refs") or ())
        for ref in faq_refs:
            if not FAQ_REF_RE.match(str(ref)):
                raise KnowledgeBaseError(f"Rule {rid}: bad FAQ reference {ref!r}")

        rules.append(Rule(
            id=rid,
            premises=frozenset(premises),
            premises_ordered=tuple(premises),
            conclusion=conclusion,
            explanation=explanation.strip(),
            provenance={k: str(v) for k, v in provenance.items()},
            faq_refs=faq_refs,
        ))
    if not rules:
        raise KnowledgeBaseError("rules.json defines no rules")
    return tuple(rules)


def _check_no_cycles(rules: Tuple[Rule, ...]) -> None:
    """Reject rule sets where a fact (transitively) depends on itself."""
    graph: Dict[str, set] = {}
    for r in rules:
        graph.setdefault(r.conclusion, set()).update(r.premises)

    WHITE, GREY, BLACK = 0, 1, 2
    colour = {node: WHITE for node in graph}

    def visit(node: str, path: list) -> None:
        colour[node] = GREY
        path.append(node)
        for nxt in graph.get(node, ()):
            if nxt not in graph:
                continue  # observable fact, cannot be part of a cycle
            if colour[nxt] == GREY:
                cycle = path[path.index(nxt):] + [nxt]
                raise KnowledgeBaseError("Rule cycle detected: " + " -> ".join(cycle))
            if colour[nxt] == WHITE:
                visit(nxt, path)
        path.pop()
        colour[node] = BLACK

    for node in list(graph):
        if colour[node] == WHITE:
            visit(node, [])


def load_knowledge_base(
    facts_path: Optional[Path] = None, rules_path: Optional[Path] = None
) -> KnowledgeBase:
    """Load and fully validate the rule base. Raises KnowledgeBaseError if invalid."""
    facts, origins = _parse_facts(_read_json(Path(facts_path or FACTS_PATH)))
    rules = _parse_rules(_read_json(Path(rules_path or RULES_PATH)), facts)
    _check_no_cycles(rules)
    return KnowledgeBase(facts=facts, rules=rules, origins=origins)