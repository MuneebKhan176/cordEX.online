"""Deterministic knowledge-based reasoning (forward chaining) for the CORDEX AI service.

Importing this package never touches the database or environment config,
so it can be unit-tested on its own.
"""
from .engine import DEFAULT_MAX_ITERATIONS, forward_chain
from .fact_schema import (
    InvalidFactError,
    KnowledgeBase,
    KnowledgeBaseError,
    Rule,
    load_knowledge_base,
)

__all__ = [
    "DEFAULT_MAX_ITERATIONS",
    "InvalidFactError",
    "KnowledgeBase",
    "KnowledgeBaseError",
    "Rule",
    "forward_chain",
    "load_knowledge_base",
]