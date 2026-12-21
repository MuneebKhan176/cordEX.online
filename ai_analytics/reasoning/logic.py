"""Propositional logic for CORDEX: syntax, semantics, model checking and proofs.

Connective precedence follows AI 211 Lecture 27:
NOT > AND > OR > IMPLIES > IFF. Model checking is complete within the
configured symbol bound. The rule-based prover uses sound And-Elimination
and Modus Ponens, but is intentionally not complete for arbitrary logic.
"""
from __future__ import annotations
import itertools
import re

class LogicSyntaxError(ValueError):
    """Malformed propositional sentence."""

class ModelLimitError(ValueError):
    """Truth-table request exceeds the configured symbol bound."""

TOKEN_RE = re.compile(r"\s*(<->|<=>|->|=>|&&|\|\||[()!~¬∧&∨|⇒⇔]|[A-Za-z][A-Za-z0-9_]*|.)")
ALIASES = {
    "!": "NOT", "~": "NOT", "¬": "NOT", "NOT": "NOT",
    "&": "AND", "&&": "AND", "∧": "AND", "AND": "AND",
    "|": "OR", "||": "OR", "∨": "OR", "OR": "OR",
    "->": "IMPLIES", "=>": "IMPLIES", "⇒": "IMPLIES", "IMPLIES": "IMPLIES",
    "<->": "IFF", "<=>": "IFF", "⇔": "IFF", "IFF": "IFF",
}

def tokenize(source):
    if not isinstance(source, str) or not source.strip():
        raise LogicSyntaxError("A sentence must be a non-empty string")
    result, pos = [], 0
    while pos < len(source):
        if source[pos:].isspace():
            break
        m = TOKEN_RE.match(source, pos)
        if not m:
            raise LogicSyntaxError(f"Invalid token at position {pos}")
        token = m.group(1)
        pos = m.end()
        if token.isspace():
            continue
        upper = token.upper()
        if token in ("(", ")"):
            result.append(token)
        elif upper in ("TRUE", "FALSE"):
            result.append(upper)
        elif upper in ALIASES:
            result.append(ALIASES[upper])
        elif re.fullmatch(r"[A-Za-z][A-Za-z0-9_]*", token):
            result.append(upper)
        else:
            raise LogicSyntaxError(f"Unsupported token: {token!r}")
    return result

class Parser:
    def __init__(self, tokens):
        self.tokens, self.i = tokens, 0
    def current(self):
        return self.tokens[self.i] if self.i < len(self.tokens) else None
    def take(self, expected=None):
        token = self.current()
        if token is None or (expected is not None and token != expected):
            raise LogicSyntaxError(f"Expected {expected or 'proposition'}, got {token!r}")
        self.i += 1
        return token
    def parse(self):
        node = self.iff()
        if self.current() is not None:
            raise LogicSyntaxError(f"Unexpected token: {self.current()!r}")
        return node
    def iff(self):
        node = self.implies()
        while self.current() == "IFF":
            self.take()
            node = ("iff", node, self.implies())
        return node
    def implies(self):
        left = self.or_expr()
        if self.current() == "IMPLIES":
            self.take()
            return ("implies", left, self.implies())
        return left
    def or_expr(self):
        node = self.and_expr()
        while self.current() == "OR":
            self.take()
            node = ("or", node, self.and_expr())
        return node
    def and_expr(self):
        node = self.unary()
        while self.current() == "AND":
            self.take()
            node = ("and", node, self.unary())
        return node
    def unary(self):
        token = self.current()
        if token == "NOT":
            self.take()
            return ("not", self.unary())
        if token == "(":
            self.take()
            node = self.iff()
            self.take(")")
            return node
        if token in (None, ")", "AND", "OR", "IMPLIES", "IFF"):
            raise LogicSyntaxError(f"Expected proposition or '(', got {token!r}")
        atom = self.take()
        if atom == "TRUE":
            return ("constant", True)
        if atom == "FALSE":
            return ("constant", False)
        return ("atom", atom)

def parse(sentence):
    return Parser(tokenize(sentence)).parse()

def symbols(node):
    if node[0] == "atom":
        return {node[1]}
    if node[0] == "constant":
        return set()
    if node[0] == "not":
        return symbols(node[1])
    return symbols(node[1]) | symbols(node[2])

def evaluate(node, model):
    op = node[0]
    if op == "constant":
        return node[1]
    if op == "atom":
        if node[1] not in model:
            raise KeyError(f"Missing truth value for {node[1]}")
        return bool(model[node[1]])
    if op == "not":
        return not evaluate(node[1], model)
    a, b = evaluate(node[1], model), evaluate(node[2], model)
    return {"and": lambda: a and b, "or": lambda: a or b,
            "implies": lambda: (not a) or b, "iff": lambda: a == b}[op]()

def all_models(names):
    ordered = sorted(set(names))
    for values in itertools.product((False, True), repeat=len(ordered)):
        yield dict(zip(ordered, values))

def _parsed(expressions):
    return [parse(item) for item in expressions]

def _names(nodes):
    out = set()
    for node in nodes:
        out |= symbols(node)
    return out

def model_check_entails(knowledge, query, *, max_symbols=16):
    kb, goal = _parsed(knowledge), parse(query)
    names = _names(kb + [goal])
    if len(names) > max_symbols:
        raise ModelLimitError(f"Model checking needs {len(names)} symbols; limit is {max_symbols}")
    checked, countermodel = 0, None
    for model in all_models(names):
        checked += 1
        if all(evaluate(s, model) for s in kb) and not evaluate(goal, model):
            countermodel = model
            break
    return {"entailed": countermodel is None, "method": "model_checking",
            "symbols": sorted(names), "models_checked": checked,
            "countermodel": countermodel}

def satisfiable(sentences, *, max_symbols=16):
    nodes = _parsed(sentences)
    names = _names(nodes)
    if len(names) > max_symbols:
        raise ModelLimitError(f"Satisfiability needs {len(names)} symbols; limit is {max_symbols}")
    checked, witness = 0, None
    for model in all_models(names):
        checked += 1
        if all(evaluate(s, model) for s in nodes):
            witness = model
            break
    return {"satisfiable": witness is not None, "model": witness,
            "symbols": sorted(names), "models_checked": checked}

def valid(sentence, *, max_symbols=16):
    result = satisfiable([f"NOT ({sentence})"], max_symbols=max_symbols)
    return {"valid": not result["satisfiable"], "symbols": result["symbols"],
            "models_checked": result["models_checked"]}

def entails_by_contradiction(knowledge, query, *, max_symbols=16):
    result = satisfiable(list(knowledge) + [f"NOT ({query})"], max_symbols=max_symbols)
    return {"entailed": not result["satisfiable"], "method": "proof_by_contradiction",
            "equivalent_to": "KB AND NOT(query) is unsatisfiable",
            "models_checked": result["models_checked"], "countermodel": result["model"]}

def logically_equivalent(left, right, *, max_symbols=16):
    a, b = parse(left), parse(right)
    names = _names([a, b])
    if len(names) > max_symbols:
        raise ModelLimitError(f"Equivalence needs {len(names)} symbols; limit is {max_symbols}")
    return all(evaluate(a, m) == evaluate(b, m) for m in all_models(names))

def _conjuncts(node):
    if node[0] == "and":
        return _conjuncts(node[1]) + _conjuncts(node[2])
    return [node]

def format_ast(node):
    op = node[0]
    if op == "atom":
        return node[1]
    if op == "constant":
        return "TRUE" if node[1] else "FALSE"
    if op == "not":
        return f"¬{format_ast(node[1])}"
    glyph = {"and": "∧", "or": "∨", "implies": "⇒", "iff": "⇔"}[op]
    return f"({format_ast(node[1])} {glyph} {format_ast(node[2])})"

def theorem_prove(knowledge, query):
    """Sound proof closure with And-Elimination and Modus Ponens."""
    goal = parse(query)
    known, proof = {}, []
    def add(node, rule, premises):
        if node in known:
            return False
        known[node] = True
        proof.append({"step": len(proof) + 1, "rule": rule,
                      "conclusion": node, "premises": premises})
        return True
    for sentence in _parsed(knowledge):
        add(sentence, "TELL", [])
        for part in _conjuncts(sentence):
            if part != sentence:
                add(part, "AND_ELIMINATION", [sentence])
    changed = True
    while changed and goal not in known:
        changed = False
        implications = [n for n in list(known) if n[0] == "implies"]
        for implication in implications:
            antecedent, consequent = implication[1], implication[2]
            if antecedent in known and consequent not in known:
                changed |= add(consequent, "MODUS_PONENS", [implication, antecedent])
    return {"proven": goal in known, "method": "theorem_proving", "sound": True,
            "complete_for_arbitrary_propositional_logic": False,
            "inference_rules": ["AND_ELIMINATION", "MODUS_PONENS"],
            "proof_steps": [{"step": p["step"], "rule": p["rule"],
                             "conclusion": format_ast(p["conclusion"]),
                             "premises": [format_ast(x) for x in p["premises"]]}
                            for p in proof]}
