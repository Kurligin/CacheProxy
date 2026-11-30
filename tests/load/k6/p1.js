// П-1 «Расчётная нагрузка» (SRS 3.6; NFR-1, BR-2, BR-5) и нагрузка для П-3.
// 500 запросов/с (открытая модель) к 100 ресурсам по 10 КБ, находящимся в кеше; задержка
// целевого сервера 50 мс. Критерий: весь поток обработан, ошибок и 503 нет, p95 ≤ 10 мс.
// Прокси задаётся переменной HTTP_PROXY, целевой сервер — ORIGIN.
import http from 'k6/http';
import { check } from 'k6';

const ORIGIN = __ENV.ORIGIN || 'http://10.0.1.2:8000';
const RATE = Number(__ENV.RATE || 500);
const DELAY = __ENV.DELAY || '50';
const RESOURCES = 100;

function url(i) {
  return `${ORIGIN}/cached/${i}?delay=${DELAY}`;
}

export const options = {
  scenarios: {
    warmup: {
      executor: 'constant-arrival-rate', rate: RATE, timeUnit: '1s', duration: '10s',
      preAllocatedVUs: 100, maxVUs: 300, tags: { phase: 'warmup' },
    },
    measure: {
      executor: 'constant-arrival-rate', rate: RATE, timeUnit: '1s',
      duration: __ENV.DURATION || '60s', startTime: '10s',
      preAllocatedVUs: 100, maxVUs: 300, tags: { phase: 'measure' },
    },
  },
  thresholds: {
    'http_req_duration{phase:measure}': ['p(95)<10'],
    'http_req_failed{phase:measure}': ['rate==0'],
    'checks{phase:measure}': ['rate==1'],
    dropped_iterations: ['count==0'],
  },
  summaryTrendStats: ['avg', 'p(50)', 'p(95)', 'p(99)', 'max'],
};

// Ресурсы попадают в кеш до начала замера.
export function setup() {
  for (let i = 0; i < RESOURCES; i++) {
    http.get(url(i));
  }
}

export default function () {
  const r = http.get(url(Math.floor(Math.random() * RESOURCES)));
  check(r, {
    'status 200': (x) => x.status === 200,
    'served from cache': (x) => x.headers['X-Cache'] === 'HIT',
  });
}
