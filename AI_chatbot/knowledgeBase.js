const fs = require('fs');
const path = require('path');

const FAQ_PATH = path.join(__dirname, 'faq.json');

// Retrieval is a Baseline-A keyword scorer. A query whose best score is below
// MIN_SCORE is treated as "no relevant entry" (abstention) instead of handing
// weak matches to Gemini as if they were relevant.
const MIN_SCORE = Number(process.env.KB_MIN_SCORE) > 0 ? Number(process.env.KB_MIN_SCORE) : 2;
const KEYWORD_SCORE = 2;
const QUESTION_SCORE = 3;

let faqData = [];
try {
  faqData = JSON.parse(fs.readFileSync(FAQ_PATH, 'utf-8'));
} catch (err) {
  console.error('[AI_chatbot] Failed to load faq.json:', err.message);
}

// Lowercase word tokens with a light plural strip ("orders" -> "order").
// Applied identically to queries, keywords and questions, so they stay comparable.
function tokens(text) {
  return (String(text || '').toLowerCase().match(/[a-z0-9]+/g) || []).map((w) =>
    w.length > 3 && w.endsWith('s') ? w.slice(0, -1) : w
  );
}

// Padded so a keyword only matches on whole-word boundaries:
// "ai" matches "ask the ai" but not "explain".
function padded(text) {
  const t = tokens(text);
  return t.length ? ` ${t.join(' ')} ` : '';
}

// Precompute normalized keywords/questions once.
const index = faqData.map((entry) => ({
  entry,
  keywords: (entry.keywords || []).map(padded).filter(Boolean),
  question: padded(entry.question),
}));

/**
 * Score every FAQ entry for a query. Returns all entries with score > 0,
 * best first. Ties are broken by id so rankings are deterministic.
 */
function scoreAll(query) {
  const q = padded(query);
  if (!q) return [];
  return index
    .map(({ entry, keywords, question }) => {
      let score = 0;
      keywords.forEach((kw) => {
        if (q.includes(kw)) score += KEYWORD_SCORE;
      });
      if (question && q.includes(question)) score += QUESTION_SCORE;
      return { entry, score };
    })
    .filter((s) => s.score > 0)
    .sort((a, b) => b.score - a.score || String(a.entry.id).localeCompare(String(b.entry.id)));
}

/**
 * Retrieval with source metadata and abstention.
 * @returns {{results: Array<{id, category, question, answer, score}>,
 *            abstained: boolean, top_score: number, threshold: number}}
 */
function searchKnowledgeBaseDetailed(query, { limit = 4, minScore = MIN_SCORE } = {}) {
  const scored = scoreAll(query);
  const topScore = scored.length ? scored[0].score : 0;
  const kept = scored.filter((s) => s.score >= minScore).slice(0, limit);
  return {
    results: kept.map((s) => ({
      id: s.entry.id,
      category: s.entry.category,
      question: s.entry.question,
      answer: s.entry.answer,
      score: s.score,
    })),
    abstained: kept.length === 0,
    top_score: topScore,
    threshold: minScore,
  };
}

/** Backward-compatible wrapper: just the ranked results (empty on abstention). */
function searchKnowledgeBase(query, limit = 4) {
  return searchKnowledgeBaseDetailed(query, { limit }).results;
}

module.exports = { searchKnowledgeBase, searchKnowledgeBaseDetailed, MIN_SCORE };