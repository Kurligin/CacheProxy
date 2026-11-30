// П-5 «Доля попаданий» (SRS 3.6; BR-1). Пустой кеш; 1000 кешируемых ресурсов по 10 КБ,
// 10 000 запросов от 100 виртуальных пользователей, каждый ресурс 10 раз в случайном порядке.
// Критерий: доля попаданий ≥ 85 % (теоретический максимум 90 %). Объём, полученный от
// целевого сервера (≤ 15 % отданного), считает run.sh по счётчику целевого сервера.
import http from 'k6/http';
import exec from 'k6/execution';
import { Rate } from 'k6/metrics';

const ORIGIN = __ENV.ORIGIN || 'http://10.0.1.2:8000';
const RESOURCES = 1000;
const REPEATS = 10;
const hits = new Rate('cache_hits');

// Один и тот же перемешанный порядок во всех VU (детерминированный генератор).
const order = (() => {
  const a = [];
  for (let r = 0; r < REPEATS; r++) {
    for (let i = 0; i < RESOURCES; i++) {
      a.push(i);
    }
  }
  let seed = 12345;
  for (let i = a.length - 1; i > 0; i--) {
    seed = (seed * 1103515245 + 12345) % 2147483648;
    const j = seed % (i + 1);
    [a[i], a[j]] = [a[j], a[i]];
  }
  return a;
})();

export const options = {
  scenarios: {
    p5: {
      executor: 'shared-iterations', vus: 100, iterations: RESOURCES * REPEATS, maxDuration: '5m',
    },
  },
  thresholds: {
    cache_hits: ['rate>=0.85'],
    http_req_failed: ['rate==0'],
  },
  summaryTrendStats: ['avg', 'p(50)', 'p(95)', 'max'],
};

export default function () {
  const id = order[exec.scenario.iterationInTest];
  const r = http.get(`${ORIGIN}/cached/p5-${id}`);
  hits.add(r.headers['X-Cache'] === 'HIT');
}
