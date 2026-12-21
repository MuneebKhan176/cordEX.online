import hmac
import logging
import time
from contextlib import asynccontextmanager
from typing import Literal, Optional

from fastapi import Depends, FastAPI, Header, HTTPException, Request
from pydantic import BaseModel, ConfigDict, Field

from . import tools
from .config import settings
from .db import GENERIC_ERROR, ToolError
from .reasoning import (
    InvalidFactError,
    KnowledgeBase,
    KnowledgeBaseError,
    KnowledgeBasedAgent,
    forward_chain,
    load_knowledge_base,
)
from .reasoning.logic import (
    LogicSyntaxError,
    ModelLimitError,
    entails_by_contradiction,
    model_check_entails,
    theorem_prove,
)

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s %(levelname)-7s %(name)s: %(message)s",
)
log = logging.getLogger("ai_analytics.app")

# ── Knowledge-based reasoning (forward chaining) ─────────────────────────
MAX_REASONING_FACTS = 20
MAX_REASONING_BODY_BYTES = 4096

_kb: Optional[KnowledgeBase] = None


def get_knowledge_base() -> KnowledgeBase:
    """Load the rule base once. A malformed rule base is a deployment error -> 503."""
    global _kb
    if _kb is None:
        try:
            _kb = load_knowledge_base()
        except KnowledgeBaseError as e:
            log.error("Rule base failed validation: %s", e)
            raise HTTPException(status_code=503, detail="Reasoning unavailable")
        log.info("Rule base loaded: %d facts, %d rules", len(_kb.facts), len(_kb.rules))
    return _kb


@asynccontextmanager
async def lifespan(_app: FastAPI):
    log.info("Starting analytics service (DB %s:%s/%s as %s)",
             settings.db_host, settings.db_port, settings.db_name, settings.db_user)
    if tools.db.check_connection():
        log.info("Startup check PASSED: database and all required tables reachable.")
    else:
        log.error("Startup check FAILED: fix the errors above. Tool calls will return errors until then.")
    try:
        get_knowledge_base()
    except HTTPException:
        log.error("Reasoning endpoint will return 503 until the rule base is fixed.")
    yield


app = FastAPI(docs_url=None, redoc_url=None, openapi_url=None, lifespan=lifespan)


def require_service_auth(x_internal_secret: str = Header(default="")):
    ok = hmac.compare_digest(
        x_internal_secret.encode("utf-8"), settings.internal_secret.encode("utf-8")
    )
    if not ok:
        log.warning("Rejected request: X-Internal-Secret does not match AI_INTERNAL_SERVICE_SECRET "
                    "(Node and Python .env values differ?)")
        raise HTTPException(status_code=401, detail="Unauthorized")


class Args(BaseModel):
    model_config = ConfigDict(extra="forbid")
    days: int = Field(30, ge=1, le=365)
    symbol: Optional[str] = Field(None, pattern=r"^[A-Za-z0-9]{2,20}$")
    limit: int = Field(20, ge=1, le=50)


class ToolRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")
    user_id: str = Field(..., pattern=r"^[A-Za-z0-9_-]{1,20}$")
    args: Args = Field(default_factory=Args)


@app.get("/health")
def health():
    return {"db": "ok" if tools.db.check_connection() else "error"}


@app.post("/v1/tool/{name}", dependencies=[Depends(require_service_auth)])
def run_tool(name: str, req: ToolRequest):
    fn = tools.TOOLS.get(name)
    if fn is None:
        log.warning("Unknown tool requested: %s", name)
        raise HTTPException(status_code=404, detail="Unknown tool")
    t0 = time.perf_counter()
    try:
        data = fn(req.user_id, req.args)
        log.info("tool=%s user=%s OK (%.0f ms)", name, req.user_id, (time.perf_counter() - t0) * 1000)
        return {"success": True, "data": data}
    except ToolError as e:
        log.error("tool=%s user=%s FAILED: %s", name, req.user_id, e)
        return {"success": False, "error": str(e)}
    except Exception:
        log.exception("tool=%s user=%s crashed with an unhandled error", name, req.user_id)
        return {"success": False, "error": GENERIC_ERROR}


# ═══════════════════════════════════════════════════════════════════════
# POST /v1/reasoning/infer — deterministic forward chaining
# Accepts ONLY whitelisted fact identifiers (+ origin). No SQL, no
# expressions, no table names, no rule code, no user id: the engine needs no
# private data. Read-only and side-effect free.
# ═══════════════════════════════════════════════════════════════════════
async def limit_body_size(request: Request):
    declared = request.headers.get("content-length")
    if declared and declared.isdigit() and int(declared) > MAX_REASONING_BODY_BYTES:
        raise HTTPException(status_code=413, detail="Payload too large")
    body = await request.body()
    if len(body) > MAX_REASONING_BODY_BYTES:
        raise HTTPException(status_code=413, detail="Payload too large")


class FactIn(BaseModel):
    model_config = ConfigDict(extra="forbid")
    id: str = Field(..., pattern=r"^[a-z][a-z0-9_]{0,63}$")
    origin: Literal["user_statement", "faq_source", "application_data"]


class InferRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")
    facts: list[FactIn] = Field(..., min_length=1, max_length=MAX_REASONING_FACTS)


@app.post(
    "/v1/reasoning/infer",
    dependencies=[Depends(require_service_auth), Depends(limit_body_size)],
)
def infer(req: InferRequest):
    kb = get_knowledge_base()
    try:
        result = forward_chain(kb, [f.model_dump() for f in req.facts])
    except InvalidFactError as e:
        log.warning("Reasoning request rejected: %s", e)
        raise HTTPException(status_code=422, detail=str(e))
    except Exception:
        log.exception("Reasoning crashed with an unhandled error")
        return {"success": False, "error": GENERIC_ERROR}
    log.info("reasoning facts=%d inferred=%d rules=%s (%.2f ms)",
             len(result["initial_facts"]), len(result["inferred_facts"]),
             ",".join(result["applied_rules"]) or "-", result["inference_time_ms"])
    return result

# ── Knowledge-Based Agent: TELL / ASK / TELL ─────────────────────────────
@app.post(
    "/v1/agent/step",
    dependencies=[Depends(require_service_auth), Depends(limit_body_size)],
)
def agent_step(req: InferRequest):
    """Add trading percepts, infer supported facts, ask for an advisory action, then record it."""
    try:
        result = KnowledgeBasedAgent(get_knowledge_base()).run(
            [fact.model_dump() for fact in req.facts]
        )
    except InvalidFactError as exc:
        log.warning("Knowledge-agent percept rejected: %s", exc)
        raise HTTPException(status_code=422, detail=str(exc))
    except Exception:
        log.exception("Knowledge-based agent failed")
        return {"success": False, "error": GENERIC_ERROR}
    cycle = result["agent_cycle"]
    log.info(
        "agent cycle: percepts=%d inferred=%d action=%s (%.2f ms)",
        len(result["initial_facts"]), len(result["inferred_facts"]),
        cycle["selected_action"], result["inference_time_ms"],
    )
    return result


MAX_LOGIC_SENTENCES = 20
MAX_LOGIC_SYMBOLS = 16


class LogicRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")
    knowledge: list[str] = Field(default_factory=list, max_length=MAX_LOGIC_SENTENCES)
    query: str = Field(..., min_length=1, max_length=256)


@app.post(
    "/v1/logic/entails",
    dependencies=[Depends(require_service_auth), Depends(limit_body_size)],
)
def logic_entails(req: LogicRequest):
    """Expose propositional model checking, contradiction and theorem-proof operations."""
    try:
        model_check = model_check_entails(
            req.knowledge, req.query, max_symbols=MAX_LOGIC_SYMBOLS
        )
        contradiction = entails_by_contradiction(
            req.knowledge, req.query, max_symbols=MAX_LOGIC_SYMBOLS
        )
        proof = theorem_prove(req.knowledge, req.query)
    except (LogicSyntaxError, ModelLimitError) as exc:
        raise HTTPException(status_code=422, detail=str(exc))
    return {
        "success": True,
        "query": req.query,
        "model_checking": model_check,
        "proof_by_contradiction": contradiction,
        "theorem_proof": proof,
        "deduction_theorem": "KB entails Q iff (KB IMPLIES Q) is valid",
        "entailment_by_unsatisfiability": "KB entails Q iff (KB AND NOT Q) is unsatisfiable",
    }
