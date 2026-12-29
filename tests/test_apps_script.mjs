import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const ROOT = path.resolve(__dirname, '..');

const NOTIFICATIONS_FEED_PATH = path.join(ROOT, 'apps_script', 'notifications_feed.gs');

const notificationsSource = fs.readFileSync(NOTIFICATIONS_FEED_PATH, 'utf8');

const GuestStatus = Object.freeze({
  YES: 'YES',
  NO: 'NO',
  MAYBE: 'MAYBE',
  INVITED: 'INVITED',
  OWNER: 'OWNER'
});

function makeEvent({
  id = 'ev-1',
  title = 'Standup',
  startMs,
  allDay = false,
  status = GuestStatus.YES
}) {
  return {
    getId: () => id,
    getTitle: () => title,
    getStartTime: () => new Date(startMs),
    isAllDayEvent: () => allDay,
    getMyStatus: () => status
  };
}

function makeMessage({
  id = 'msg-1',
  from = 'Alice <alice@example.com>',
  subject = 'Hello',
  dateMs = 1700000000000,
  unread = true,
  draft = false
}) {
  return {
    getId: () => id,
    getFrom: () => from,
    getSubject: () => subject,
    getDate: () => new Date(dateMs),
    isUnread: () => unread,
    isDraft: () => draft
  };
}

function loadFeed(source, opts = {}) {
  const {
    initialProps = { API_TOKEN: 'secret-token-1234' },
    nowMs = 1700000000000,
    calendarName = 'Primary',
    events = [],
    calendarThrow = null,
    inboxUnreadCount = 0,
    threads = [],
    gmailThrow = null,
    selfEmail = 'me@example.com',
    includeGmail = true,
    marketStatus = 200,
    marketBody = JSON.stringify({
      chart: {
        result: [
          {
            meta: {
              symbol: '^BSESN',
              regularMarketPrice: 83919.71,
              chartPreviousClose: 82031.8,
              regularMarketChangePercent: 2.301,
              regularMarketTime: 1795168949
            }
          }
        ]
      }
    }),
    marketResponses = null,
    marketThrow = null
  } = opts;

  const propsMap = new Map(Object.entries(initialProps));
  const cacheMap = new Map();
  const logs = [];
  const calendarCalls = [];
  const gmailSearchCalls = [];
  const urlFetchCalls = [];
  let calendarNameReads = 0;
  let gmailUnreadReads = 0;

  const sandbox = {
    Math,
    String,
    Number,
    Boolean,
    Array,
    Object,
    JSON,
    parseInt,
    isNaN,
    isFinite,
    Date: class MockDate extends Date {
      constructor(...args) {
        if (args.length === 0) {
          super(nowMs);
        } else {
          super(...args);
        }
      }
      static now() {
        return nowMs;
      }
    },
    PropertiesService: {
      getScriptProperties() {
        return {
          getProperty(key) {
            return propsMap.has(key) ? propsMap.get(key) : null;
          },
          setProperty(key, value) {
            propsMap.set(key, String(value));
          }
        };
      }
    },
    CacheService: {
      getScriptCache() {
        return {
          get(key) {
            return cacheMap.has(key) ? cacheMap.get(key) : null;
          },
          put(key, val, _ttlSec) {
            cacheMap.set(key, String(val));
          }
        };
      }
    },
    UrlFetchApp: {
      fetch(url, fetchOpts) {
        urlFetchCalls.push({ url, fetchOpts });
        if (fetchOpts && fetchOpts.headers) {
          for (const hk of Object.keys(fetchOpts.headers)) {
            if (hk.toLowerCase() === 'user-agent') {
              throw new Error('Attribute provided with invalid value: Header:User-Agent');
            }
          }
        }
        if (marketThrow) {
          throw new Error(marketThrow);
        }
        if (Array.isArray(marketResponses) && marketResponses.length > 0) {
          const idx = Math.min(urlFetchCalls.length - 1, marketResponses.length - 1);
          const item = marketResponses[idx];
          if (item.throwErr) {
            throw new Error(item.throwErr);
          }
          return {
            getResponseCode: () => (item.status !== undefined ? item.status : 200),
            getContentText: () => (item.body !== undefined ? item.body : '')
          };
        }
        return {
          getResponseCode: () => marketStatus,
          getContentText: () => marketBody
        };
      }
    },
    Session: {
      getEffectiveUser() {
        return {
          getEmail: () => selfEmail
        };
      },
      getActiveUser() {
        // Matches anonymous Web App (Execute as: Me, Access: Anyone) where activeUser is blank
        return {
          getEmail: () => ''
        };
      }
    },
    ContentService: {
      MimeType: { JSON: 'application/json' },
      createTextOutput(text) {
        return {
          _text: text,
          _mimeType: null,
          setMimeType(mimeType) {
            this._mimeType = mimeType;
            return this;
          },
          getContent() {
            return this._text;
          },
          getMimeType() {
            return this._mimeType;
          }
        };
      }
    },
    Utilities: {
      getUuid() {
        return crypto.randomUUID();
      }
    },
    Logger: {
      log(msg) {
        logs.push(String(msg));
      }
    },
    CalendarApp: {
      GuestStatus,
      getDefaultCalendar() {
        return {
          getName() {
            calendarNameReads += 1;
            return calendarName;
          },
          getEvents(start, end) {
            calendarCalls.push({ start, end });
            if (calendarThrow) {
              throw new Error(calendarThrow);
            }
            return events;
          }
        };
      }
    }
  };

  if (includeGmail) {
    sandbox.GmailApp = {
      getInboxUnreadCount() {
        gmailUnreadReads += 1;
        if (gmailThrow) {
          throw new Error(gmailThrow);
        }
        return inboxUnreadCount;
      },
      search(query, start, max) {
        gmailSearchCalls.push({ query, start, max });
        if (gmailThrow) {
          throw new Error(gmailThrow);
        }
        return threads;
      }
    };
  }

  const context = vm.createContext(sandbox);
  vm.runInContext(source, context);

  return {
    ctx: context,
    propsMap,
    cacheMap,
    logs,
    calendarCalls,
    gmailSearchCalls,
    urlFetchCalls,
    getCalendarNameReads: () => calendarNameReads,
    getGmailUnreadReads: () => gmailUnreadReads,
    invokeDoGet(e) {
      const output = context.doGet(e);
      assert.equal(output.getMimeType(), 'application/json');
      return JSON.parse(output.getContent());
    }
  };
}

const results = [];
function test(name, fn) {
  try {
    fn();
    results.push({ name, passed: true });
  } catch (err) {
    results.push({ name, passed: false, err });
  }
}

const FEEDS = [
  { label: 'notifications_feed.gs', source: notificationsSource, hasGmail: true }
];

// 1. Static security & fixed-query checks
test('notifications_feed.gs uses exact fixed Gmail search query and fixed SENSEX URL', () => {
  assert.equal(
    notificationsSource.includes("GmailApp.search('in:inbox is:unread newer_than:1h', 0, 5)"),
    true
  );
  assert.equal(
    notificationsSource.includes("https://query1.finance.yahoo.com/v8/finance/chart/%5EBSESN?interval=1d&range=1d"),
    true
  );
  assert.equal(notificationsSource.includes('User-Agent'), false);
  assert.equal(notificationsSource.includes('params.q'), false);
  assert.equal(notificationsSource.includes('params.query'), false);
  assert.equal(notificationsSource.includes('params.symbol'), false);
  assert.equal(notificationsSource.includes('params.url'), false);
});

// 2. setupToken() tests
test('setupToken() creates API_TOKEN when missing and never logs token', () => {
  for (const feed of FEEDS) {
    const env = loadFeed(feed.source, {
      initialProps: {},
      calendarName: 'Work Calendar',
      inboxUnreadCount: 4,
      includeGmail: feed.hasGmail
    });

    env.ctx.setupToken();

    const token = env.propsMap.get('API_TOKEN');
    assert.equal(typeof token, 'string');
    assert.match(token, /^[0-9a-f]{64}$/i);
    assert.equal(env.getCalendarNameReads(), 1);
    if (feed.hasGmail) {
      assert.equal(env.getGmailUnreadReads(), 1);
    }
    for (const line of env.logs) {
      assert.equal(line.includes(token), false, 'setupToken must never log API_TOKEN');
    }
  }
});

test('setupToken() preserves existing API_TOKEN without overwriting or logging it', () => {
  for (const feed of FEEDS) {
    const existing = 'existing-secret-token-xyz';
    const env = loadFeed(feed.source, {
      initialProps: { API_TOKEN: existing },
      includeGmail: feed.hasGmail
    });

    env.ctx.setupToken();

    assert.equal(env.propsMap.get('API_TOKEN'), existing);
    for (const line of env.logs) {
      assert.equal(line.includes(existing), false);
    }
  }
});

// 3. Auth failure tests (both feeds)
for (const feed of FEEDS) {
  test(`${feed.label}: auth failures (wrong, same-len wrong, missing, empty, non-string, undefined e, empty ScriptProperties)`, () => {
    const token = 'valid-token-abc123';
    const env = loadFeed(feed.source, {
      initialProps: { API_TOKEN: token },
      includeGmail: feed.hasGmail
    });

    const badRequests = [
      { parameter: { token: 'wrong' } },
      { parameter: { token: 'X'.repeat(token.length) } },
      { parameter: {} },
      { parameter: { token: '' } },
      { parameter: { token: 123456 } },
      {},
      undefined,
      null
    ];

    for (const req of badRequests) {
      const res = env.invokeDoGet(req);
      assert.deepEqual(res, { ok: false, error: 'unauthorized' });
    }
    assert.equal(env.calendarCalls.length, 0, 'CalendarApp must not be queried on auth fail');
    assert.equal(env.gmailSearchCalls.length, 0, 'GmailApp must not be queried on auth fail');
    assert.equal(env.urlFetchCalls.length, 0, 'UrlFetchApp must not be called on auth fail');

    // Empty ScriptProperties must reject even empty token
    const emptyPropsEnv = loadFeed(feed.source, {
      initialProps: {},
      includeGmail: feed.hasGmail
    });
    assert.deepEqual(emptyPropsEnv.invokeDoGet({ parameter: { token: '' } }), {
      ok: false,
      error: 'unauthorized'
    });
    assert.deepEqual(emptyPropsEnv.invokeDoGet({ parameter: { token: 'anything' } }), {
      ok: false,
      error: 'unauthorized'
    });
  });

  test(`${feed.label}: safeEqual handles lengths, types, and empty strings`, () => {
    const env = loadFeed(feed.source, { includeGmail: feed.hasGmail });
    assert.equal(env.ctx.safeEqual('abc', 'abc'), true);
    assert.equal(env.ctx.safeEqual('abc', 'abd'), false);
    assert.equal(env.ctx.safeEqual('abc', 'abcd'), false);
    assert.equal(env.ctx.safeEqual('', ''), false);
    assert.equal(env.ctx.safeEqual(null, 'abc'), false);
    assert.equal(env.ctx.safeEqual(123, 123), false);
  });

  // 4. Calendar lead clamping & filtering tests
  test(`${feed.label}: lead clamping (0 -> 1, -5 -> 1, 100 -> 60, NaN -> 5, omitted -> 5)`, () => {
    const env = loadFeed(feed.source, { includeGmail: feed.hasGmail });
    assert.equal(env.invokeDoGet({ parameter: { token: 'secret-token-1234' } }).lead_mins, 5);
    assert.equal(env.invokeDoGet({ parameter: { token: 'secret-token-1234', lead: '0' } }).lead_mins, 1);
    assert.equal(env.invokeDoGet({ parameter: { token: 'secret-token-1234', lead: '-5' } }).lead_mins, 1);
    assert.equal(env.invokeDoGet({ parameter: { token: 'secret-token-1234', lead: '100' } }).lead_mins, 60);
    assert.equal(env.invokeDoGet({ parameter: { token: 'secret-token-1234', lead: 'NaN' } }).lead_mins, 5);
    assert.equal(env.invokeDoGet({ parameter: { token: 'secret-token-1234', lead: 'abc' } }).lead_mins, 5);
  });

  test(`${feed.label}: excludes all-day, declined, and started/past events; picks earliest valid`, () => {
    const nowMs = 1700000000000;
    const events = [
      makeEvent({ id: 'all-day', title: 'Holiday', startMs: nowMs + 60000, allDay: true }),
      makeEvent({ id: 'declined', title: 'Declined Sync', startMs: nowMs + 60000, status: GuestStatus.NO }),
      makeEvent({ id: 'past', title: 'Already Started', startMs: nowMs - 1000 }),
      makeEvent({ id: 'exact-now', title: 'Exact Now', startMs: nowMs }),
      makeEvent({ id: 'later', title: 'Later Meeting', startMs: nowMs + 10 * 60000 }),
      makeEvent({ id: 'soon', title: 'Design Review', startMs: nowMs + 3 * 60000, status: GuestStatus.MAYBE })
    ];

    const env = loadFeed(feed.source, {
      nowMs,
      events,
      includeGmail: feed.hasGmail
    });

    const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
    assert.equal(res.ok, true);
    assert.equal(res.ts, Math.floor(nowMs / 1000));
    const expectedStartTs = Math.floor((nowMs + 3 * 60000) / 1000);
    assert.deepEqual(res.meeting, {
      alert: true,
      id: `soon_${expectedStartTs}`,
      title: 'Design Review',
      mins_left: 3,
      start_ts: expectedStartTs
    });
    assert.deepEqual(res.next, {
      title: 'Design Review',
      mins_left: 3,
      start_ts: expectedStartTs
    });
  });

  test(`${feed.label}: recurring event generates distinct id_startTs per occurrence`, () => {
    const nowMs = 1700000000000;
    const recurringId = 'rec-standup@google.com';

    const env1 = loadFeed(feed.source, {
      nowMs,
      events: [makeEvent({ id: recurringId, title: 'Daily Standup', startMs: nowMs + 2 * 60000 })],
      includeGmail: feed.hasGmail
    });
    const r1 = env1.invokeDoGet({ parameter: { token: 'secret-token-1234' } });

    const laterNow = nowMs + 24 * 3600 * 1000;
    const env2 = loadFeed(feed.source, {
      nowMs: laterNow,
      events: [makeEvent({ id: recurringId, title: 'Daily Standup', startMs: laterNow + 2 * 60000 })],
      includeGmail: feed.hasGmail
    });
    const r2 = env2.invokeDoGet({ parameter: { token: 'secret-token-1234' } });

    assert.equal(r1.meeting.alert, true);
    assert.equal(r2.meeting.alert, true);
    assert.notEqual(r1.meeting.id, r2.meeting.id);
    assert.equal(r1.meeting.id, `${recurringId}_${r1.meeting.start_ts}`);
    assert.equal(r2.meeting.id, `${recurringId}_${r2.meeting.start_ts}`);
  });

  test(`${feed.label}: whitespace-only title becomes 'Untitled' and long title truncates to 60 chars`, () => {
    const nowMs = 1700000000000;

    const envBlank = loadFeed(feed.source, {
      nowMs,
      events: [makeEvent({ id: 'blank', title: '   \t\n  ', startMs: nowMs + 120000 })],
      includeGmail: feed.hasGmail
    });
    const rBlank = envBlank.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
    assert.equal(rBlank.meeting.title, 'Untitled');
    assert.equal(rBlank.next.title, 'Untitled');

    const longTitle = 'Quarterly Architecture Sync   with   Platform Engineering Team Extended Discussion';
    const envLong = loadFeed(feed.source, {
      nowMs,
      events: [makeEvent({ id: 'long', title: longTitle, startMs: nowMs + 120000 })],
      includeGmail: feed.hasGmail
    });
    const rLong = envLong.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
    assert.equal(rLong.meeting.title.length, 60);
    assert.equal(rLong.meeting.title.endsWith('...'), true);
  });

  test(`${feed.label}: next is populated and meeting.alert is false when outside lead window`, () => {
    const nowMs = 1700000000000;
    const startMs = nowMs + 20 * 60000;
    const env = loadFeed(feed.source, {
      nowMs,
      events: [makeEvent({ id: 'future', title: '1:1', startMs })],
      includeGmail: feed.hasGmail
    });
    const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234', lead: '5' } });
    assert.deepEqual(res.meeting, { alert: false });
    assert.deepEqual(res.next, {
      title: '1:1',
      mins_left: 20,
      start_ts: Math.floor(startMs / 1000)
    });
  });

  test(`${feed.label}: empty calendar returns alert: false and next: null`, () => {
    const env = loadFeed(feed.source, {
      events: [],
      includeGmail: feed.hasGmail
    });
    const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
    assert.deepEqual(res.meeting, { alert: false });
    assert.equal(res.next, null);
  });
}

// 5. Gmail section tests (notifications_feed.gs)
test('notifications_feed.gs selects newest unread non-draft message across multiple threads', () => {
  const nowMs = 1700000000000;
  const threads = [
    {
      getMessages: () => [
        makeMessage({ id: 'm1', dateMs: nowMs - 300000, unread: true, draft: false, subject: 'Older 1' }),
        makeMessage({ id: 'm2', dateMs: nowMs - 10000, unread: false, draft: false, subject: 'Already Read Newer' })
      ]
    },
    {
      getMessages: () => [
        makeMessage({ id: 'm3', dateMs: nowMs - 120000, unread: true, draft: false, from: 'Alex <alex@lab.org>', subject: 'PCB Layout Ready' }),
        makeMessage({ id: 'm4', dateMs: nowMs - 5000, unread: true, draft: true, subject: 'Unsent Draft' })
      ]
    },
    {
      getMessages: () => [
        makeMessage({ id: 'm5', dateMs: nowMs - 240000, unread: true, draft: false, subject: 'Older 2' })
      ]
    }
  ];

  const env = loadFeed(notificationsSource, {
    nowMs,
    inboxUnreadCount: 7,
    threads
  });

  // Pass adversarial query parameters to confirm fixed search query is enforced
  const res = env.invokeDoGet({
    parameter: {
      token: 'secret-token-1234',
      q: 'from:attacker',
      query: 'is:sent'
    }
  });

  assert.equal(env.gmailSearchCalls.length, 1);
  assert.deepEqual(env.gmailSearchCalls[0], {
    query: 'in:inbox is:unread newer_than:1h',
    start: 0,
    max: 5
  });

  assert.deepEqual(res.gmail, {
    unread_count: 7,
    latest_id: 'm3',
    from: 'Alex <alex@lab.org>',
    subject: 'PCB Layout Ready',
    ts: Math.floor((nowMs - 120000) / 1000)
  });
});

test('notifications_feed.gs sanitizes control chars, collapses whitespace, and truncates from (48) & subject (60)', () => {
  const nowMs = 1700000000000;
  const dirtyFrom = '  Alex\x00\x07\x1B\x7F   Patel\r\n\t<alex.patel.very.long.email@example.org>  ';
  const dirtySubject = 'Re:\x00\x1B[31m   Important\t\nFirmware   Update   Notice For ESP32 Smart Bulb Controller Board  ';

  const threads = [
    {
      getMessages: () => [
        makeMessage({
          id: 'dirty-1',
          from: dirtyFrom,
          subject: dirtySubject,
          dateMs: nowMs - 30000,
          unread: true,
          draft: false
        })
      ]
    }
  ];

  const env = loadFeed(notificationsSource, {
    nowMs,
    inboxUnreadCount: 1,
    threads
  });

  const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(res.gmail.from.length, 48);
  assert.equal(res.gmail.from.endsWith('...'), true);
  assert.equal(/[\x00-\x1F\x7F]/.test(res.gmail.from), false);
  assert.equal(res.gmail.from.startsWith('Alex Patel <alex.patel.'), true);

  assert.equal(res.gmail.subject.length, 60);
  assert.equal(res.gmail.subject.endsWith('...'), true);
  assert.equal(/[\x00-\x1F\x7F]/.test(res.gmail.subject), false);
  assert.equal(res.gmail.subject.startsWith('Re:[31m Important Firmware Update Notice For ESP32 Smart'), true);
});

test('notifications_feed.gs maps blank or control-only subject to "(No Subject)"', () => {
  const nowMs = 1700000000000;
  const env = loadFeed(notificationsSource, {
    nowMs,
    inboxUnreadCount: 2,
    threads: [
      {
        getMessages: () => [
          makeMessage({
            id: 'blank-subj',
            from: 'bot@example.com',
            subject: '  \x00\x07\r\n\t  ',
            dateMs: nowMs - 1000,
            unread: true,
            draft: false
          })
        ]
      }
    ]
  });

  const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(res.gmail.subject, '(No Subject)');
  assert.equal(res.gmail.from, 'bot@example.com');
});

test('notifications_feed.gs returns latest_id: null when inbox search has no unread non-draft messages', () => {
  const envEmpty = loadFeed(notificationsSource, {
    inboxUnreadCount: 0,
    threads: []
  });
  assert.deepEqual(envEmpty.invokeDoGet({ parameter: { token: 'secret-token-1234' } }).gmail, {
    unread_count: 0,
    latest_id: null
  });

  const envReadOnly = loadFeed(notificationsSource, {
    inboxUnreadCount: 3,
    threads: [
      {
        getMessages: () => [
          makeMessage({ id: 'r1', unread: false, draft: false }),
          makeMessage({ id: 'd1', unread: true, draft: true })
        ]
      }
    ]
  });
  assert.deepEqual(envReadOnly.invokeDoGet({ parameter: { token: 'secret-token-1234' } }).gmail, {
    unread_count: 3,
    latest_id: null
  });
});

// 6. SENSEX (^BSESN) market section tests
test('notifications_feed.gs returns positive SENSEX change and hits CacheService on second call', () => {
  const env = loadFeed(notificationsSource, {
    marketBody: JSON.stringify({
      chart: {
        result: [
          {
            meta: {
              symbol: '^BSESN',
              regularMarketPrice: 83919.714,
              chartPreviousClose: 82031.8,
              regularMarketChangePercent: 2.301,
              regularMarketTime: 1795168949
            }
          }
        ]
      }
    })
  });

  const first = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.deepEqual(first.market, {
    ok: true,
    symbol: '^BSESN',
    price: 83919.71,
    change_pct: 2.301,
    market_ts: 1795168949
  });
  assert.equal(env.urlFetchCalls.length, 1);

  const second = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.deepEqual(second.market, first.market);
  assert.equal(env.urlFetchCalls.length, 1, 'CacheService hit must skip second UrlFetchApp call');
});

test('notifications_feed.gs preserves small negative change (-0.004) without rounding to zero', () => {
  const env = loadFeed(notificationsSource, {
    marketBody: JSON.stringify({
      chart: {
        result: [
          {
            meta: {
              regularMarketPrice: 80000.0,
              regularMarketChangePercent: -0.004,
              regularMarketTime: 1795168949
            }
          }
        ]
      }
    })
  });
  const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(res.market.ok, true);
  assert.equal(res.market.change_pct, -0.004);
  assert.equal(res.market.change_pct < 0, true);
});

test('notifications_feed.gs falls back to chartPreviousClose when regularMarketChangePercent absent', () => {
  const env = loadFeed(notificationsSource, {
    marketBody: JSON.stringify({
      chart: {
        result: [
          {
            meta: {
              regularMarketPrice: 99.0,
              chartPreviousClose: 100.0,
              regularMarketTime: 1795168949
            }
          }
        ]
      }
    })
  });
  const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(res.market.ok, true);
  assert.equal(res.market.change_pct, -1);
});

test('notifications_feed.gs handles Yahoo HTTP 500 or thrown fetch gracefully without breaking Calendar/Gmail', () => {
  const nowMs = 1700000000000;
  const envHttp500 = loadFeed(notificationsSource, {
    nowMs,
    marketStatus: 500,
    marketBody: 'upstream error',
    events: [makeEvent({ id: 'ev1', title: 'Sync', startMs: nowMs + 120000 })]
  });
  const r500 = envHttp500.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(r500.ok, true);
  assert.equal(r500.meeting.alert, true);
  assert.deepEqual(r500.market, { ok: false, symbol: '^BSESN', error: 'http_500' });
  assert.equal(envHttp500.cacheMap.size, 0, 'Failed market fetch must not be cached');

  const envThrow = loadFeed(notificationsSource, {
    nowMs,
    marketThrow: 'DNS failure'
  });
  const rThrow = envThrow.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(rThrow.ok, true);
  assert.deepEqual(rThrow.market, { ok: false, symbol: '^BSESN', error: 'fetch_error' });
  assert.equal(envThrow.cacheMap.size, 0, 'Thrown market fetch must not be cached');

  const badBodies = [
    '{not json',
    JSON.stringify({ chart: { result: [{ meta: { regularMarketPrice: 0, regularMarketChangePercent: 1.0, regularMarketTime: 1795168949 } }] } }),
    JSON.stringify({ chart: { result: [{ meta: { regularMarketPrice: 80000, regularMarketChangePercent: 1.0, regularMarketTime: 1600000000 } }] } }),
    JSON.stringify({ chart: { result: [{ meta: { regularMarketPrice: 80000, regularMarketChangePercent: 1.0, regularMarketTime: 5000000000 } }] } })
  ];
  for (const badBody of badBodies) {
    const envBad = loadFeed(notificationsSource, { nowMs, marketBody: badBody });
    const rBad = envBad.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
    assert.equal(rBad.ok, true);
    assert.equal(rBad.market.ok, false);
    assert.equal(envBad.cacheMap.size, 0, 'Invalid market payload must not be cached');
  }
});

// 7. Fault isolation, reply-thread self-filtering & query1->query2 fallback tests
test('notifications_feed.gs filters self-sent messages per message without dropping reply threads', () => {
  const nowMs = 1700000000000;
  const env = loadFeed(notificationsSource, {
    nowMs,
    selfEmail: 'me@example.com',
    inboxUnreadCount: 2,
    threads: [
      {
        getMessages: () => [
          makeMessage({
            id: 'self-sent-1',
            from: 'Me <me@example.com>',
            subject: 'Project Thread',
            dateMs: nowMs - 60000,
            unread: true
          }),
          makeMessage({
            id: 'reply-from-alex',
            from: 'Alex <alex@example.com>',
            subject: 'Re: Project Thread',
            dateMs: nowMs - 10000,
            unread: true
          })
        ]
      }
    ]
  });
  const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(res.gmail.latest_id, 'reply-from-alex');
  assert.equal(res.gmail.from, 'Alex <alex@example.com>');

  // Thread containing ONLY self-sent unread messages (including spoofed display-name <other@x.com>) is skipped
  const envSelfOnly = loadFeed(notificationsSource, {
    nowMs,
    selfEmail: 'me@example.com',
    inboxUnreadCount: 2,
    threads: [
      {
        getMessages: () => [
          makeMessage({
            id: 'only-self',
            from: 'ME@EXAMPLE.COM',
            subject: 'Note to self',
            dateMs: nowMs - 5000,
            unread: true
          }),
          makeMessage({
            id: 'self-spoofed-display',
            from: '"Fake <other@x.com>" <me@example.com>',
            subject: 'Spoofed display name',
            dateMs: nowMs - 2000,
            unread: true
          })
        ]
      }
    ]
  });
  assert.equal(
    envSelfOnly.invokeDoGet({ parameter: { token: 'secret-token-1234' } }).gmail.latest_id,
    null
  );
});

test('notifications_feed.gs isolates Gmail and Calendar exceptions without crashing doGet()', () => {
  const nowMs = 1700000000000;
  const envGmailFail = loadFeed(notificationsSource, {
    nowMs,
    gmailThrow: 'Service invoked too many times for one day: gmail',
    events: [makeEvent({ id: 'ev-ok', title: 'Standup', startMs: nowMs + 120000 })]
  });
  const rGmail = envGmailFail.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(rGmail.ok, true);
  assert.equal(rGmail.meeting.alert, true);
  assert.equal(rGmail.gmail.latest_id, null);
  assert.equal(rGmail.gmail.error, 'gmail_error');
  assert.equal(rGmail.market.ok, true);

  const envCalFail = loadFeed(notificationsSource, {
    nowMs,
    calendarThrow: 'Calendar quota exceeded',
    inboxUnreadCount: 1,
    threads: [{ getMessages: () => [makeMessage({ id: 'm-ok', dateMs: nowMs - 5000 })] }]
  });
  const rCal = envCalFail.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(rCal.ok, true);
  assert.equal(rCal.meeting.alert, false);
  assert.equal(rCal.meeting.error, 'calendar_error');
  assert.equal(rCal.gmail.latest_id, 'm-ok');
  assert.equal(rCal.market.ok, true);
});

test('notifications_feed.gs falls back from query1 HTML 200 error page to query2 valid JSON', () => {
  const validJson = JSON.stringify({
    chart: {
      result: [
        {
          meta: {
            regularMarketPrice: 84000.5,
            regularMarketChangePercent: 0.75,
            regularMarketTime: 1795168949
          }
        }
      ]
    }
  });
  const env = loadFeed(notificationsSource, {
    marketResponses: [
      { status: 200, body: '<html>Rate limited</html>' },
      { status: 200, body: validJson }
    ]
  });
  const res = env.invokeDoGet({ parameter: { token: 'secret-token-1234' } });
  assert.equal(res.ok, true);
  assert.equal(res.market.ok, true);
  assert.equal(res.market.price, 84000.5);
  assert.equal(env.urlFetchCalls.length, 2);
  assert.equal(env.urlFetchCalls[0].url.includes('query1.finance.yahoo.com'), true);
  assert.equal(env.urlFetchCalls[1].url.includes('query2.finance.yahoo.com'), true);
});

// Report results
let passedCount = 0;
for (const r of results) {
  if (r.passed) {
    passedCount += 1;
    console.log(`PASS: ${r.name}`);
  } else {
    console.error(`FAIL: ${r.name}`);
    console.error(r.err);
  }
}

console.log(`\nSummary: ${passedCount}/${results.length} tests passed.`);
if (passedCount !== results.length) {
  process.exit(1);
}
