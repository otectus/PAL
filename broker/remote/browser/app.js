// PAL's browser companion (broker/remote/browser.ts). It proves which browser this is with two keys that the browser
// keeps and cannot export, speaks the same protocol as PAL Mobile, and shows everything it receives as text.
import { base64, canonical, derSignature, digest, pairingCode, random, sha256 } from '/protocol.js';

const $ = id => document.getElementById(id);
const encoder = new TextEncoder();
const REQUEST_TIMEOUT_MS = 30_000;
const TRANSPORT_SETUP_MS = 30_000;
const MAX_PAIR_INBOX = 2;

const sign = async (key, value) => base64(derSignature(new Uint8Array(await crypto.subtle.sign({ name: 'ECDSA', hash: 'SHA-256' }, key, encoder.encode(canonical(value))))));
const publicKey = async pair => base64(await crypto.subtle.exportKey('spki', pair.publicKey));
const newKeys = () => crypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, false, ['sign', 'verify']);

// One identity for each address, kept by the browser: two keys that can sign and cannot be read.
const database = () => new Promise((done, fail) => { const request = indexedDB.open('pal-companion', 1); request.onupgradeneeded = () => request.result.createObjectStore('identity'); request.onsuccess = () => done(request.result); request.onerror = () => fail(request.error); });
const stored = async (mode, work) => { const db = await database(); try { return await new Promise((done, fail) => { const transaction = db.transaction('identity', mode), request = work(transaction.objectStore('identity')); transaction.oncomplete = () => done(request?.result); transaction.onerror = () => fail(transaction.error); }); } finally { db.close(); } };
const loadIdentity = () => stored('readonly', store => store.get('self'));
const saveIdentity = value => stored('readwrite', store => store.put(value, 'self'));
const dropIdentity = () => stored('readwrite', store => store.delete('self'));

const state = {
  identity: undefined,
  socket: undefined,
  welcome: undefined,
  operations: new Set(),
  pending: new Map(),
  sessions: [],
  sessionIds: [],
  sessionById: new Map(),
  missingSessionIds: new Set(),
  nextSessionOffset: null,
  total: 0,
  selected: '',
  messages: new Map(),
  messageNodes: new Map(),
  before: null,
  cacheEpoch: '',
  approvals: [],
  access: undefined,
  projects: [],
  providers: {},
  retry: 0,
  retryTimer: undefined,
  wanted: false,
  pairing: undefined,
  pairAttempt: 0,
  transportGen: 0,
  selectionGen: 0,
  editors: new Map(),
  commands: new Map(),
  statusInFlight: new Set(),
  notices: new Map(),
  lastAnnounced: '',
  pendingFrame: null,
  pendingFrameFollow: false,
  askCancel: null,
  scopeRestricted: false,
  lastScopeVersion: undefined,
};

const show = (id, on) => { const node = $(id); if (node) node.hidden = !on; };
const say = text => { const node = $('status'); if (node) node.textContent = text; };
const announce = text => {
  const node = $('liveStatus');
  if (!node || !text || text === state.lastAnnounced) return;
  state.lastAnnounced = text;
  node.textContent = text;
};
const problem = (id, text) => { const node = $(id); if (!node) return; node.textContent = text || ''; node.hidden = !text; };
const element = (tag, text, name) => { const node = document.createElement(tag); if (text !== undefined) node.textContent = text; if (name) node.className = name; return node; };
const may = method => state.operations.has(method);

/** Compare normalized non-negative decimal revision strings without floating-point coercion. */
function compareRevision(a, b) {
  const norm = v => {
    const raw = String(v ?? '0').trim();
    if (!/^\d+$/.test(raw)) return '0';
    return raw.replace(/^0+(?=\d)/, '');
  };
  const da = norm(a), db = norm(b);
  if (da.length !== db.length) return da.length < db.length ? -1 : 1;
  return da < db ? -1 : da > db ? 1 : 0;
}

function editorKey(sessionId) {
  return state.identity?.deviceId && sessionId ? `${state.identity.deviceId}:${sessionId}` : '';
}
function getEditor(sessionId) {
  const key = editorKey(sessionId);
  if (!key) return null;
  let entry = state.editors.get(key);
  if (!entry) {
    const summary = state.sessionById.get(sessionId);
    entry = {
      generation: 0,
      text: '',
      reviewedDraft: summary?.draftIncluded !== false ? (summary?.draft || '') : undefined,
      reviewedDraftRevision: summary ? (summary.draftRevision || '0') : undefined,
      reviewedConfigRevision: summary ? (summary.configRevision || '0') : undefined,
      reviewedRouteRevision: summary ? (summary.routeRevision || '') : undefined,
    };
    state.editors.set(key, entry);
  }
  return entry;
}
function setSessionNotice(sessionId, text) {
  const key = sessionId || '';
  if (text) state.notices.set(key, text);
  else state.notices.delete(key);
  if (key === state.selected || (!state.selected && key === '')) problem('notice', text || '');
}
function renderNoticeForSelected() {
  problem('notice', state.notices.get(state.selected) || '');
}

function clearRetryTimer() {
  if (state.retryTimer !== undefined) {
    clearTimeout(state.retryTimer);
    state.retryTimer = undefined;
  }
}
function clearPendingSyncTimer() {
  if (pendingSync !== undefined) {
    clearTimeout(pendingSync);
    pendingSync = undefined;
  }
}
function cancelScheduledFrame() {
  if (state.pendingFrame !== null) {
    if (typeof cancelAnimationFrame === 'function') cancelAnimationFrame(state.pendingFrame);
    else clearTimeout(state.pendingFrame);
    state.pendingFrame = null;
  }
  state.pendingFrameFollow = false;
}
function closeDialog(id) {
  const dlg = $(id);
  if (dlg && dlg.open && typeof dlg.close === 'function') dlg.close();
}
function closeAllDialogs() {
  if (state.askCancel) {
    const cancel = state.askCancel;
    state.askCancel = null;
    cancel();
  }
  closeDialog('confirm');
  closeDialog('approvals');
  closeDialog('access');
}

function failAllPending(reason) {
  const entries = [...state.pending.values()];
  state.pending.clear();
  for (const entry of entries) entry.fail(new Error(reason));
}

function clearPrivateViews() {
  cancelScheduledFrame();
  clearPendingSyncTimer();
  closeAllDialogs();
  state.selectionGen++;
  state.selected = '';
  state.sessions = [];
  state.sessionIds = [];
  state.sessionById.clear();
  state.missingSessionIds.clear();
  state.nextSessionOffset = null;
  state.total = 0;
  state.messages.clear();
  state.messageNodes.clear();
  state.before = null;
  state.approvals = [];
  state.access = undefined;
  state.projects = [];
  state.providers = {};
  state.editors.clear();
  state.notices.clear();
  state.lastAnnounced = '';
  const clearNode = id => { const n = $(id); if (n && typeof n.replaceChildren === 'function') n.replaceChildren(); };
  clearNode('sessions');
  clearNode('messages');
  clearNode('approvalList');
  clearNode('accessList');
  if ($('text')) $('text').value = '';
  if ($('filter')) $('filter').value = '';
  if ($('title')) $('title').textContent = 'Choose a conversation';
  if ($('about')) $('about').textContent = '';
  if ($('readonly')) $('readonly').textContent = '';
  if ($('historyStatus')) { $('historyStatus').textContent = ''; show('historyStatus', false); }
  problem('notice', '');
  problem('accessProblem', '');
  show('earlier', false);
  show('more', false);
  show('stop', false);
  show('composer', false);
  show('readonly', false);
  show('quotaWait', false);
  show('commandBanner', false);
  show('workspace', false);
  show('showApprovals', false);
}

function createBoundedInbox(socket, maxQueued = MAX_PAIR_INBOX) {
  const queue = [];
  let waiter = null;
  let terminalError = null;
  const finish = err => {
    if (terminalError) return;
    terminalError = err;
    if (waiter) {
      const currentWaiter = waiter;
      waiter = null;
      currentWaiter.fail(err);
    }
  };
  socket.onmessage = event => {
    if (terminalError) return;
    if (typeof event.data !== 'string') {
      finish(new Error('Unexpected binary frame during pairing.'));
      try { socket.close(); } catch {}
      return;
    }
    let frame;
    try { frame = JSON.parse(event.data); } catch {
      finish(new Error('The desktop sent invalid pairing data.'));
      try { socket.close(); } catch {}
      return;
    }
    if (!frame || typeof frame !== 'object' || typeof frame.type !== 'string') {
      finish(new Error('The desktop sent a malformed pairing frame.'));
      try { socket.close(); } catch {}
      return;
    }
    if (waiter) {
      const currentWaiter = waiter;
      waiter = null;
      currentWaiter.done(frame);
      return;
    }
    if (queue.length >= maxQueued) {
      finish(new Error('Unexpected extra pairing messages from the desktop.'));
      try { socket.close(); } catch {}
      return;
    }
    queue.push(frame);
  };
  socket.onerror = () => finish(new Error('The desktop pairing connection failed.'));
  socket.onclose = () => finish(new Error('The desktop ended the pairing.'));
  const next = (timeoutMs = TRANSPORT_SETUP_MS) => {
    if (queue.length) return Promise.resolve(queue.shift());
    if (terminalError) return Promise.reject(terminalError);
    return new Promise((done, fail) => {
      const bounded = Math.max(100, timeoutMs);
      const timer = setTimeout(() => {
        if (waiter && waiter.timer === timer) {
          waiter = null;
          const err = new Error('Pairing timed out waiting for the desktop.');
          finish(err);
          try { socket.close(); } catch {}
        }
      }, bounded);
      waiter = {
        timer,
        done: frame => { clearTimeout(timer); done(frame); },
        fail: err => { clearTimeout(timer); fail(err); },
      };
    });
  };
  return { next, fail: finish };
}

function connect(timeoutMs = TRANSPORT_SETUP_MS) {
  const socket = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/browser/v1`, 'cere.mobile.v1');
  return new Promise((done, fail) => {
    let settled = false;
    const timer = setTimeout(() => {
      if (settled) return;
      settled = true;
      try { socket.close(); } catch {}
      fail(new Error('Timed out connecting to the desktop.'));
    }, timeoutMs);
    socket.onopen = () => { if (settled) return; settled = true; clearTimeout(timer); done(socket); };
    socket.onerror = () => { if (settled) return; settled = true; clearTimeout(timer); fail(new Error('The desktop does not answer.')); };
    socket.onclose = () => { if (settled) return; settled = true; clearTimeout(timer); fail(new Error('The desktop closed the connection.')); };
  });
}

// Pairing: the code proves the person read it from the desktop; the words prove nobody stood between.
async function pair(code, name) {
  const attempt = ++state.pairAttempt;
  if (state.pairing) { try { state.pairing.close(); } catch {} state.pairing = undefined; }
  const socket = await connect(TRANSPORT_SETUP_MS);
  if (attempt !== state.pairAttempt) { try { socket.close(); } catch {} throw new Error('Pairing was superseded.'); }
  state.pairing = socket;
  // Install the ordered bounded inbox BEFORE sending any handshake frame so early confirmations are never missed.
  const inbox = createBoundedInbox(socket, MAX_PAIR_INBOX);
  try {
    const keys = { connection: await newKeys(), action: await newKeys() };
    if (attempt !== state.pairAttempt) throw new Error('Pairing was cancelled.');
    socket.send(JSON.stringify({ v: 1, type: 'browser.offer' }));
    const first = await inbox.next(TRANSPORT_SETUP_MS);
    if (attempt !== state.pairAttempt) throw new Error('Pairing was cancelled.');
    if (first.type !== 'browser.offer' || !first.offer || typeof first.offer.pairingId !== 'string' || typeof first.offer.desktopId !== 'string' || typeof first.offer.nonce !== 'string') {
      throw new Error('No pairing is open on the desktop. Choose “Pair a browser” there first.');
    }
    const offer = first.offer;
    const offerRemaining = typeof offer.expiresAt === 'number' ? offer.expiresAt - Date.now() : TRANSPORT_SETUP_MS;
    if (offerRemaining <= 0) throw new Error('The pairing code has expired. Make a new one on the desktop.');
    const body = { type: 'browser-response', v: 1, desktopId: offer.desktopId, pairingId: offer.pairingId, offerDigest: await digest(offer), nonce: offer.nonce, deviceId: crypto.randomUUID(), name, keyVersion: 1, connectionKey: await publicKey(keys.connection), actionKey: await publicKey(keys.action), deviceNonce: random(32) };
    const transcript = { domain: 'pal.browser.pair.response.v1', response: body };
    const response = { ...body, connectionProof: await sign(keys.connection.privateKey, transcript), actionProof: await sign(keys.action.privateKey, transcript) };
    const secret = await crypto.subtle.importKey('raw', encoder.encode(pairingCode(code)), { name: 'HMAC', hash: 'SHA-256' }, false, ['sign']);
    const codeProof = base64(await crypto.subtle.sign('HMAC', secret, encoder.encode(canonical({ domain: 'pal.browser.pair.code.v1', offer, response: body }))));
    socket.send(JSON.stringify({ v: 1, type: 'browser.pair', response, codeProof }));
    const received = await inbox.next(Math.min(TRANSPORT_SETUP_MS, Math.max(1000, offerRemaining)));
    if (attempt !== state.pairAttempt) throw new Error('Pairing was cancelled.');
    if (received.type !== 'pair.received') throw new Error(received.message || 'The desktop refused this code.');
    const wordsRes = await fetch('/words.json');
    if (!wordsRes.ok) throw new Error('Could not load confirmation word list.');
    const words = await wordsRes.json();
    if (!Array.isArray(words) || words.length < 256) throw new Error('Invalid confirmation word list.');
    if (attempt !== state.pairAttempt) throw new Error('Pairing was cancelled.');
    const sum = await sha256(await digest(offer) + '.' + await digest(response));
    $('sas').textContent = [...sum.slice(0, 6)].map(value => words[value]).join(' ');
    $('pairAccess').textContent = offer.role === 'observer' ? `This browser will read conversations of ${offer.name} and can Stop and Deny.` : `This browser will read and send messages in the projects chosen on ${offer.name}.`;
    show('pair', false); show('compare', true); say('Waiting for the desktop…');
    const waitMs = typeof offer.expiresAt === 'number' ? Math.max(1000, offer.expiresAt - Date.now() + 5000) : 5 * 60_000;
    const outcome = await inbox.next(waitMs);
    if (attempt !== state.pairAttempt) throw new Error('Pairing was cancelled.');
    if (outcome.type !== 'pair.confirmed') {
      throw new Error(outcome.reason === 'expired' ? 'The code ended before the desktop confirmed. Make a new one there.' : 'The desktop did not confirm this browser.');
    }
    const identity = { deviceId: body.deviceId, desktopId: offer.desktopId, desktop: offer.name, name, connection: keys.connection.privateKey, action: keys.action.privateKey };
    try { await saveIdentity(identity); } catch { throw new Error('This browser could not store its pairing keys. Check storage permissions and try again.'); }
    return identity;
  } finally {
    if (state.pairing === socket) state.pairing = undefined;
    try { socket.close(); } catch {}
  }
}

// A connection: a challenge, a signature, and then requests that each have an answer.
async function open() {
  const { identity } = state;
  if (!identity) return;
  clearRetryTimer();
  state.wanted = true;
  const gen = ++state.transportGen;
  if (state.socket) {
    const prev = state.socket;
    state.socket = undefined;
    state.welcome = undefined;
    failAllPending('Connection restarted. Check whether it happened before trying again.');
    try { prev.close(); } catch {}
  }
  say('Connecting…');
  let socket;
  try {
    socket = await connect(TRANSPORT_SETUP_MS);
  } catch {
    if (gen !== state.transportGen) return;
    return later(false, gen);
  }
  if (gen !== state.transportGen || !state.wanted || state.identity !== identity) {
    try { socket.close(); } catch {}
    return;
  }
  state.socket = socket;
  let authenticated = false;
  const setupTimer = setTimeout(() => {
    if (gen !== state.transportGen || authenticated) return;
    failAttempt(new Error('Authentication with the desktop timed out.'));
  }, TRANSPORT_SETUP_MS);

  const failAttempt = err => {
    clearTimeout(setupTimer);
    if (gen !== state.transportGen) return;
    if (state.socket === socket) {
      state.socket = undefined;
      state.welcome = undefined;
    }
    failAllPending(err?.message || 'The connection ended. Check whether it happened before trying again.');
    try { socket.close(); } catch {}
    if (state.wanted) later(false, gen);
  };

  const hello = { v: 1, type: 'hello', protocolMin: 0, protocolMax: 0, desktopId: identity.desktopId, deviceId: identity.deviceId, keyVersion: 1, clientNonce: random(32), appVersion: 'browser-1' };

  // Install receiver before sending hello so no immediate challenge is ever lost.
  socket.onmessage = async event => {
    if (gen !== state.transportGen || state.socket !== socket) return;
    if (typeof event.data !== 'string') return;
    let frame;
    try { frame = JSON.parse(event.data); } catch {
      failAttempt(new Error('The desktop sent invalid data.'));
      return;
    }
    try {
      if (frame.type === 'auth.challenge') {
        const { challengeId, serverNonce, epoch, audience, expiresAt } = frame;
        const challenge = { challengeId, serverNonce, epoch, audience, expiresAt };
        const signature = await sign(identity.connection, { domain: 'cere.mobile.auth.v1', helloDigest: await digest(hello), challenge, desktopId: identity.desktopId, deviceId: identity.deviceId, keyVersion: 1, epoch });
        if (gen !== state.transportGen || state.socket !== socket) return;
        socket.send(JSON.stringify({ v: 1, type: 'auth', challengeId, signature }));
      } else if (frame.type === 'welcome') {
        clearTimeout(setupTimer);
        authenticated = true;
        const prevScope = state.lastScopeVersion;
        const scopeChanged = prevScope !== undefined && frame.scopeVersion !== prevScope;
        state.welcome = frame;
        state.lastScopeVersion = frame.scopeVersion;
        state.operations = new Set(frame.operations || []);
        state.retry = 0;
        if (scopeChanged || state.scopeRestricted) {
          // Treat narrower or changed scope as a fresh authorization boundary until sync completes.
          clearPrivateViews();
          pruneCommandsForScope(frame.scopeVersion);
        }
        await sync(gen);
        if (gen !== state.transportGen || state.socket !== socket) return;
        state.scopeRestricted = false;
        say(`Connected to ${identity.desktop}`);
        void reconcileCommands(gen);
      } else if (frame.type === 'response') {
        const waiting = state.pending.get(frame.id);
        if (waiting && waiting.transportGen === gen) {
          if (frame.error) waiting.fail(Object.assign(new Error(frame.error.message || 'Request failed'), { code: frame.error.code }));
          else waiting.done(frame.result);
        }
      } else if (frame.type === 'event') {
        await event_(frame, gen);
      }
    } catch (error) {
      failAttempt(error);
    }
  };
  socket.onerror = () => {
    if (gen !== state.transportGen || state.socket !== socket) return;
  };
  socket.onclose = event => {
    clearTimeout(setupTimer);
    if (gen !== state.transportGen || state.socket !== socket) return;
    if (event.code === 4003 && event.reason === 'AUTH_REVOKED') {
      void forgotten('The desktop removed this browser.');
      return;
    }
    state.socket = undefined;
    state.welcome = undefined;
    failAllPending('The connection ended. Check whether it happened before trying again.');
    if (event.code === 4003 && event.reason === 'SCOPE_CHANGED') {
      state.scopeRestricted = true;
      state.operations = new Set();
      clearPrivateViews();
      say('Permissions changed on the desktop. Refreshing…');
      later(false, gen);
      return;
    }
    later(event.code === 4001, gen);
  };
  try {
    socket.send(JSON.stringify(hello));
  } catch (error) {
    failAttempt(error);
  }
}

function later(refused = false, expectedGen = state.transportGen) {
  if (!state.wanted || expectedGen !== state.transportGen) return;
  clearRetryTimer();
  state.retry++;
  if (refused && state.retry > 2) {
    say('The desktop did not accept this browser.');
    problem('pairError', 'This browser is no longer paired with the desktop, or its access ended. Pair it again.');
    show('workspace', false); show('showAccess', true); show('pair', true);
    return;
  }
  say('Not connected. Trying again…');
  const delay = Math.min(30000, 1000 * 2 ** Math.min(state.retry, 5));
  state.retryTimer = setTimeout(() => {
    state.retryTimer = undefined;
    if (state.wanted && !state.socket && expectedGen === state.transportGen) open();
  }, delay);
}

function request(method, params = {}, extra = {}, timeoutMs = REQUEST_TIMEOUT_MS) {
  if (!state.socket || !state.welcome) return Promise.reject(new Error('Not connected to the desktop.'));
  const socket = state.socket;
  const transportGen = state.transportGen;
  const id = crypto.randomUUID();
  return new Promise((done, fail) => {
    let settled = false;
    const finish = (ok, value) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      state.pending.delete(id);
      if (ok) done(value); else fail(value);
    };
    const timer = setTimeout(() => {
      finish(false, Object.assign(new Error('The desktop did not answer in time. Check whether it happened before trying again.'), { code: 'TIMEOUT' }));
    }, timeoutMs);
    state.pending.set(id, {
      transportGen,
      done: value => finish(true, value),
      fail: err => finish(false, err),
    });
    try {
      socket.send(JSON.stringify({ v: 1, type: 'request', id, method, params, ...extra }));
    } catch (error) {
      finish(false, error instanceof Error ? error : new Error('Could not send request to the desktop.'));
    }
  });
}

function hasPendingCommand(method, targetId) {
  for (const cmd of state.commands.values()) {
    if (cmd.method === method && cmd.targetId === targetId && ['dispatched', 'accepted', 'uncertain', 'review'].includes(cmd.phase)) return true;
  }
  return false;
}
function pruneCommandsForScope(scopeVersion) {
  for (const [id, cmd] of state.commands) {
    if (cmd.scopeVersion && scopeVersion && cmd.scopeVersion !== scopeVersion) state.commands.delete(id);
  }
  drawCommandBanner();
}
function settleCommand(commandId) {
  state.commands.delete(commandId);
  state.statusInFlight.delete(commandId);
  drawCommandBanner();
  drawConversation();
  drawApprovals();
}
function applySendCompletion(cmd) {
  if (cmd.editorKey) {
    const editor = state.editors.get(cmd.editorKey);
    if (editor && editor.generation === cmd.editorGeneration) {
      editor.text = '';
      editor.generation++;
      if (state.selected === cmd.sessionId && $('text')) $('text').value = '';
    }
  }
  setSessionNotice(cmd.sessionId, '');
}
function handleCommandOutcomeError(cmd, error) {
  const code = error?.code;
  const uncertain = !code || code === 'TIMEOUT' || code === 'OUTCOME_UNKNOWN' || /connection ended|not answer in time/i.test(String(error?.message || ''));
  if (!uncertain) {
    settleCommand(cmd.commandId);
    return false;
  }
  cmd.phase = 'uncertain';
  cmd.message = 'The desktop did not confirm this action. Check status before trying again.';
  drawCommandBanner();
  drawConversation();
  drawApprovals();
  return true;
}

async function checkCommandStatus(commandId, expectedGen = state.transportGen) {
  const cmd = state.commands.get(commandId);
  if (!cmd || state.statusInFlight.has(commandId)) return;
  if (!state.socket || !state.welcome || expectedGen !== state.transportGen) return;
  if (!may('commands.status')) {
    cmd.phase = 'review';
    cmd.message = 'This desktop cannot confirm the earlier action automatically. Check the desktop before trying again.';
    drawCommandBanner();
    return;
  }
  state.statusInFlight.add(commandId);
  drawCommandBanner();
  try {
    const status = await request('commands.status', { commandId });
    if (expectedGen !== state.transportGen || !state.commands.has(commandId)) return;
    const outcome = status?.status;
    if (outcome === 'completed') {
      if (cmd.method === 'sessions.send') applySendCompletion(cmd);
      else if (cmd.method === 'approvals.answer') state.approvals = state.approvals.filter(other => other.id !== cmd.targetId);
      settleCommand(commandId);
      if (cmd.sessionId) setSessionNotice(cmd.sessionId, 'The earlier action completed on the desktop.');
      void sync(expectedGen).catch(() => {});
    } else if (outcome === 'failed') {
      const msg = status?.error?.message || 'The earlier action failed on the desktop.';
      settleCommand(commandId);
      setSessionNotice(cmd.sessionId || state.selected, msg);
    } else if (outcome === 'accepted' || outcome === 'running') {
      cmd.phase = 'accepted';
      cmd.message = 'The desktop is still processing the earlier action.';
      drawCommandBanner();
    } else {
      cmd.phase = 'review';
      cmd.message = 'The desktop could not confirm whether the earlier action ran. Check the desktop before trying again.';
      drawCommandBanner();
    }
  } catch (error) {
    if (expectedGen === state.transportGen && state.commands.has(commandId)) {
      cmd.phase = 'uncertain';
      cmd.message = error?.message || 'Could not check status yet. Try rechecking once connected.';
      drawCommandBanner();
    }
  } finally {
    state.statusInFlight.delete(commandId);
    drawCommandBanner();
  }
}

async function reconcileCommands(expectedGen = state.transportGen) {
  for (const cmd of [...state.commands.values()]) {
    if (expectedGen !== state.transportGen) return;
    if (cmd.phase === 'uncertain' || cmd.phase === 'accepted') {
      await checkCommandStatus(cmd.commandId, expectedGen);
    }
  }
}

function drawCommandBanner() {
  const banner = $('commandBanner');
  if (!banner) return;
  const active = [...state.commands.values()].find(cmd =>
    ['uncertain', 'accepted', 'review'].includes(cmd.phase) && (!cmd.sessionId || cmd.sessionId === state.selected)
  ) || [...state.commands.values()].find(cmd => ['uncertain', 'accepted', 'review'].includes(cmd.phase));
  if (!active) {
    show('commandBanner', false);
    return;
  }
  show('commandBanner', true);
  $('commandBannerText').textContent = active.message || 'An earlier action has an unconfirmed outcome.';
  const canRecheck = (active.phase === 'uncertain' || active.phase === 'accepted') && may('commands.status');
  show('recheckCommand', canRecheck);
  if ($('recheckCommand')) {
    $('recheckCommand').disabled = state.statusInFlight.has(active.commandId) || !state.welcome;
    $('recheckCommand').onclick = () => { void checkCommandStatus(active.commandId); };
  }
  show('dismissCommand', active.phase === 'review' || !may('commands.status'));
  if ($('dismissCommand')) {
    $('dismissCommand').onclick = () => settleCommand(active.commandId);
  }
}

async function mutate(method, params, meta = {}) {
  const commandId = meta.commandId || crypto.randomUUID();
  const trackable = method !== 'sessions.read' && method !== 'devices.selfRevoke';
  const entry = trackable ? {
    commandId, method,
    targetId: meta.targetId || params?.sessionId || params?.approvalId || method,
    sessionId: meta.sessionId ?? params?.sessionId ?? '',
    scopeVersion: state.welcome?.scopeVersion,
    phase: 'dispatched',
    ...meta,
  } : null;
  if (entry) {
    state.commands.set(commandId, entry);
    drawConversation();
    drawApprovals();
  }
  try {
    const result = await request(method, params, { commandId });
    if (entry) settleCommand(commandId);
    return result;
  } catch (error) {
    if (entry) handleCommandOutcomeError(entry, error);
    throw error;
  }
}

/** An action the desktop wants proved: signed for exactly these parameters, once. */
async function signed(method, params, key, meta = {}) {
  const { identity, welcome } = state;
  if (!identity || !welcome) throw new Error('Not connected to the desktop.');
  const commandId = meta.commandId || crypto.randomUUID();
  const paramsDigest = await digest(params);
  // Challenge failure happens BEFORE dispatch: never create an uncertain command record if challenge fails.
  const challenge = await request('commands.challenge', { method, paramsDigest, commandId });
  const transcript = { domain: 'cere.mobile.action.v1', desktopId: identity.desktopId, deviceId: identity.deviceId, keyVersion: 1, scopeVersion: welcome.scopeVersion, epoch: welcome.epoch, authSessionId: welcome.authSessionId, challengeId: challenge.challengeId, nonce: challenge.nonce, method, paramsDigest, commandId };
  const signature = await sign(key, transcript);
  const entry = {
    commandId, method,
    targetId: meta.targetId || params?.sessionId || params?.approvalId || method,
    sessionId: meta.sessionId ?? params?.sessionId ?? '',
    scopeVersion: welcome.scopeVersion,
    phase: 'dispatched',
    ...meta,
  };
  state.commands.set(commandId, entry);
  drawConversation();
  drawApprovals();
  try {
    const result = await request(method, params, { commandId, proof: { challengeId: challenge.challengeId, signature } });
    if (method === 'sessions.send') applySendCompletion(entry);
    settleCommand(commandId);
    return result;
  } catch (error) {
    handleCommandOutcomeError(entry, error);
    throw error;
  }
}

function rebuildOrderedSessions() {
  if (state.sessionIds.length) {
    const ordered = [];
    for (const id of state.sessionIds) {
      const item = state.sessionById.get(id);
      if (item) ordered.push(item);
    }
    state.sessions = ordered;
  } else {
    state.sessions = [...state.sessionById.values()];
  }
}

function hasMoreSessions() {
  if (state.sessionIds.length && may('sessions.batch')) {
    return state.sessionIds.some(id => !state.sessionById.has(id) && !state.missingSessionIds.has(id));
  }
  return state.nextSessionOffset !== null && state.nextSessionOffset !== undefined;
}

function mergeMessage(existing, incoming) {
  if (!existing) return incoming;
  const cmp = compareRevision(incoming.revision, existing.revision);
  if (cmp < 0) return existing;
  if (cmp === 0 && !existing.contentTruncated && incoming.contentTruncated) return existing;
  return incoming;
}

function applyMessagesPage(items, before, { preserveOlder = false, prepend = false } = {}) {
  const nextMap = new Map();
  if (prepend) {
    for (const item of items) nextMap.set(item.id, mergeMessage(state.messages.get(item.id), item));
    for (const [id, item] of state.messages) {
      if (!nextMap.has(id)) nextMap.set(id, item);
    }
    state.messages = nextMap;
    state.before = before ?? null;
    return;
  }
  if (preserveOlder && state.messages.size && items.length) {
    const firstFreshId = items[0].id;
    const currentEntries = [...state.messages.values()];
    const boundary = currentEntries.findIndex(item => item.id === firstFreshId);
    if (boundary > 0) {
      for (let i = 0; i < boundary; i++) nextMap.set(currentEntries[i].id, currentEntries[i]);
    }
    const freshIds = new Set(items.map(item => item.id));
    for (const item of items) nextMap.set(item.id, mergeMessage(state.messages.get(item.id), item));
    const latestFreshTime = items[items.length - 1]?.time ?? 0;
    for (const item of currentEntries) {
      if (!freshIds.has(item.id) && !nextMap.has(item.id) && (item.time || 0) >= latestFreshTime) {
        nextMap.set(item.id, item);
      }
    }
    state.messages = nextMap;
    // Preserve older boundary only if older rows actually overlapped and survived; otherwise take fresh boundary.
    if (!(boundary > 0 && state.before !== undefined)) state.before = before ?? null;
    return;
  }
  for (const item of items) nextMap.set(item.id, mergeMessage(state.messages.get(item.id), item));
  state.messages = nextMap;
  state.before = before ?? null;
}

async function sync(expectedGen = state.transportGen) {
  const requestedSession = state.selected;
  const requestedSelGen = state.selectionGen;
  const snapshot = await request('sync.open', requestedSession ? { selectedSessionId: requestedSession } : {});
  if (expectedGen !== state.transportGen) return;

  const prevEpoch = state.cacheEpoch;
  const nextEpoch = String(snapshot.cacheEpoch || '');
  const epochChanged = !!(prevEpoch && nextEpoch && prevEpoch !== nextEpoch);
  state.cacheEpoch = nextEpoch;

  const incomingIds = Array.isArray(snapshot.sessionIds) ? snapshot.sessionIds : (snapshot.sessions || []).map(s => s.id);
  const authorized = new Set(incomingIds);
  state.sessionIds = incomingIds;
  state.missingSessionIds.clear();
  for (const id of [...state.sessionById.keys()]) {
    if (!authorized.has(id)) state.sessionById.delete(id);
  }
  for (const session of snapshot.sessions || []) {
    if (authorized.has(session.id)) state.sessionById.set(session.id, session);
  }
  state.nextSessionOffset = snapshot.nextSessionOffset ?? null;
  rebuildOrderedSessions();
  state.total = incomingIds.length;

  // Drop editors and notices for unauthorized sessions immediately.
  if (state.identity?.deviceId) {
    const prefix = `${state.identity.deviceId}:`;
    for (const key of [...state.editors.keys()]) {
      if (key.startsWith(prefix) && !authorized.has(key.slice(prefix.length))) state.editors.delete(key);
    }
  }
  for (const key of [...state.notices.keys()]) {
    if (key && !authorized.has(key)) state.notices.delete(key);
  }

  state.approvals = snapshot.approvals || [];
  state.access = snapshot.permissions;
  state.projects = snapshot.projects || [];
  state.providers = snapshot.providers || {};
  show('pair', false); show('compare', false); show('workspace', true); show('showAccess', true);
  if ($('workspace') && !$('workspace').dataset.view) $('workspace').dataset.view = 'list';

  if (state.selected && !authorized.has(state.selected)) {
    choose('');
  } else if (state.selected && state.selected === requestedSession && state.selectionGen === requestedSelGen) {
    if (epochChanged) {
      state.messages.clear();
      state.messageNodes.clear();
      $('messages').replaceChildren();
      state.before = null;
    }
    const bottom = atBottom();
    applyMessagesPage(snapshot.messages || [], snapshot.messagesBefore ?? null, { preserveOlder: !epochChanged });
    drawMessages(bottom);
  }
  drawSessions();
  drawApprovals();
  drawConversation();
  drawCommandBanner();
}

let pendingSync;
async function event_(frame, expectedGen = state.transportGen) {
  if (expectedGen !== state.transportGen) return;
  if (frame.name === 'message.upsert') {
    if (frame.data?.sessionId === state.selected) {
      const bottom = atBottom();
      const merged = mergeMessage(state.messages.get(frame.data.id), frame.data);
      state.messages.set(frame.data.id, merged);
      scheduleDrawMessages(bottom);
    }
  } else if (frame.name === 'device.revoked') {
    await forgotten('The desktop removed this browser.');
  } else if (frame.name === 'remote.disabled') {
    say('Remote access was switched off on the desktop.');
  } else {
    clearPendingSyncTimer();
    pendingSync = setTimeout(() => {
      pendingSync = undefined;
      if (expectedGen === state.transportGen && state.welcome) {
        sync(expectedGen).catch(error => say(error.message));
      }
    }, 300);
  }
}

const providerName = session => state.providers?.[session.provider]?.traits?.label || session.provider;
const current = () => state.sessions.find(session => session.id === state.selected) || state.sessionById.get(state.selected);
const working = session => !!session && ['starting', 'working', 'waiting', 'stopping'].includes(session.status);

function formatQuotaWait(wait) {
  if (!wait || typeof wait !== 'object') return '';
  if (wait.state === 'checking') return 'Paused at usage limit · Checking whether the provider is ready…';
  if (wait.state === 'resuming') return 'Resuming automatically after usage limit…';
  const due = typeof wait.dueAt === 'number' && Number.isFinite(wait.dueAt)
    ? new Date(wait.dueAt).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' })
    : '';
  const suffix = wait.estimated ? ' (estimated)' : '';
  return due
    ? `Paused at usage limit · PAL will resume automatically at ${due}${suffix}.`
    : `Paused at usage limit · Waiting to resume automatically${suffix}.`;
}

function drawSessions() {
  const list = $('sessions'), wanted = ($('filter')?.value || '').trim().toLowerCase();
  list.replaceChildren();
  for (const session of state.sessions.filter(item => !wanted || `${item.title} ${item.provider} ${providerName(item)}`.toLowerCase().includes(wanted))) {
    const button = element('button'), row = element('li'); button.type = 'button'; button.setAttribute('aria-current', String(session.id === state.selected));
    const sub = [
      providerName(session),
      working(session) ? session.status : session.quotaWait ? 'waiting for limit' : '',
      state.approvals.some(item => item.sessionId === session.id) ? 'asks for something' : '',
    ].filter(Boolean).join(' · ');
    button.append(element('b', session.title || 'Conversation'), element('span', sub));
    button.onclick = () => choose(session.id);
    row.append(button);
    list.append(row);
  }
  if (!list.children.length) list.append(element('li', wanted ? 'No conversation matches.' : 'No conversation in the projects this browser may see.', 'muted'));
  show('more', hasMoreSessions());
}

async function choose(id) {
  const transportGen = state.transportGen;
  const selectionGen = ++state.selectionGen;
  cancelScheduledFrame();
  state.selected = id;
  state.messages = new Map();
  state.messageNodes.clear();
  state.before = null;
  if ($('messages')) $('messages').replaceChildren();
  show('earlier', false);
  if ($('workspace')) $('workspace').dataset.view = id ? 'conversation' : 'list';

  // Restore ONLY this pairing + session's isolated editor text.
  const editor = id ? getEditor(id) : null;
  if ($('text')) $('text').value = editor ? editor.text : '';

  drawSessions();
  drawConversation();
  drawCommandBanner();
  renderNoticeForSelected();

  if (!id) {
    if ($('historyStatus')) { $('historyStatus').textContent = ''; show('historyStatus', false); }
    return;
  }
  if ($('historyStatus')) { $('historyStatus').textContent = 'Loading messages…'; show('historyStatus', true); }
  try {
    const page = await request('sessions.messages', { sessionId: id, limit: 100 });
    if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.selected !== id) return;
    if ($('historyStatus')) { $('historyStatus').textContent = ''; show('historyStatus', false); }
    applyMessagesPage(page.items || [], page.before ?? null);
    drawMessages(true);
    if (may('sessions.read')) mutate('sessions.read', { sessionId: id }).catch(() => {});
    $('main')?.focus({ preventScroll: true });
  } catch (error) {
    if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.selected !== id) return;
    if ($('historyStatus')) { $('historyStatus').textContent = 'Could not load messages.'; show('historyStatus', true); }
    setSessionNotice(id, error.message);
  }
}

const atBottom = () => {
  const list = $('messages');
  if (!list) return true;
  return list.scrollHeight - list.scrollTop - list.clientHeight < 80;
};

function scheduleDrawMessages(follow) {
  state.pendingFrameFollow = state.pendingFrameFollow || follow;
  if (state.pendingFrame !== null) return;
  const run = () => {
    const shouldFollow = state.pendingFrameFollow;
    state.pendingFrame = null;
    state.pendingFrameFollow = false;
    drawMessages(shouldFollow);
  };
  if (typeof requestAnimationFrame === 'function') state.pendingFrame = requestAnimationFrame(run);
  else run();
}

function buildMessageRow(item) {
  const isAutoNote = item.role === 'user' && (item.kind === 'delegation' || item.kind === 'continuation');
  const isDesktopNote = !!item.desktopOnly;
  const mine = item.role === 'user' && !isAutoNote && !isDesktopNote;
  const className = (isDesktopNote || isAutoNote) ? 'note' : mine ? 'mine' : '';
  const row = element('li', undefined, className);
  row.dataset.id = item.id;
  row.dataset.rev = String(item.revision ?? '0');
  row.dataset.truncated = item.contentTruncated ? '1' : '0';
  row.dataset.text = item.text || '';
  updateMessageRowContent(row, item, { isAutoNote, isDesktopNote, mine, className });
  return row;
}

function updateMessageRowContent(row, item, info) {
  const isAutoNote = info ? info.isAutoNote : (item.role === 'user' && (item.kind === 'delegation' || item.kind === 'continuation'));
  const isDesktopNote = info ? info.isDesktopNote : !!item.desktopOnly;
  const mine = info ? info.mine : (item.role === 'user' && !isAutoNote && !isDesktopNote);
  row.className = (isDesktopNote || isAutoNote) ? 'note' : mine ? 'mine' : '';
  row.dataset.rev = String(item.revision ?? '0');
  row.dataset.truncated = item.contentTruncated ? '1' : '0';
  row.dataset.text = item.text || '';

  const timeText = item.time ? new Date(item.time).toLocaleString([], { dateStyle: 'medium', timeStyle: 'short' }) : '';
  const whoText = isAutoNote
    ? (item.kind === 'continuation' ? `PAL · Automatic continuation${timeText ? ' · ' + timeText : ''}` : `PAL · Delegated update${timeText ? ' · ' + timeText : ''}`)
    : !isDesktopNote
      ? `${mine ? 'You' : (state.identity?.desktop || 'PAL')}${timeText ? ' · ' + timeText : ''}`
      : '';

  const children = row.children || [];
  let whoNode = children.find?.(c => c.className === 'who') || null;
  let bodyNode = children.find?.(c => c.className === 'body') || null;
  let expandBtn = children.find?.(c => c.dataset?.role === 'expand') || null;

  if (whoText) {
    if (!whoNode) {
      whoNode = element('span', whoText, 'who');
      if (bodyNode && typeof row.insertBefore === 'function') row.insertBefore(whoNode, bodyNode);
      else row.append(whoNode);
    } else if (whoNode.textContent !== whoText) {
      whoNode.textContent = whoText;
    }
  } else if (whoNode && typeof whoNode.remove === 'function') {
    whoNode.remove();
  }

  if (!bodyNode) {
    bodyNode = element('span', item.text || '', 'body');
    row.append(bodyNode);
  } else if (bodyNode.textContent !== (item.text || '')) {
    bodyNode.textContent = item.text || '';
  }

  if (item.contentTruncated && item.textParts) {
    if (!expandBtn) {
      expandBtn = element('button', 'Show the whole message', 'quiet');
      expandBtn.type = 'button';
      expandBtn.dataset.role = 'expand';
      row.append(expandBtn);
    }
    expandBtn.onclick = () => { void expandMessage(item.id, expandBtn); };
  } else if (expandBtn && typeof expandBtn.remove === 'function') {
    expandBtn.remove();
  }
}

async function expandMessage(messageId, button) {
  const currentItem = state.messages.get(messageId);
  if (!currentItem || !currentItem.contentTruncated || !currentItem.textParts) return;
  const transportGen = state.transportGen;
  const selectionGen = state.selectionGen;
  const epoch = state.cacheEpoch;
  const sessionId = currentItem.sessionId;
  const targetRev = currentItem.revision;
  const expectedCount = currentItem.textParts.count;
  button.disabled = true;
  try {
    let text = '';
    for (let part = 0; part < expectedCount; part++) {
      const res = await request('sessions.messagePart', { sessionId, messageId, revision: targetRev, part });
      if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.cacheEpoch !== epoch || state.selected !== sessionId) return;
      if (!res || res.messageId !== messageId || String(res.revision) !== String(targetRev) || res.part !== part || res.count !== expectedCount || typeof res.content !== 'string') {
        throw new Error('Message changed while loading the full text.');
      }
      text += res.content;
    }
    if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.cacheEpoch !== epoch || state.selected !== sessionId) return;
    const latest = state.messages.get(messageId);
    if (!latest || compareRevision(latest.revision, targetRev) !== 0) return;
    state.messages.set(messageId, { ...latest, text, contentTruncated: false });
    drawMessages(false);
  } catch (error) {
    if (transportGen === state.transportGen && selectionGen === state.selectionGen && state.selected === sessionId) {
      setSessionNotice(sessionId, error.message);
      button.disabled = false;
    }
  }
}

function drawMessages(follow, { anchorBefore = null } = {}) {
  const list = $('messages');
  if (!list) return;
  const activeEl = typeof document !== 'undefined' ? document.activeElement : null;
  const hadFocusInsideList = !!(activeEl && typeof list.contains === 'function' && list.contains(activeEl));

  // Capture explicit first visible row anchor when prepending earlier history.
  let anchorNode = anchorBefore?.node || null;
  let anchorOffset = anchorBefore?.offset ?? 0;

  const desiredIds = new Set(state.messages.keys());
  for (const [id, node] of [...state.messageNodes.entries()]) {
    if (!desiredIds.has(id)) {
      if (typeof node.remove === 'function') node.remove();
      state.messageNodes.delete(id);
    }
  }

  const orderedItems = [...state.messages.values()];
  const supportsInsertBefore = typeof list.insertBefore === 'function';
  if (!supportsInsertBefore) {
    // Minimal VM DOM fallback where only replaceChildren/append exist.
    list.replaceChildren();
    state.messageNodes.clear();
    for (const item of orderedItems) {
      const node = buildMessageRow(item);
      state.messageNodes.set(item.id, node);
      list.append(node);
    }
  } else {
    let cursor = list.firstChild || null;
    for (const item of orderedItems) {
      let node = state.messageNodes.get(item.id);
      if (!node) {
        node = buildMessageRow(item);
        state.messageNodes.set(item.id, node);
      } else if (
        node.dataset.rev !== String(item.revision ?? '0') ||
        node.dataset.truncated !== (item.contentTruncated ? '1' : '0') ||
        node.dataset.text !== (item.text || '')
      ) {
        updateMessageRowContent(node, item);
      }
      if (node !== cursor) {
        list.insertBefore(node, cursor);
      } else {
        cursor = cursor.nextSibling;
      }
    }
    while (cursor) {
      const next = cursor.nextSibling;
      if (typeof cursor.remove === 'function') cursor.remove();
      cursor = next;
    }
  }

  if (anchorNode && typeof anchorNode.offsetTop === 'number' && anchorNode.parentNode === list) {
    list.scrollTop = Math.max(0, anchorNode.offsetTop + anchorOffset);
  } else if (follow) {
    list.scrollTop = list.scrollHeight;
  }

  if (hadFocusInsideList && typeof list.contains === 'function' && !list.contains(document.activeElement)) {
    const fallback = list.querySelector?.('button') || $('main');
    fallback?.focus?.({ preventScroll: true });
  }
  show('earlier', !!state.before);
}

function captureFirstVisibleAnchor() {
  const list = $('messages');
  if (!list || !list.children || !list.children.length) return null;
  for (const child of list.children) {
    if (typeof child.offsetTop === 'number' && typeof child.offsetHeight === 'number') {
      if (child.offsetTop + child.offsetHeight > list.scrollTop) {
        return { node: child, offset: list.scrollTop - child.offsetTop };
      }
    }
  }
  return null;
}

function drawConversation() {
  const session = current();
  $('title').textContent = session ? session.title || 'Conversation' : 'Choose a conversation';
  const wait = session?.quotaWait || null;
  const statusTag = working(session) ? session.status : wait ? `paused (${wait.state || 'waiting'})` : '';
  $('about').textContent = session ? [providerName(session), session.model, statusTag].filter(Boolean).join(' · ') : '';
  show('back', !!session);
  const stopPending = !!session && hasPendingCommand('sessions.stop', session.id);
  show('stop', !!session && working(session) && may('sessions.stop'));
  $('stop').disabled = session?.status === 'stopping' || stopPending;

  if (wait) {
    const waitLine = formatQuotaWait(wait);
    show('quotaWait', true);
    if ($('quotaWaitText')) $('quotaWaitText').textContent = waitLine;
    const canCancelWait = wait.state !== 'checking' && may('sessions.stop');
    show('cancelWait', canCancelWait);
    if ($('cancelWait')) $('cancelWait').disabled = stopPending || session?.status === 'stopping';
    announce(waitLine);
  } else {
    show('quotaWait', false);
    if (session && session.status === 'idle') announce(`${session.title || 'Conversation'} ready.`);
    else if (session && session.status === 'error') announce('The turn failed.');
  }

  const sendAllowed = !!session && may('sessions.send') && session.canSend === true;
  show('composer', sendAllowed);
  const sendPending = !!session && hasPendingCommand('sessions.send', session.id);
  $('send').disabled = !sendAllowed || sendPending || (!!session && working(session) && !session.canQueue);
  show('readonly', !!session && !sendAllowed);
  $('readonly').textContent = !session || sendAllowed ? '' : may('sessions.send') ? 'Continue this conversation on the desktop.' : 'This browser reads; it does not send.';
  if (!session) {
    state.messageNodes.clear();
    $('messages').replaceChildren();
  }
  renderNoticeForSelected();
}

function drawApprovals() {
  const list = $('approvalList'), waiting = state.approvals;
  list.replaceChildren();
  show('showApprovals', waiting.length > 0);
  $('showApprovals').textContent = waiting.length === 1 ? '1 request' : `${waiting.length} requests`;
  for (const item of waiting) {
    const box = element('section', undefined, 'request'), row = element('div', undefined, 'row'), problem_ = element('p', undefined, 'problem'); problem_.hidden = true;
    box.append(element('h3', item.title), element('p', state.sessions.find(session => session.id === item.sessionId)?.title || '', 'muted'), element('pre', item.detail + (Object.keys(item.fields || {}).length ? '\n\n' + Object.entries(item.fields).map(([key, value]) => `${key}: ${typeof value === 'string' ? value : JSON.stringify(value)}`).join('\n') : '')));
    const inFlight = hasPendingCommand('approvals.answer', item.id);
    const answer = async (choice, button) => {
      if (hasPendingCommand('approvals.answer', item.id)) return;
      button.disabled = true;
      const params = { approvalId: item.id, revision: item.revision, digest: item.digest, choice };
      const meta = { targetId: item.id, sessionId: item.sessionId };
      try {
        await (choice === 'allow' ? signed('approvals.answer', params, state.identity.action, meta) : mutate('approvals.answer', params, meta));
        state.approvals = state.approvals.filter(other => other.id !== item.id);
        drawApprovals();
        if (!state.approvals.length) closeDialog('approvals');
      } catch (error) {
        problem_.textContent = error.message;
        problem_.hidden = false;
        button.disabled = hasPendingCommand('approvals.answer', item.id);
      }
    };
    if (item.choices?.includes('deny') !== false) {
      const deny = element('button', 'Deny'); deny.type = 'button'; deny.disabled = inFlight;
      deny.onclick = () => answer('deny', deny);
      row.append(deny);
    }
    if (item.canAnswer && item.choices?.includes('allow') && !item.questions?.length && state.welcome?.role === 'limited') {
      const allow = element('button', 'Allow', 'primary'); allow.type = 'button'; allow.disabled = inFlight;
      allow.onclick = async () => { if (await ask('Allow this?', item.title, 'Allow')) answer('allow', allow); };
      row.append(allow);
    } else {
      row.append(element('span', 'Allow it on the desktop or a paired phone.', 'muted'));
    }
    box.append(row, problem_);
    list.append(box);
  }
  if (!waiting.length) list.append(element('p', 'Nothing is waiting.', 'muted'));
}

function ask(title, body, yes) {
  if (state.askCancel) { const cancel = state.askCancel; state.askCancel = null; cancel(); }
  $('confirmTitle').textContent = title;
  $('confirmBody').textContent = body;
  $('confirmYes').textContent = yes;
  $('confirm').showModal();
  $('confirmNo').focus();
  return new Promise(done => {
    let settled = false;
    const end = value => {
      if (settled) return;
      settled = true;
      state.askCancel = null;
      closeDialog('confirm');
      done(value);
    };
    state.askCancel = () => end(false);
    $('confirmYes').onclick = () => end(true);
    $('confirmNo').onclick = () => end(false);
    $('confirm').oncancel = () => end(false);
  });
}

async function forgotten(reason, { remoteStatus = null } = {}) {
  // Synchronously invalidate all transport, pending requests, commands, dialogs and private DOM BEFORE async storage deletion.
  state.wanted = false;
  state.pairAttempt++;
  state.transportGen++;
  clearRetryTimer();
  const socket = state.socket;
  state.socket = undefined;
  state.welcome = undefined;
  state.lastScopeVersion = undefined;
  state.scopeRestricted = false;
  state.operations = new Set();
  state.identity = undefined;
  state.commands.clear();
  state.statusInFlight.clear();
  failAllPending('This browser is no longer paired.');
  clearPrivateViews();
  show('showAccess', false);
  if (socket) { try { socket.close(); } catch {} }

  let localDeleted = true;
  try { await dropIdentity(); } catch { localDeleted = false; }

  let message = reason || '';
  if (remoteStatus === 'ok' && localDeleted) {
    message = message || 'This browser was forgotten locally and removed from the desktop.';
  } else if (remoteStatus === 'ok' && !localDeleted) {
    message = 'The desktop removed this browser, but local browser storage could not be cleared. Clear site data in your browser settings.';
  } else if (remoteStatus === 'failed' && localDeleted) {
    message = 'Local browser keys were removed, but the desktop could not be notified remotely. Remove this browser on the desktop too.';
  } else if (remoteStatus === 'failed' && !localDeleted) {
    message = 'Could not notify the desktop remotely and could not clear local browser storage. Remove this browser on the desktop and clear site data.';
  } else if (!localDeleted) {
    message = `${message ? message + ' ' : ''}Local browser storage could not be cleared; clear site data in your browser settings.`;
  }
  begin(message);
  return { localDeleted, remoteStatus };
}

function begin(reason) {
  say('Not paired');
  show('compare', false);
  show('pair', true);
  problem('pairError', reason || '');
  $('name').value ||= /Firefox/.test(navigator.userAgent) ? 'Firefox' : /Edg\//.test(navigator.userAgent) ? 'Edge' : /Chrome/.test(navigator.userAgent) ? 'Chrome' : /Safari/.test(navigator.userAgent) ? 'Safari' : 'Browser';
  $('code')?.focus();
}

$('pairForm').onsubmit = async event => {
  event.preventDefault(); problem('pairError', ''); $('pairSubmit').disabled = true;
  try {
    await dropIdentity().catch(() => {});
    state.identity = await pair($('code').value, $('name').value.trim());
    $('code').value = '';
    state.retry = 0;
    await open();
  } catch (error) {
    show('compare', false);
    begin(error.message);
  } finally {
    $('pairSubmit').disabled = false;
  }
};
$('pairCancel').onclick = () => {
  state.pairAttempt++;
  const pairingSocket = state.pairing;
  state.pairing = undefined;
  if (pairingSocket) { try { pairingSocket.close(); } catch {} }
};
$('filter').oninput = drawSessions;
$('back').onclick = () => { $('workspace').dataset.view = 'list'; };

$('more').onclick = async () => {
  const transportGen = state.transportGen;
  $('more').disabled = true;
  try {
    if (state.sessionIds.length && may('sessions.batch')) {
      const batchIds = state.sessionIds.filter(id => !state.sessionById.has(id) && !state.missingSessionIds.has(id)).slice(0, 50);
      if (!batchIds.length) { show('more', false); return; }
      const batchSet = new Set(batchIds);
      const page = await request('sessions.batch', { sessionIds: batchIds });
      if (transportGen !== state.transportGen) return;
      let progressed = 0;
      for (const item of page.items || []) {
        if (batchSet.has(item.id)) {
          state.sessionById.set(item.id, item);
          progressed++;
        }
      }
      for (const id of page.missing || []) {
        if (batchSet.has(id)) {
          state.missingSessionIds.add(id);
          progressed++;
        }
      }
      state.sessionIds = state.sessionIds.filter(id => !state.missingSessionIds.has(id));
      state.total = state.sessionIds.length;
      if (progressed === 0) {
        // Explicit no-progress stop to avoid spinning forever.
        for (const id of batchIds) state.missingSessionIds.add(id);
        say('Some older conversations could not be loaded.');
      }
      rebuildOrderedSessions();
      drawSessions();
    } else {
      const offset = state.nextSessionOffset;
      if (offset === null || offset === undefined) { show('more', false); return; }
      const page = await request('sessions.list', { offset });
      if (transportGen !== state.transportGen) return;
      let added = 0;
      for (const item of page.items || []) {
        if (!state.sessionById.has(item.id)) added++;
        state.sessionById.set(item.id, item);
        if (state.sessionIds.length && !state.sessionIds.includes(item.id)) state.sessionIds.push(item.id);
      }
      const next = page.nextOffset ?? null;
      if (next !== null && (next <= offset || added === 0)) {
        state.nextSessionOffset = null;
        say('Could not load further conversations from this desktop.');
      } else {
        state.nextSessionOffset = next;
      }
      if (typeof page.total === 'number') state.total = page.total;
      rebuildOrderedSessions();
      drawSessions();
    }
  } catch (error) {
    if (transportGen === state.transportGen) say(error.message);
  } finally {
    $('more').disabled = false;
  }
};

$('earlier').onclick = async () => {
  const id = state.selected;
  const before = state.before;
  const transportGen = state.transportGen;
  const selectionGen = state.selectionGen;
  if (!id || !before) return;
  $('earlier').disabled = true;
  try {
    const page = await request('sessions.messages', { sessionId: id, before, limit: 100 });
    if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.selected !== id) return;
    const anchorBefore = captureFirstVisibleAnchor();
    applyMessagesPage(page.items || [], page.before ?? null, { prepend: true });
    drawMessages(false, { anchorBefore });
  } catch (error) {
    if (transportGen === state.transportGen && selectionGen === state.selectionGen && state.selected === id) {
      setSessionNotice(id, error.message);
    }
  } finally {
    $('earlier').disabled = false;
  }
};

async function stopSelectedSession() {
  const id = state.selected;
  if (!id || !may('sessions.stop') || hasPendingCommand('sessions.stop', id)) return;
  try {
    await mutate('sessions.stop', { sessionId: id }, { targetId: id, sessionId: id });
    await sync(state.transportGen).catch(() => {});
  } catch (error) {
    setSessionNotice(id, error.message);
  }
}
$('stop').onclick = () => { void stopSelectedSession(); };
if ($('cancelWait')) $('cancelWait').onclick = () => { void stopSelectedSession(); };

$('text').oninput = () => {
  const editor = getEditor(state.selected);
  if (!editor) return;
  editor.text = $('text').value;
  editor.generation++;
  setSessionNotice(state.selected, '');
};

$('composer').onsubmit = async event => {
  event.preventDefault();
  const session = current();
  const sessionId = session?.id || '';
  const editor = getEditor(sessionId);
  const text = $('text').value;
  if (!session || !editor || !text.trim()) return;
  if (editor.text !== text) { editor.text = text; editor.generation++; }
  if (!may('sessions.send') || session.canSend !== true || hasPendingCommand('sessions.send', sessionId)) return;

  const transportGen = state.transportGen;
  const selectionGen = state.selectionGen;
  const capturedKey = editorKey(sessionId);
  const capturedGeneration = editor.generation;

  $('send').disabled = true;
  setSessionNotice(sessionId, '');
  try {
    const fresh = await request('sessions.get', { sessionId });
    if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.selected !== sessionId) return;
    if (editor.generation !== capturedGeneration || $('text').value !== text) {
      setSessionNotice(sessionId, 'Your draft changed before sending. Review and press Send again.');
      return;
    }
    if (!may('sessions.send') || fresh.canSend !== true) {
      setSessionNotice(sessionId, 'This conversation can no longer be sent from this browser.');
      return;
    }
    if (fresh.draftIncluded === false || (fresh.draftAttachmentCount || 0) > 0 || (fresh.draftAttachments?.length || 0) > 0) {
      setSessionNotice(sessionId, 'This conversation has a desktop draft with attachments or excluded content. Review and send it from the desktop or PAL Mobile.');
      return;
    }

    const remoteDraft = fresh.draft || '';
    const remoteDraftRev = fresh.draftRevision || '0';
    const remoteConfigRev = fresh.configRevision || '0';
    const remoteRouteRev = fresh.routeRevision || '';
    const draftDiffers = remoteDraft.length > 0 && remoteDraft !== text;
    const baselineChanged = (editor.reviewedDraftRevision !== undefined && editor.reviewedDraftRevision !== remoteDraftRev) ||
      (editor.reviewedConfigRevision !== undefined && editor.reviewedConfigRevision !== remoteConfigRev) ||
      (editor.reviewedRouteRevision !== undefined && editor.reviewedRouteRevision !== remoteRouteRev);

    if (draftDiffers || baselineChanged) {
      const details = [];
      if (draftDiffers) {
        details.push(`Desktop draft:\n${remoteDraft}\n\nYour browser message:\n${text}`);
      }
      if (baselineChanged) {
        details.push('The conversation draft, route or configuration changed on the desktop since you last reviewed it.');
      }
      details.push('Sending replaces the desktop draft with your browser message.');
      const confirmed = await ask('Review desktop changes before sending', details.join('\n\n'), 'Send browser message');
      if (!confirmed) return;
      if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.selected !== sessionId) return;
      if (editor.generation !== capturedGeneration || $('text').value !== text || !may('sessions.send') || !state.welcome) {
        setSessionNotice(sessionId, 'Your message or connection changed during review. Press Send again.');
        return;
      }
    }
    editor.reviewedDraft = remoteDraft;
    editor.reviewedDraftRevision = remoteDraftRev;
    editor.reviewedConfigRevision = remoteConfigRev;
    editor.reviewedRouteRevision = remoteRouteRev;

    const pauses = fresh.workbenchTakeover === 'acknowledge' ? (fresh.workbenchFamilies || []) : [];
    if (pauses.length) {
      const ok = await ask('Continue here?', `This conversation uses ${pauses.join(', ')} on the desktop. Sending from this browser pauses them until the desktop continues it.`, 'Continue here');
      if (!ok) return;
      if (transportGen !== state.transportGen || selectionGen !== state.selectionGen || state.selected !== sessionId) return;
      if (editor.generation !== capturedGeneration || $('text').value !== text || !may('sessions.send') || !state.welcome) {
        setSessionNotice(sessionId, 'Your message or connection changed during review. Press Send again.');
        return;
      }
    }

    const params = {
      sessionId,
      text,
      expectedDraftRevision: remoteDraftRev,
      expectedConfigRevision: remoteConfigRev,
      ...(remoteRouteRev ? { expectedRouteRevision: remoteRouteRev } : {}),
      ...(pauses.length ? { workbenchAcknowledged: pauses } : {}),
    };
    await signed('sessions.send', params, state.identity.connection, {
      targetId: sessionId,
      sessionId,
      editorKey: capturedKey,
      editorGeneration: capturedGeneration,
    });
  } catch (error) {
    if (transportGen === state.transportGen) {
      setSessionNotice(sessionId, error.message);
    }
  } finally {
    drawConversation();
  }
};

$('text').onkeydown = event => { if (event.key === 'Enter' && (event.ctrlKey || event.metaKey)) { event.preventDefault(); $('composer').requestSubmit(); } };
$('showApprovals').onclick = () => { drawApprovals(); $('approvals').showModal(); };
$('showAccess').onclick = async () => {
  const transportGen = state.transportGen;
  const list = $('accessList'); list.replaceChildren(); problem('accessProblem', ''); $('access').showModal();
  const row = (name, value) => list.append(element('dt', name), element('dd', value));
  row('Desktop', state.identity?.desktop || ''); row('Name', state.identity?.name || '');
  try {
    const self = await request('devices.self');
    if (transportGen !== state.transportGen) return;
    row('Access', self.role === 'observer' ? 'Reads; can Stop and Deny' : 'Reads and sends');
    row('Projects', (state.projects || []).map(project => project.name).join(', ') || 'None');
    row('Until', new Date(self.expiresAt).toLocaleDateString([], { dateStyle: 'long' }));
  } catch (error) {
    if (transportGen === state.transportGen) problem('accessProblem', error.message);
  }
};
$('forget').onclick = async () => {
  closeDialog('access');
  if (!await ask('Forget this browser?', 'Its keys are deleted here and the desktop stops accepting it. Pair it again to come back.', 'Forget')) return;
  let remoteStatus = 'failed';
  if (state.welcome && may('devices.selfRevoke')) {
    try { await mutate('devices.selfRevoke', {}); remoteStatus = 'ok'; } catch { remoteStatus = 'failed'; }
  }
  await forgotten('', { remoteStatus });
};
for (const button of document.querySelectorAll('[data-close]')) button.onclick = () => closeDialog(button.dataset.close);
addEventListener('online', () => {
  if (state.wanted && !state.socket) {
    clearRetryTimer();
    state.retry = 0;
    open();
  }
});

if (!globalThis.crypto?.subtle || !globalThis.indexedDB) {
  say('This browser cannot keep a key safely.');
  show('pair', true);
  problem('pairError', 'Open this page over https, or at 127.0.0.1 on the desktop itself.');
  show('pairForm', false);
} else {
  loadIdentity().then(
    identity => { state.identity = identity; if (identity) open(); else begin(''); },
    () => begin('This browser does not let the page keep its keys. Allow storage for this address, and do not use a private window.'),
  );
}
