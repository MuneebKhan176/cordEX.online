// Retrieval evaluation for the keyword baseline (Baseline A).
//   node AI_chatbot/eval/retrievalEval.js            (from the repo root)
//   KB_MIN_SCORE=3 node AI_chatbot/eval/retrievalEval.js
//
// Positive queries (non-empty "relevant") give Precision@3, Recall@3, MRR.
// Negative queries (empty "relevant") measure correct abstention.
// An abstained positive query counts as a miss (P=R=0, RR=0).
const fs = require('fs');
const path = require('path');
const { searchKnowledgeBaseDetailed, MIN_SCORE } = require('../knowledgeBase');

const K = 3;
const set = JSON.parse(fs.readFileSync(path.join(__dirname, 'retrieval_testset.json'), 'utf-8'));

let pSum = 0, rSum = 0, rrSum = 0, pos = 0;
let negCorrect = 0, neg = 0, falseAbstain = 0;
const latencies = [];
const misses = [];

for (const { query, relevant } of set) {
  const t0 = process.hrtime.bigint();
  const { results, abstained } = searchKnowledgeBaseDetailed(query, { limit: 10 });
  latencies.push(Number(process.hrtime.bigint() - t0) / 1e6);

  if (relevant.length === 0) {
    neg++;
    if (abstained) negCorrect++;
    else misses.push({ query, expected: 'ABSTAIN', got: results.slice(0, K).map((r) => r.id) });
    continue;
  }

  pos++;
  if (abstained) falseAbstain++;
  const ids = results.map((r) => r.id);
  const topK = ids.slice(0, K);
  const hits = topK.filter((id) => relevant.includes(id)).length;
  pSum += hits / K;
  rSum += hits / relevant.length;
  const firstRel = ids.findIndex((id) => relevant.includes(id));
  rrSum += firstRel === -1 ? 0 : 1 / (firstRel + 1);
  if (hits === 0) misses.push({ query, expected: relevant, got: topK });
}

latencies.sort((a, b) => a - b);
const pct = (p) => latencies[Math.min(latencies.length - 1, Math.floor(p * latencies.length))];
const f = (n) => n.toFixed(3);

console.log(`Retriever: keyword baseline (A)   min_score=${MIN_SCORE}`);
console.log(`Queries: ${pos} positive, ${neg} negative`);
console.log(`Precision@${K}: ${f(pSum / pos)}`);
console.log(`Recall@${K}:    ${f(rSum / pos)}`);
console.log(`MRR:           ${f(rrSum / pos)}`);
console.log(`Positive queries wrongly abstained: ${falseAbstain}/${pos}`);
console.log(`Negative queries correctly abstained: ${negCorrect}/${neg}`);
console.log(`Latency ms: mean ${f(latencies.reduce((a, b) => a + b, 0) / latencies.length)}  p95 ${f(pct(0.95))}`);
if (misses.length) {
  console.log('\nFailures:');
  misses.forEach((m) => console.log(`  "${m.query}" expected ${JSON.stringify(m.expected)} got ${JSON.stringify(m.got)}`));
}