/**
 * Unified Google Calendar (M1) + Gmail (M2) + BSE SENSEX (Magic Home) JSON feed for standalone ESP32.
 *
 * Setup:
 * 1. Paste into https://script.google.com
 * 2. Run setupToken() once to authorize Calendar + Gmail + UrlFetch access and create API_TOKEN in Script Properties.
 * 3. Read API_TOKEN from Project Settings -> Script Properties (never logged or hardcoded).
 * 4. Deploy -> New deployment (or Manage deployments -> Edit -> New version) -> Web app (Execute as: Me, Who has access: Anyone).
 */

var MARKET_SYMBOL = '^BSESN';
var MARKET_URL = 'https://query1.finance.yahoo.com/v8/finance/chart/%5EBSESN?interval=1d&range=1d';
var MARKET_FALLBACK_URL = 'https://query2.finance.yahoo.com/v8/finance/chart/%5EBSESN?interval=1d&range=1d';
var MARKET_CACHE_KEY = 'MARKET_BSESN_V1';
var MARKET_CACHE_TTL_SEC = 120;

function setupToken() {
  var props = PropertiesService.getScriptProperties();
  var existing = props.getProperty('API_TOKEN');

  // Verify Calendar, Gmail & external UrlFetch authorization during one-time setup
  var cal = CalendarApp.getDefaultCalendar();
  Logger.log('Authorized default calendar: ' + cal.getName());

  var unreadCount = GmailApp.getInboxUnreadCount();
  Logger.log('Authorized Gmail inbox unread count: ' + unreadCount);

  try {
    var marketProbe = buildMarketSection();
    Logger.log('Authorized SENSEX market fetch ok=' + Boolean(marketProbe && marketProbe.ok));
  } catch (err) {
    Logger.log('Market fetch check failed: ' + err);
  }

  if (!existing) {
    var token = (Utilities.getUuid() + Utilities.getUuid()).replace(/-/g, '');
    props.setProperty('API_TOKEN', token);
    Logger.log('API_TOKEN generated and saved.');
  } else {
    Logger.log('API_TOKEN already exists in Script Properties.');
  }
  Logger.log('Open Project Settings -> Script Properties to copy API_TOKEN.');
}

function safeEqual(a, b) {
  if (typeof a !== 'string' || typeof b !== 'string') {
    return false;
  }
  var lenA = a.length;
  var lenB = b.length;
  if (lenA === 0 || lenB === 0) {
    return false;
  }
  var maxLen = Math.max(lenA, lenB);
  var diff = lenA ^ lenB;
  for (var i = 0; i < maxLen; i++) {
    var chA = i < lenA ? a.charCodeAt(i) : 0;
    var chB = i < lenB ? b.charCodeAt(i) : 0;
    diff |= (chA ^ chB);
  }
  return diff === 0;
}

function sanitizeText(text, maxLen, fallback) {
  var s = String(text == null ? '' : text)
    .replace(/\s+/g, ' ')
    .replace(/[\x00-\x1F\x7F]/g, '')
    .replace(/\s+/g, ' ')
    .trim() || (fallback || 'Untitled');
  if (s.length <= maxLen) {
    return s;
  }
  if (maxLen <= 3) {
    return s.slice(0, maxLen);
  }
  return s.slice(0, maxLen - 3) + '...';
}

function truncateTitle(text, maxLen) {
  return sanitizeText(text, maxLen, 'Untitled');
}

function jsonResponse(obj) {
  return ContentService
    .createTextOutput(JSON.stringify(obj))
    .setMimeType(ContentService.MimeType.JSON);
}

function buildCalendarSection(nowMs, leadMins) {
  var leadMs = leadMins * 60 * 1000;
  var now = new Date(nowMs);
  var horizon = new Date(nowMs + 24 * 60 * 60 * 1000);

  var rawEvents = CalendarApp.getDefaultCalendar().getEvents(now, horizon) || [];
  var upcoming = [];

  for (var i = 0; i < rawEvents.length; i++) {
    var ev = rawEvents[i];
    if (ev.isAllDayEvent()) {
      continue;
    }
    if (ev.getMyStatus() === CalendarApp.GuestStatus.NO) {
      continue;
    }
    var startMs = ev.getStartTime().getTime();
    if (startMs <= nowMs) {
      continue;
    }
    upcoming.push({
      ev: ev,
      startMs: startMs
    });
  }

  upcoming.sort(function (a, b) {
    return a.startMs - b.startMs;
  });

  var nextObj = null;
  var meetingObj = { alert: false };

  if (upcoming.length > 0) {
    var first = upcoming[0];
    var diffMs = first.startMs - nowMs;
    var minsLeft = Math.ceil(diffMs / 60000);
    var startTs = Math.floor(first.startMs / 1000);
    var title = truncateTitle(first.ev.getTitle(), 60);

    nextObj = {
      title: title,
      mins_left: minsLeft,
      start_ts: startTs
    };

    if (diffMs > 0 && diffMs <= leadMs) {
      meetingObj = {
        alert: true,
        id: first.ev.getId() + '_' + startTs,
        title: title,
        mins_left: minsLeft,
        start_ts: startTs
      };
    }
  }

  return {
    meeting: meetingObj,
    next: nextObj
  };
}

function getSelfEmailLower() {
  try {
    if (typeof Session !== 'undefined' && Session) {
      var getters = [Session.getEffectiveUser, Session.getActiveUser];
      for (var i = 0; i < getters.length; i++) {
        if (typeof getters[i] === 'function') {
          var user = getters[i].call(Session);
          if (user && typeof user.getEmail === 'function') {
            var email = user.getEmail();
            if (typeof email === 'string' && email.trim()) {
              return email.trim().toLowerCase();
            }
          }
        }
      }
    }
  } catch (ignoreErr) {
    // User email may be unavailable in restricted contexts
  }
  return '';
}

function isFromSelf(fromHeader, selfEmailLower) {
  if (!selfEmailLower || typeof fromHeader !== 'string') {
    return false;
  }
  var lower = fromHeader.toLowerCase();
  var matches = lower.match(/<([^<>]+)>/g);
  var addr = lower.trim();
  if (matches && matches.length > 0) {
    var last = matches[matches.length - 1];
    addr = last.slice(1, -1).trim();
  }
  return addr === selfEmailLower;
}

function buildGmailSection() {
  var unreadCount = GmailApp.getInboxUnreadCount();
  var threads = GmailApp.search('in:inbox is:unread newer_than:1h', 0, 5) || [];
  var selfEmailLower = getSelfEmailLower();

  var latestMsg = null;
  var latestMs = -1;

  for (var i = 0; i < threads.length; i++) {
    var msgs = threads[i].getMessages() || [];
    for (var j = msgs.length - 1; j >= 0; j--) {
      var msg = msgs[j];
      if (msg.isDraft() || !msg.isUnread()) {
        continue;
      }
      if (isFromSelf(msg.getFrom(), selfEmailLower)) {
        continue;
      }
      var msgMs = msg.getDate().getTime();
      if (!latestMsg || msgMs > latestMs) {
        latestMsg = msg;
        latestMs = msgMs;
      }
    }
  }

  if (!latestMsg) {
    return {
      unread_count: unreadCount,
      latest_id: null
    };
  }

  return {
    unread_count: unreadCount,
    latest_id: String(latestMsg.getId()),
    from: sanitizeText(latestMsg.getFrom(), 48, 'Unknown'),
    subject: sanitizeText(latestMsg.getSubject(), 60, '(No Subject)'),
    ts: Math.floor(latestMs / 1000)
  };
}

function parseYahooMarketPayload(jsonText) {
  if (typeof jsonText !== 'string' || !jsonText) {
    return null;
  }
  var parsed = JSON.parse(jsonText);
  if (!parsed || !parsed.chart || !parsed.chart.result || !parsed.chart.result.length) {
    return null;
  }
  var meta = parsed.chart.result[0] && parsed.chart.result[0].meta;
  if (!meta || typeof meta !== 'object') {
    return null;
  }
  var price = meta.regularMarketPrice;
  var marketTs = meta.regularMarketTime;
  if (typeof price !== 'number' || !isFinite(price) || price <= 0) {
    return null;
  }
  if (typeof marketTs !== 'number' || !isFinite(marketTs) || marketTs < 1700000000 || marketTs > 4102444800) {
    return null;
  }

  var changePct = null;
  if (typeof meta.regularMarketChangePercent === 'number' && isFinite(meta.regularMarketChangePercent)) {
    changePct = meta.regularMarketChangePercent;
  } else if (
    typeof meta.chartPreviousClose === 'number' &&
    isFinite(meta.chartPreviousClose) &&
    meta.chartPreviousClose > 0
  ) {
    changePct = ((price - meta.chartPreviousClose) / meta.chartPreviousClose) * 100;
  } else {
    return null;
  }

  if (typeof changePct !== 'number' || !isFinite(changePct)) {
    return null;
  }

  var roundedPrice = Math.round(price * 100) / 100;
  var roundedPct = Math.round(changePct * 10000) / 10000;
  if (!isFinite(roundedPrice) || !isFinite(roundedPct)) {
    return null;
  }
  if (roundedPct === 0) {
    roundedPct = 0;
  }

  return {
    ok: true,
    symbol: MARKET_SYMBOL,
    price: roundedPrice,
    change_pct: roundedPct,
    market_ts: Math.floor(marketTs)
  };
}

function buildMarketSection() {
  try {
    var cache = (typeof CacheService !== 'undefined' && CacheService && CacheService.getScriptCache)
      ? CacheService.getScriptCache()
      : null;
    if (cache) {
      var cachedRaw = cache.get(MARKET_CACHE_KEY);
      if (cachedRaw) {
        try {
          var cachedObj = JSON.parse(cachedRaw);
          if (cachedObj && cachedObj.ok === true) {
            return cachedObj;
          }
        } catch (ignoreCacheErr) {
          // Ignore corrupt cache entry and refresh
        }
      }
    }

    var urls = [MARKET_URL, MARKET_FALLBACK_URL];
    var lastError = 'fetch_error';
    for (var i = 0; i < urls.length; i++) {
      var resp;
      try {
        resp = UrlFetchApp.fetch(urls[i], {
          muteHttpExceptions: true
        });
      } catch (reqErr) {
        lastError = 'fetch_error';
        continue;
      }
      if (!resp || resp.getResponseCode() !== 200) {
        lastError = 'http_' + (resp ? resp.getResponseCode() : 'unknown');
        continue;
      }
      var marketData = null;
      try {
        marketData = parseYahooMarketPayload(resp.getContentText());
      } catch (parseErr) {
        marketData = null;
      }
      if (!marketData) {
        lastError = 'invalid_payload';
        continue;
      }
      if (cache) {
        cache.put(MARKET_CACHE_KEY, JSON.stringify(marketData), MARKET_CACHE_TTL_SEC);
      }
      return marketData;
    }

    return {
      ok: false,
      symbol: MARKET_SYMBOL,
      error: lastError
    };
  } catch (err) {
    return {
      ok: false,
      symbol: MARKET_SYMBOL,
      error: 'fetch_error'
    };
  }
}

function doGet(e) {
  var params = (e && e.parameter) ? e.parameter : {};
  var providedToken = typeof params.token === 'string' ? params.token : '';
  var expectedToken = PropertiesService.getScriptProperties().getProperty('API_TOKEN') || '';

  if (!safeEqual(providedToken, expectedToken)) {
    return jsonResponse({ ok: false, error: 'unauthorized' });
  }

  var rawLead = params.lead !== undefined ? parseInt(params.lead, 10) : 5;
  var leadMins = isNaN(rawLead) ? 5 : Math.min(60, Math.max(1, rawLead));

  var nowMs = Date.now();
  var calData;
  try {
    calData = buildCalendarSection(nowMs, leadMins);
  } catch (calErr) {
    calData = { meeting: { alert: false, id: null, error: 'calendar_error' }, next: null };
  }
  var gmailData;
  try {
    gmailData = buildGmailSection();
  } catch (gmailErr) {
    gmailData = { unread_count: 0, latest_id: null, error: 'gmail_error' };
  }
  var marketData = buildMarketSection();

  return jsonResponse({
    ok: true,
    ts: Math.floor(nowMs / 1000),
    lead_mins: leadMins,
    meeting: calData.meeting,
    next: calData.next,
    gmail: gmailData,
    market: marketData
  });
}
