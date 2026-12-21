# CORDEX Trading Knowledge-Based Agent

The Python analytics service contains a deterministic trading Knowledge-Based Agent. Gemini remains the language interface; it maps a user's explicit statements to validated percept identifiers and explains the agent's results. Python owns the declarative facts, rule validation, inference, and advisory action selection.

## Knowledge-based agent cycle

POST /v1/agent/step performs the lecture's three operations:

1. **TELL** — add percept sentences, with source/origin, to the working knowledge state.
2. **ASK** — query which advisory action follows from known and inferred facts.
3. **TELL** — record the selected action sentence in request-scoped working memory.

The action is advisory only. The agent never submits orders, changes positions, transfers funds, closes a position, or mutates an account.

## Knowledge representation and inference

- knowledge_base/facts.json defines observable facts (axioms/percepts) and derived facts.
- knowledge_base/rules.json contains implications of the form (P1 AND P2 AND ... ) IMPLIES Q.
- A fact is observable only from its listed origin. Private open-position facts come only from authenticated application data.
- The existing forward-chaining engine applies generalized **Modus Ponens**: when every premise is known, it adds the conclusion. The engine is deterministic, sound and complete for this definite-Horn rule base.
- The response includes rule IDs, premises, derived conclusions, explanations and provenance so the model can explain the deduction.
- Absence is not negation. An open position by itself does not prove a stop loss is missing; that percept is added only when authenticated data explicitly reports null.

## Propositional logic

reasoning/logic.py implements the five connectives from AI 211 Lecture 27 and the same operator precedence:

| Connective | Accepted notation | Precedence |
|---|---|---:|
| Negation | NOT, !, ~, ¬ | 1 |
| Conjunction | AND, &, &&, ∧ | 2 |
| Disjunction | OR, \|, \|\|, ∨ | 3 |
| Implication | IMPLIES, ->, =>, ⇒ | 4 |
| Biconditional | IFF, <->, <=>, ⇔ | 5 |

Model checking enumerates truth assignments and checks whether the query is true in every model satisfying the KB. A 16-symbol cap prevents uncontrolled exponential work. Entailment by contradiction checks whether KB AND NOT(query) is unsatisfiable. The theorem-proof routine demonstrates sound And-Elimination and Modus Ponens; it does not claim completeness for arbitrary propositional logic. Standard equivalences are covered by tests using same-model semantics.

## Trading-domain knowledge

Rules cover transfer rejection causes, unfilled limit orders and liquidity, current Futures exit-level configuration, long/short price direction, leverage sensitivity, and cross/isolated margin concepts. The general rules are conditional and do not predict future prices, exact PnL, or liquidation.

## Service integration and compatibility

- POST /v1/agent/step — TELL / ASK / TELL trading-agent cycle.
- POST /v1/reasoning/infer — retained as a backward-compatible inference endpoint.
- POST /v1/logic/entails — model checking, proof by contradiction and bounded theorem proof.
- POST /v1/tool/{name} — existing read-only analytics; SQL remains developer-authored and parameterized.

The Node server sends the shared internal secret and passes user identity only through its verified authentication context. Python never receives SQL or an LLM-selected user ID. Existing FAQ keyword retrieval remains available for documented platform answers; it is reference retrieval, not the rule-inference engine.

## Tests

Run from the repository root:

\`python -m unittest ai_analytics.tests.test_forward_chaining -v\`

\`python -m unittest ai_analytics.tests.test_logic -v\`

\`python -m unittest ai_analytics.tests.test_agent -v\`

\`python -m unittest ai_analytics.tests.test_reasoning_api -v\`
