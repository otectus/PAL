// A08: the browser companion — who may reach it, what a paired browser may do, and how it ends.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createHmac, generateKeyPairSync, randomBytes, randomUUID, sign, webcrypto, X509Certificate } from 'node:crypto';
import { mkdir, mkdtemp, readFile, rm } from 'node:fs/promises';
import { request as httpRequest } from 'node:http';
import { request as httpsRequest } from 'node:https';
import net from 'node:net';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { WebSocket } from 'ws';
import { Core } from '../broker/core.ts';
import { Store } from '../broker/store.ts';
import { MobileGateway } from '../broker/remote/server.ts';
import { browserCaps, browserLimits, browserMethods, pairingCode } from '../broker/remote/browser.ts';
import { canonical, digest, parsePairing, pairingUri, verified } from '../broker/remote/crypto.ts';
import { methods } from '../broker/remote/schemas.ts';
// The page's own code, as the browser runs it.
// @ts-expect-error plain JavaScript served to browsers
import * as page from '../broker/remote/browser/protocol.js';

const keypair = () => generateKeyPairSync('ec', { namedCurve: 'prime256v1' });
const pub = (pair: ReturnType<typeof keypair>) => pair.publicKey.export({ type: 'spki', format: 'der' }).toString('base64url');
const proof = (pair: ReturnType<typeof keypair>, value: unknown) => sign('sha256', Buffer.from(canonical(value)), pair.privateKey).toString('base64url');
const free = async () => { const server = net.createServer(); await new Promise<void>(done => server.listen(0, '127.0.0.1', done)); const { port } = server.address() as net.AddressInfo; await new Promise<void>(done => server.close(() => done())); return port; };
const until = async (what: () => boolean | Promise<boolean>) => { for (let i = 0; i < 200; i++) { if (await what()) return; await new Promise(done => setTimeout(done, 20)); } assert.fail('Timed out'); };

async function fixture(t: any) {
  const base = await mkdtemp(join(tmpdir(), 'pal-browser-')), project = join(base, 'project'), other = join(base, 'other'); await mkdir(project); await mkdir(other);
  let sends = 0; const hooks = new Map<string, any>();
  const core = new Core(new Store(join(base, 'state')), (session: any, h: any) => { hooks.set(session.id, h); return { async send(_t: string, _i: any, o: any) { sends++; h.policy?.(true); o?.beforeAccept?.(); o?.onDispatched?.(); o?.onAccepted?.(); }, async interrupt() {}, async close() {} } as any; });
  const gateway = new MobileGateway(core), port = await free();
  t.after(async () => { await gateway.close(); await core.close(); await rm(base, { recursive: true, force: true }); });
  core.capabilities.codex = { available: true, remoteRestricted: true } as any;
  const session = await core.create({ provider: 'codex', cwd: project, trusted: true, title: 'In scope' }), hidden = await core.create({ provider: 'codex', cwd: other, trusted: true, title: 'Not in scope' });
  const origin = `http://127.0.0.1:${port}`, local = (method: string, params: any = {}) => gateway.local(method, params) as Promise<any>;
  const on = (extra: any = {}) => local('remote.browserConfigure', { enabled: true, port, ...extra });
  return { base, project, other, core, gateway, port, origin, session, hidden, hooks, local, on, sends: () => sends };
}
type F = Awaited<ReturnType<typeof fixture>>;
// A connection of its own for every request: one kept from before the listener restarted would be refused.
const get = (port: number, path: string, headers: Record<string, string> = {}, method = 'GET') => new Promise<{ status: number; headers: any; body: string }>((done, fail) => { const r = httpRequest({ agent: false, host: '127.0.0.1', port, path, method, headers: { host: `127.0.0.1:${port}`, ...headers }, setHost: false }, response => { let body = ''; response.on('data', part => body += part); response.on('end', () => done({ status: response.statusCode!, headers: response.headers, body })); }); r.on('error', fail); r.end(); });
const socket = (url: string, options: any = {}) => new Promise<WebSocket>((done, fail) => { const ws = new WebSocket(url, 'protocol' in options ? options.protocol : 'cere.mobile.v1', options); ws.once('open', () => done(ws)); ws.once('error', fail); });
class Wire {
  ws: WebSocket; queue: any[] = []; waiting: ((value: any) => void)[] = []; events: any[] = []; closed?: { code: number; reason: string };
  constructor(ws: WebSocket) { this.ws = ws; ws.on('message', bytes => { const frame = JSON.parse(String(bytes)); if (frame.type === 'event') this.events.push(frame); else this.waiting.length ? this.waiting.shift()!(frame) : this.queue.push(frame); }); ws.on('close', (code, reason) => { this.closed = { code, reason: String(reason) }; }); ws.on('error', () => {}); }
  next(): Promise<any> { return this.queue.length ? Promise.resolve(this.queue.shift()) : new Promise((done, fail) => { const timer = setTimeout(() => fail(new Error('No answer')), 4000); this.waiting.push(value => { clearTimeout(timer); done(value); }); }); }
  send(value: any) { this.ws.send(JSON.stringify(value)); return this.next(); }
}
type Keys = { deviceId: string; connection: ReturnType<typeof keypair>; action: ReturnType<typeof keypair> };
/** A browser answering the open offer with a code, as the page does. */
async function answer(f: F, code: string, name = 'Test browser', keys: Keys = { deviceId: randomUUID(), connection: keypair(), action: keypair() }) {
  const wire = new Wire(await socket(`ws://127.0.0.1:${f.port}/browser/v1`, { origin: f.origin })), first = await wire.send({ v: 1, type: 'browser.offer' });
  if (first.type !== 'browser.offer') return { wire, keys, result: first };
  const offer = first.offer, body = { type: 'browser-response', v: 1, desktopId: offer.desktopId, pairingId: offer.pairingId, offerDigest: digest(offer), nonce: offer.nonce, deviceId: keys.deviceId, name, keyVersion: 1, connectionKey: pub(keys.connection), actionKey: pub(keys.action), deviceNonce: randomBytes(32).toString('base64url') };
  const transcript = { domain: 'pal.browser.pair.response.v1', response: body };
  const codeProof = createHmac('sha256', pairingCode(code)).update(canonical({ domain: 'pal.browser.pair.code.v1', offer, response: body })).digest('base64url');
  return { wire, keys, result: await wire.send({ v: 1, type: 'browser.pair', response: { ...body, connectionProof: proof(keys.connection, transcript), actionProof: proof(keys.action, transcript) }, codeProof }) };
}
async function paired(f: F, options: any = {}) {
  await f.on(); const made = await f.local('remote.browserPrepare', { projectPaths: [f.project], ...options }), { wire, keys, result } = await answer(f, made.code);
  assert.equal(result.type, 'pair.received'); const { received } = (f.core.remoteStatus as any).browser.pairing;
  await f.local('remote.browserConfirm', { pairingId: made.pairingId, sas: received.sas, confirmed: true }); assert.equal((await wire.next()).type, 'pair.confirmed');
  return keys;
}
async function signIn(f: F, keys: Keys, url = `ws://127.0.0.1:${f.port}/browser/v1`, options: any = { origin: f.origin }) {
  const wire = new Wire(await socket(url, options)), desktopId = f.gateway.identity.id;
  const hello = { v: 1, type: 'hello', protocolMin: 0, protocolMax: 0, desktopId, deviceId: keys.deviceId, keyVersion: 1, clientNonce: randomBytes(32).toString('base64url'), appVersion: 'test' };
  wire.ws.send(JSON.stringify(hello)); const frame = await Promise.race([wire.next(), until(() => !!wire.closed).then(() => undefined)]); if (!frame) return { wire, welcome: undefined, request: undefined as any, act: undefined as any };
  const { v: _v, type: _type, ...challenge } = frame;
  const welcome = await wire.send({ v: 1, type: 'auth', challengeId: challenge.challengeId, signature: proof(keys.connection, { domain: 'cere.mobile.auth.v1', helloDigest: digest(hello), challenge, desktopId, deviceId: keys.deviceId, keyVersion: 1, epoch: challenge.epoch }) });
  const request = async (method: string, params: any = {}, extra: any = {}) => wire.send({ v: 1, type: 'request', id: randomUUID(), method, params, ...extra });
  const act = async (method: string, params: any, key = keys.action, commandId = randomUUID(), tamper?: (transcript: any) => any) => {
    const challenge = (await request('commands.challenge', { method, paramsDigest: digest(params), commandId })).result; if (!challenge) return { error: { code: 'NO_CHALLENGE' } } as any;
    const transcript = { domain: 'cere.mobile.action.v1', desktopId, deviceId: keys.deviceId, keyVersion: 1, scopeVersion: welcome.scopeVersion, epoch: welcome.epoch, authSessionId: welcome.authSessionId, challengeId: challenge.challengeId, nonce: challenge.nonce, method, paramsDigest: digest(params), commandId };
    return request(method, params, { commandId, proof: { challengeId: challenge.challengeId, signature: proof(key, tamper ? tamper(transcript) : transcript) } });
  };
  return { wire, welcome, request, act };
}

test('A08 the page signs, hashes and reads codes exactly as the desktop does', async () => {
  const value = { b: [1, 'ü "', null, true, { z: 1, a: undefined }], a: { '10': 1, '9': 2, é: 'x' }, n: 1_800_000_000_123 };
  assert.equal(page.canonical(value), canonical(value)); assert.equal(await page.digest(value), digest(value)); assert.equal(page.pairingCode(' o1l-ab c '), pairingCode('O1L-ABC'));
  const keys: any = await webcrypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, true, ['sign', 'verify']), key = page.base64(await webcrypto.subtle.exportKey('spki', keys.publicKey));
  for (let i = 0; i < 40; i++) { const raw = new Uint8Array(await webcrypto.subtle.sign({ name: 'ECDSA', hash: 'SHA-256' }, keys.privateKey, new TextEncoder().encode(page.canonical({ i })))); assert.ok(verified(key, { i }, page.base64(page.derSignature(raw))), 'whatever its leading bytes'); }
});

test('A08 nothing listens until it is chosen and needed, and what is served is one static page with nothing of the desktop in it', async t => {
  const f = await fixture(t); assert.equal(f.gateway.browser.config().enabled, false);
  await assert.rejects(f.local('remote.browserPrepare', { projectPaths: [f.project] }), /Turn on browser access/); await assert.rejects(get(f.port, '/'), /ECONNREFUSED/);
  await f.on(); await assert.rejects(get(f.port, '/'), /ECONNREFUSED/, 'on, and still nothing to answer to');
  const made = await f.local('remote.browserPrepare', { projectPaths: [f.project] }); assert.deepEqual(made.urls, [f.origin, `http://localhost:${f.port}`]); assert.match(made.code, /^[0-9A-HJKMNP-TV-Z]{5}-[0-9A-HJKMNP-TV-Z]{5}$/);
  for (const path of ['/', '/app.js', '/protocol.js', '/style.css', '/words.json']) {
    const answer = await get(f.port, path); assert.equal(answer.status, 200, path);
    assert.match(answer.headers['content-security-policy'], /^default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'/); assert.ok(!/unsafe|https?:|\*/.test(answer.headers['content-security-policy']));
    assert.deepEqual([answer.headers['x-content-type-options'], answer.headers['referrer-policy'], answer.headers['cache-control'], answer.headers['cross-origin-opener-policy'], answer.headers['cross-origin-resource-policy'], answer.headers['x-frame-options'], answer.headers['set-cookie'], answer.headers['access-control-allow-origin']], ['nosniff', 'no-referrer', 'no-store', 'same-origin', 'same-origin', 'DENY', undefined, undefined]);
    for (const secret of [f.gateway.identity.id, f.base, 'In scope', made.code]) assert.ok(!answer.body.includes(secret));
  }
  const html = await readFile(new URL('../broker/remote/browser/index.html', import.meta.url), 'utf8'), script = await readFile(new URL('../broker/remote/browser/app.js', import.meta.url), 'utf8');
  assert.ok(!/<script(?![^>]*src=)|\son\w+=|style=|https?:\/\//i.test(html), 'no inline script, handler or style, and no other site'); assert.ok(!/innerHTML|outerHTML|insertAdjacentHTML|document\.write|eval\(|new Function|localStorage|document\.cookie/.test(script), 'everything is text, and nothing secret is stored where a script can read it');
  for (const path of ['/index.html', '/../core.ts', '/%2e%2e/core.ts', '/app.js?x', '//', '/mobile/v1', '/browser/v1', '/__proto__', '/constructor']) assert.equal((await get(f.port, path)).status, 404, path);
  for (const method of ['POST', 'PUT', 'DELETE', 'OPTIONS']) assert.equal((await get(f.port, '/', {}, method)).status, 405, method);
  for (const host of ['evil.example', `evil.example:${f.port}`, '127.0.0.1', 'localhost', '', `127.0.0.1:${f.port + 1}`]) assert.equal((await get(f.port, '/', { host })).status, 421, `host ${host}`);
  assert.equal((await get(f.port, '/', { host: `localhost:${f.port}` })).status, 200); assert.equal((await get(f.port, '/', { origin: 'https://evil.example' })).status, 421); assert.equal((await get(f.port, '/', { origin: `http://localhost:${f.port}` })).status, 421, 'its own origin and no other name’s');
  await f.local('remote.browserCancel'); await until(async () => get(f.port, '/').then(() => false, () => true));
});

test('A08 a connection is taken only from the page itself, and never through the phone’s endpoint', async t => {
  const f = await fixture(t); await f.on(); await f.local('remote.browserPrepare', { projectPaths: [f.project] }); const url = `ws://127.0.0.1:${f.port}/browser/v1`;
  for (const options of [{}, { origin: 'null' }, { origin: 'https://evil.example' }, { origin: `https://127.0.0.1:${f.port}` }, { origin: `http://127.0.0.1:${f.port + 1}` }, { origin: `http://localhost:${f.port}` }, { origin: f.origin, headers: { host: 'evil.example' } }, { origin: f.origin, protocol: [] }, { origin: f.origin, protocol: 'other' }]) await assert.rejects(socket(url, options), () => true, JSON.stringify(options));
  await assert.rejects(socket(`ws://127.0.0.1:${f.port}/mobile/v1`, { origin: f.origin })); const ok = await socket(url, { origin: f.origin }); ok.terminate();
  // It answers nothing but the pairing, and closes what it does not know.
  for (const frame of [{ v: 1, type: 'request', id: randomUUID(), method: 'sync.open', params: {} }, { v: 1, type: 'pair.response', response: 'cere-pair://v1/abcdefgh' }, { type: 'x' }]) { const wire = new Wire(await socket(url, { origin: f.origin })); wire.ws.send(JSON.stringify(frame)); await until(() => !!wire.closed); assert.equal(wire.closed!.code, 4001); }
  const many: WebSocket[] = []; for (let i = 0; i < browserLimits.peers; i++) many.push(await socket(url, { origin: f.origin })); await assert.rejects(socket(url, { origin: f.origin }), () => true, 'a bounded number'); for (const ws of many) ws.terminate();
});

test('A08 pairing needs the code, the six words and the desktop’s yes; a wrong code, a second answer or time ends it', async t => {
  const f = await fixture(t); await f.on();
  assert.equal((await answer(f, 'AAAAA-AAAAA').catch(() => ({ result: { type: 'refused' } }))).result.type, 'refused', 'nothing is open');
  let made = await f.local('remote.browserPrepare', { projectPaths: [f.project] });
  for (let i = 1; i < browserLimits.attempts; i++) { const { result } = await answer(f, '00000-00000'); assert.deepEqual([result.type, result.reason], ['pair.closed', 'refused']); }
  assert.deepEqual([(await answer(f, '00000-00000')).result.reason, (f.core.remoteStatus as any).browser.pairing], ['expired', undefined], 'five wrong codes end it');
  assert.equal((await f.gateway.registry.devices()).length, 0);
  // Two browsers with the code: neither is chosen.
  made = await f.local('remote.browserPrepare', { projectPaths: [f.project] }); const one = await answer(f, made.code.toLowerCase().replace('-', ' ')); assert.equal(one.result.type, 'pair.received');
  const two = await answer(f, made.code, 'Another'); assert.equal(two.result.type, 'pair.closed'); await until(() => !!one.wire.closed); assert.equal((f.core.remoteStatus as any).browser.pairing, undefined);
  await assert.rejects(f.local('remote.browserConfirm', { pairingId: made.pairingId, sas: 'a b c d e f', confirmed: true }), /No browser has answered/);
  // The words have to match, and the yes has to be for this pairing.
  made = await f.local('remote.browserPrepare', { projectPaths: [f.project] }); await assert.rejects(f.local('remote.browserConfirm', { pairingId: made.pairingId, sas: '', confirmed: true }), /No browser has answered/);
  const third = await answer(f, made.code, 'Laptop'); const { received } = (f.core.remoteStatus as any).browser.pairing; assert.equal(received.name, 'Laptop'); assert.equal(received.sas.split(' ').length, 6);
  await assert.rejects(f.local('remote.browserConfirm', { pairingId: made.pairingId, sas: 'a b c d e f', confirmed: true }), /Compare the six words/); await assert.rejects(f.local('remote.browserConfirm', { pairingId: randomUUID(), sas: received.sas, confirmed: true })); await assert.rejects(f.local('remote.browserConfirm', { pairingId: made.pairingId, sas: received.sas, confirmed: false }));
  await f.local('remote.browserConfirm', { pairingId: made.pairingId, sas: received.sas, confirmed: true }); assert.equal((await third.wire.next()).type, 'pair.confirmed');
  const device = f.gateway.registry.live(third.keys.deviceId)!; assert.deepEqual([device.surface, device.role, device.caps, device.categories, device.scriptIds, device.apiProviders, device.lifetime], ['browser', 'observer', ['chat.read', 'approvals.answer'], [], [], [], undefined]);
  assert.ok(device.expiresAt! - Date.now() <= browserLimits.days * 86400_000 && device.expiresAt! - Date.now() > (browserLimits.days - 1) * 86400_000);
  assert.equal((await answer(f, made.code).catch(() => ({ result: { reason: 'none' } }))).result.reason, 'none', 'a code works once');
  // Time ends it too, and a browser that waits is told.
  made = await f.local('remote.browserPrepare', { projectPaths: [f.project], role: 'limited', caps: ['chat.write'] }); const late = await answer(f, made.code); f.gateway.browser.window!.offer.expiresAt = Date.now() - 1; await f.gateway.browser.refresh(); assert.equal((await late.wire.next()).reason, 'expired');
  await assert.rejects(f.local('remote.browserPrepare', { projectPaths: [f.project], role: 'owner' })); await assert.rejects(f.local('remote.browserPrepare', { projectPaths: [f.project], role: 'limited', caps: ['desktop.control'] })); await assert.rejects(f.local('remote.browserPrepare', { projectPaths: [] }));
});

test('A08 an observer browser reads only its projects, stops and denies, and can do nothing else', async t => {
  const f = await fixture(t), keys = await paired(f), b = await signIn(f, keys);
  assert.equal(b.welcome.role, 'observer'); assert.ok(b.welcome.operations.every((method: string) => browserMethods.has(method))); assert.ok(!b.welcome.operations.includes('sessions.send'));
  const snapshot = (await b.request('sync.open')).result; assert.deepEqual(snapshot.sessions.map((s: any) => s.title), ['In scope']); assert.equal((await b.request('sessions.get', { sessionId: f.hidden.id })).error.code, 'SCOPE_DENIED');
  f.core.store.message({ id: randomUUID(), sessionId: f.session.id, role: 'assistant', text: '<img src=x onerror=alert(1)>', time: 1 } as any); assert.match(JSON.stringify((await b.request('sessions.messages', { sessionId: f.session.id })).result), /onerror/, 'text as it is; the page never treats it as markup');
  // Every other operation of the protocol is refused before it is looked at.
  for (const method of Object.keys(methods).filter(name => !browserMethods.has(name))) { const r = await b.request(method, {}, { commandId: randomUUID() }); assert.equal(r.error?.code, 'SCOPE_DENIED', method); assert.match(r.error.message, /A browser cannot do this/); }
  assert.equal((await b.request('commands.challenge', { method: 'memory.save', paramsDigest: digest({}), commandId: randomUUID() })).error.code, 'INVALID_ARGUMENT');
  const send = { sessionId: f.session.id, text: 'Hello', expectedDraftRevision: '0', expectedConfigRevision: '0' }; assert.equal((await b.act('sessions.send', send, keys.connection)).error.code, 'SCOPE_DENIED'); assert.equal(f.sends(), 0);
  // A request of the desktop's own conversation: it may be denied here, and allowed only where it belongs.
  const asked = f.core.approval(f.session.id, { kind: 'provider', title: 'Run it?', detail: 'rm', choices: ['allow', 'deny'] }); const [listed] = (await b.request('approvals.list')).result; assert.equal(listed.canAnswer, false);
  const choice = { approvalId: listed.id, revision: listed.revision, digest: listed.digest }; assert.equal((await b.act('approvals.answer', { ...choice, choice: 'allow' })).error.code, 'SCOPE_DENIED');
  assert.equal((await b.request('approvals.answer', { ...choice, choice: 'deny' }, { commandId: randomUUID() })).error, undefined); assert.equal((await asked).choice, 'deny');
  b.wire.ws.send(Buffer.from('PLRT-binary'), { binary: true }); await until(() => !!b.wire.closed); assert.equal(b.wire.closed!.code, 4001, 'and no binary frames');
});

test('A08 a limited browser sends what it signed, once, in its projects; a stale or altered proof does nothing', async t => {
  const f = await fixture(t), keys = await paired(f, { role: 'limited', caps: ['chat.write', 'providers.execute', 'approvals.answer', 'approvals.provider'] }), b = await signIn(f, keys); await b.request('sync.open', { selectedSessionId: f.session.id });
  const dto = async () => (await b.request('sessions.get', { sessionId: f.session.id })).result, before = await dto(); assert.equal(before.canSend, true);
  const send = { sessionId: f.session.id, text: 'From the browser', expectedDraftRevision: before.draftRevision, expectedConfigRevision: before.configRevision }, commandId = randomUUID();
  assert.equal((await b.request('sessions.send', send, { commandId: randomUUID() })).error.code, 'UNAUTHENTICATED', 'unsigned');
  assert.equal((await b.act('sessions.send', send, keypair())).error.code, 'UNAUTHENTICATED', 'another key'); for (const tamper of [(x: any) => ({ ...x, authSessionId: randomUUID() }), (x: any) => ({ ...x, scopeVersion: '9' }), (x: any) => ({ ...x, commandId: randomUUID() }), (x: any) => ({ ...x, paramsDigest: digest({}) })]) assert.equal((await b.act('sessions.send', send, keys.connection, randomUUID(), tamper)).error.code, 'UNAUTHENTICATED');
  assert.equal(f.sends(), 0); assert.equal((await b.act('sessions.send', send, keys.connection, commandId)).result.status, 'accepted'); await until(() => f.sends() === 1);
  assert.equal((await b.request('sessions.send', send, { commandId })).result.status, 'accepted'); assert.equal((await b.request('sessions.send', { ...send, text: 'Other' }, { commandId })).error.code, 'IDEMPOTENCY_CONFLICT'); assert.equal(f.sends(), 1, 'a repeated command is answered, not run');
  assert.equal(f.core.store.session(f.session.id).remote?.role, 'limited'); assert.equal(f.core.store.session(f.session.id).effectivePolicy, 'restricted', 'a browser’s turn runs under the phone’s limits');
  assert.equal((await b.act('sessions.send', { ...send, sessionId: f.hidden.id }, keys.connection)).error.code, 'SCOPE_DENIED');
  // A request of the turn it started can be allowed with the key that signs actions, not the one that signs in.
  const asked = f.core.approval(f.session.id, { kind: 'provider', title: 'Run it?', detail: 'ls', choices: ['allow', 'deny'] }); const [listed] = (await b.request('approvals.list')).result; assert.equal(listed.canAnswer, true);
  const params = { approvalId: listed.id, revision: listed.revision, digest: listed.digest, choice: 'allow' }; assert.equal((await b.act('approvals.answer', params, keys.connection)).error.code, 'UNAUTHENTICATED'); assert.equal((await b.act('approvals.answer', params)).error, undefined); assert.equal((await asked).choice, 'allow');
  // A grant taken away on the desktop ends the connection and the operation.
  await f.local('remote.updateDevice', { id: keys.deviceId, projectPaths: [f.project], caps: ['chat.read', 'desktop.control', 'memory.write'], categories: [], scriptIds: [] }); await until(() => !!b.wire.closed); assert.equal(b.wire.closed!.reason, 'SCOPE_CHANGED');
  assert.deepEqual(f.gateway.registry.live(keys.deviceId)!.caps, ['chat.read'], 'what a browser may not hold is dropped'); const again = await signIn(f, keys); assert.ok(!again.welcome.operations.includes('sessions.send'));
  await assert.rejects(f.local('remote.updateDevice', { id: keys.deviceId, projectPaths: [f.project], caps: ['chat.read'], categories: ['apps'], scriptIds: [] }), /never controls the desktop/); await assert.rejects(f.local('remote.setRole', { id: keys.deviceId, role: 'owner', confirmed: true }), /Pair the browser again/); await f.local('remote.setRole', { id: keys.deviceId, role: 'observer', confirmed: true }); assert.deepEqual([f.gateway.registry.live(keys.deviceId)!.role, f.gateway.registry.live(keys.deviceId)!.caps], ['observer', ['chat.read']], 'less is always possible'); await assert.rejects(f.local('remote.setRole', { id: keys.deviceId, role: 'limited', confirmed: true }), /Pair the browser again/);
  assert.ok(browserCaps.every(cap => !['desktop.control', 'settings.write', 'memory.write', 'attachments.write', 'capture.preview', 'providers.api'].includes(cap)));
});

test('A08 a browser’s keys are unknown to the phone’s endpoint and a phone’s to the browser’s, and one does not open the other', async t => {
  const f = await fixture(t), keys = await paired(f); assert.equal(f.gateway.bindings.size, 0, 'a paired browser alone opens no phone endpoint'); assert.deepEqual(f.gateway.discovery.active, []);
  const mobilePort = await free(), prepared = await f.local('remote.preparePair', { addresses: ['127.0.0.1'], name: 'Desk', port: mobilePort }), offer = parsePairing(prepared.uri), phone: Keys = { deviceId: randomUUID(), connection: keypair(), action: keypair() };
  const body = { type: 'response', v: 1, desktopId: offer.desktopId, pairingId: offer.pairingId, offerDigest: digest(offer), nonce: offer.nonce, deviceId: phone.deviceId, name: 'Phone', keyVersion: 1, connectionKey: pub(phone.connection), actionKey: pub(phone.action), deviceNonce: randomBytes(32).toString('base64url') }, transcript = { domain: 'cere.mobile.pair.response.v1', response: body };
  const response = pairingUri({ ...body, connectionProof: proof(phone.connection, transcript), actionProof: proof(phone.action, transcript) }), review = await f.local('remote.reviewPair', { response }); await f.local('remote.confirmPair', { response, sas: review.sas, confirmed: true, projectPaths: [f.project] });
  const mobile = `wss://127.0.0.1:${mobilePort}/mobile/v1`, tls = { ca: f.gateway.identity.material().cert };
  assert.ok((await signIn(f, phone, mobile, tls)).welcome); assert.equal((await signIn(f, keys, mobile, tls)).welcome, undefined, 'a browser on the phone’s endpoint'); assert.equal((await signIn(f, phone)).welcome, undefined, 'a phone on the browser’s');
  await assert.rejects(socket(mobile, { ...tls, origin: `https://127.0.0.1:${mobilePort}` }), () => true, 'the phone’s endpoint still refuses every browser');
  await assert.rejects(f.local('remote.browserConfigure', { port: mobilePort, addresses: ['127.0.0.1'] }), /The phone’s connection uses this port/);
  // Switching the browser off leaves the phone connected.
  const still = await signIn(f, phone, mobile, tls), b = await signIn(f, keys); await f.local('remote.browserConfigure', { enabled: false }); await until(() => !!b.wire.closed); await new Promise(done => setTimeout(done, 100)); assert.equal(still.wire.closed, undefined); await f.gateway.start(); assert.equal(still.wire.closed, undefined); await assert.rejects(get(f.port, '/'), /ECONNREFUSED/);
});

test('A08 revoking, switching off, expiry and forgetting all end a browser at once', async t => {
  const f = await fixture(t), first = await paired(f), a = await signIn(f, first); await f.local('remote.revoke', { id: first.deviceId }); await until(() => !!a.wire.closed); assert.equal(a.wire.closed!.reason, 'AUTH_REVOKED'); assert.ok(a.wire.events.some(event => event.name === 'device.revoked'));
  await assert.rejects(signIn(f, first), /ECONNREFUSED/, 'no paired browser is left, so nothing listens');
  const second = await paired(f), b = await signIn(f, second); assert.equal((await b.request('devices.selfRevoke', {}, { commandId: randomUUID() })).error, undefined); await until(() => !!b.wire.closed); assert.equal(f.gateway.registry.live(second.deviceId), undefined);
  const third = await paired(f), c = await signIn(f, third); await f.local('remote.off'); await until(() => !!c.wire.closed); await assert.rejects(get(f.port, '/'), /ECONNREFUSED/, 'remote access off is off here too'); await f.local('remote.enable'); await until(async () => get(f.port, '/').then(() => true, () => false));
  const device = f.gateway.registry.device(third.deviceId)!; f.gateway.registry.saveDevice({ ...device, expiresAt: Date.now() - 1 }); assert.equal((await signIn(f, third).catch(() => ({ welcome: undefined }))).welcome, undefined);
  const fourth = await paired(f); await f.local('remote.renewDevice', { id: fourth.deviceId, confirmed: true }); assert.ok(f.gateway.registry.live(fourth.deviceId)!.expiresAt! <= Date.now() + browserLimits.days * 86400_000, 'renewed for its own, shorter time');
  const d = await signIn(f, fourth); await f.gateway.close(); await until(() => !!d.wire.closed); await assert.rejects(get(f.port, '/'), /ECONNREFUSED/);
});

test('A08 beyond this computer it speaks TLS with the desktop’s own certificate, or sits behind a name that was chosen', async t => {
  const f = await fixture(t); await f.on({ addresses: ['127.0.0.1'] }); const made = await f.local('remote.browserPrepare', { projectPaths: [f.project] }), { cert } = f.gateway.identity.material();
  assert.deepEqual(made.urls, [`https://127.0.0.1:${f.port}`]); assert.equal(made.fingerprint, new X509Certificate(cert).fingerprint256);
  const secure = (headers: any = {}) => new Promise<number>((done, fail) => { const r = httpsRequest({ agent: false, host: '127.0.0.1', port: f.port, path: '/', ca: cert, headers }, response => { response.resume(); done(response.statusCode!); }); r.on('error', fail); r.end(); });
  assert.equal(await secure(), 200); await assert.rejects(get(f.port, '/'), () => true, 'and nothing else'); await assert.rejects(socket(`wss://127.0.0.1:${f.port}/browser/v1`, { ca: cert, origin: f.origin }), () => true, 'the plain origin is another one'); (await socket(`wss://127.0.0.1:${f.port}/browser/v1`, { ca: cert, origin: `https://127.0.0.1:${f.port}` })).terminate();
  for (const bad of ['http://desk.example.net', 'https://192.168.1.2', 'https://desk.example.net/path', 'https://u:p@desk.example.net', 'nonsense', 'https://desk.example.net/?a']) await assert.rejects(f.local('remote.browserConfigure', { proxy: bad }), /secure address/, bad);
  await assert.rejects(f.local('remote.browserConfigure', { addresses: ['203.0.113.9'] }), /not on a current desktop interface/);
  // Behind a trusted name the page stays on loopback, and only that name is one more it answers to.
  await f.local('remote.browserConfigure', { addresses: [], proxy: 'https://desk.example.net/' }); await f.local('remote.browserPrepare', { projectPaths: [f.project] });
  assert.equal((await get(f.port, '/', { host: 'desk.example.net' })).status, 200); (await socket(`ws://127.0.0.1:${f.port}/browser/v1`, { origin: 'https://desk.example.net', headers: { host: 'desk.example.net' } })).terminate();
  await assert.rejects(socket(`ws://127.0.0.1:${f.port}/browser/v1`, { origin: 'https://desk.example.net' }), () => true, 'a name and an origin have to agree'); await f.local('remote.browserConfigure', { proxy: '' }); await f.local('remote.browserPrepare', { projectPaths: [f.project] }); assert.equal((await get(f.port, '/', { host: 'desk.example.net' })).status, 421);
  // A port that is taken is said, and tried again later.
  const taken = net.createServer(); const port = await free(); await new Promise<void>(done => taken.listen(port, '127.0.0.1', done)); t.after(() => taken.close()); const blocked = await f.local('remote.browserConfigure', { port }); assert.match(blocked.problem, /already in use/); assert.deepEqual(blocked.listening, []);
});

// ---------------------------------------------------------------------------
// PAL-004, PAL-005, PAL-006, PAL-007, PAL-019, PAL-020, PAL-021, PAL-032
// In-process browser VM harness executing the real broker/remote/browser/app.js
// ---------------------------------------------------------------------------
const appSource = await readFile(new URL('../broker/remote/browser/app.js', import.meta.url), 'utf8');
const wordsFixture = JSON.parse(await readFile(new URL('../protocol/mobile/v1/sas-words.json', import.meta.url), 'utf8'));

class FakeNode {
  tagName: string;
  id = '';
  className = '';
  textContent = '';
  value = '';
  hidden = false;
  disabled = false;
  open = false;
  type = '';
  dataset: Record<string, string> = {};
  attrs: Record<string, string> = {};
  children: FakeNode[] = [];
  parentNode: FakeNode | null = null;
  scrollTop = 0;
  clientHeight = 200;
  offsetHeight = 50;
  onclick: any = null;
  onsubmit: any = null;
  oninput: any = null;
  onkeydown: any = null;
  oncancel: any = null;
  doc: FakeDocument;
  constructor(doc: FakeDocument, tag: string) { this.doc = doc; this.tagName = tag.toUpperCase(); }
  get firstChild() { return this.children[0] || null; }
  get nextSibling(): FakeNode | null {
    if (!this.parentNode) return null;
    const idx = this.parentNode.children.indexOf(this);
    return idx >= 0 && idx + 1 < this.parentNode.children.length ? this.parentNode.children[idx + 1] : null;
  }
  get scrollHeight() { return this.children.reduce((acc, c) => acc + c.offsetHeight, 0); }
  get offsetTop() {
    if (!this.parentNode) return 0;
    let top = 0;
    for (const c of this.parentNode.children) { if (c === this) return top; top += c.offsetHeight; }
    return top;
  }
  setAttribute(k: string, v: string) { this.attrs[k] = String(v); }
  getAttribute(k: string) { return this.attrs[k] ?? null; }
  append(...nodes: FakeNode[]) {
    for (const n of nodes) {
      if (n.parentNode) n.remove();
      n.parentNode = this;
      this.children.push(n);
    }
  }
  insertBefore(node: FakeNode, ref: FakeNode | null) {
    if (node.parentNode) node.remove();
    node.parentNode = this;
    if (!ref) { this.children.push(node); return node; }
    const idx = this.children.indexOf(ref);
    if (idx < 0) this.children.push(node); else this.children.splice(idx, 0, node);
    return node;
  }
  remove() {
    if (!this.parentNode) return;
    const idx = this.parentNode.children.indexOf(this);
    if (idx >= 0) this.parentNode.children.splice(idx, 1);
    this.parentNode = null;
  }
  replaceChildren(...nodes: FakeNode[]) {
    for (const c of this.children) c.parentNode = null;
    this.children = [];
    this.append(...nodes);
  }
  contains(target: FakeNode | null): boolean {
    let cur = target;
    while (cur) { if (cur === this) return true; cur = cur.parentNode; }
    return false;
  }
  querySelector(sel: string): FakeNode | null {
    const tag = sel.toUpperCase();
    for (const c of this.children) {
      if (c.tagName === tag) return c;
      const found = c.querySelector(sel);
      if (found) return found;
    }
    return null;
  }
  focus() { this.doc.activeElement = this; }
  showModal() { this.open = true; }
  close() { this.open = false; }
  requestSubmit() { if (this.onsubmit) return this.onsubmit({ preventDefault() {} }); }
  click() { if (!this.disabled && this.onclick) return this.onclick({ preventDefault() {} }); }
  allText(): string { return (this.textContent || '') + this.children.map(c => c.allText()).join(' '); }
}

class FakeDocument {
  elements = new Map<string, FakeNode>();
  activeElement: FakeNode | null = null;
  closeButtons: FakeNode[] = [];
  constructor() {
    const ids = [
      'brand', 'status', 'showApprovals', 'showAccess', 'pair', 'pairTitle', 'pairForm', 'code', 'name', 'pairSubmit', 'pairError',
      'compare', 'compareTitle', 'sas', 'pairAccess', 'pairCancel', 'workspace', 'filter', 'sessions', 'more', 'main', 'heading',
      'back', 'title', 'about', 'stop', 'quotaWait', 'quotaWaitText', 'cancelWait', 'commandBanner', 'commandBannerText',
      'recheckCommand', 'dismissCommand', 'earlier', 'historyStatus', 'messages', 'liveStatus', 'notice', 'composer', 'text',
      'send', 'readonly', 'approvals', 'approvalList', 'access', 'accessList', 'accessProblem', 'forget', 'confirm', 'confirmTitle',
      'confirmBody', 'confirmYes', 'confirmNo',
    ];
    for (const id of ids) {
      const node = new FakeNode(this, id === 'messages' ? 'ol' : id === 'sessions' ? 'ul' : id === 'text' ? 'textarea' : ['approvals', 'access', 'confirm'].includes(id) ? 'dialog' : 'div');
      node.id = id;
      this.elements.set(id, node);
    }
    for (const target of ['approvals', 'access']) {
      const btn = new FakeNode(this, 'button');
      btn.dataset.close = target;
      this.closeButtons.push(btn);
    }
  }
  getElementById(id: string) { return this.elements.get(id) || null; }
  createElement(tag: string) { return new FakeNode(this, tag); }
  querySelectorAll(sel: string) { return sel === '[data-close]' ? this.closeButtons : []; }
}

class FakeWebSocket {
  url: string;
  protocol: string;
  sent: any[] = [];
  closed = false;
  onopen: any = null;
  onmessage: any = null;
  onerror: any = null;
  onclose: any = null;
  sendError: Error | null = null;
  onSend?: (raw: string, parsed: any, ws: FakeWebSocket) => void;
  constructor(url: string, protocol: string, onSend?: (raw: string, parsed: any, ws: FakeWebSocket) => void) {
    this.url = url; this.protocol = protocol; this.onSend = onSend;
  }
  send(data: string) {
    if (this.sendError) throw this.sendError;
    const parsed = JSON.parse(data);
    this.sent.push(parsed);
    this.onSend?.(data, parsed, this);
  }
  emitOpen() { this.onopen?.({}); }
  emitFrame(frame: any) { this.onmessage?.({ data: typeof frame === 'string' ? frame : JSON.stringify(frame) }); }
  emitBinary() { this.onmessage?.({ data: new Uint8Array([1, 2, 3]) }); }
  emitClose(code = 1000, reason = '') { if (this.closed) return; this.closed = true; this.onclose?.({ code, reason }); }
  emitError() { this.onerror?.({}); }
  close(code = 1000, reason = '') { this.emitClose(code, reason); }
}

async function mountBrowserApp(opts: {
  initialIdentity?: any;
  failDropIdentity?: boolean;
  failSaveIdentity?: boolean;
  fetchHandler?: (url: string) => Promise<{ ok: boolean; json: () => Promise<any> }>;
  onSocketCreated?: (ws: FakeWebSocket, index: number) => void;
  onSend?: (raw: string, parsed: any, ws: FakeWebSocket) => void;
} = {}) {
  const doc = new FakeDocument();
  let storedIdentity: any = opts.initialIdentity;
  const sockets: FakeWebSocket[] = [];
  const listeners = new Map<string, Function[]>();
  const timers = new Set<any>();
  const rafQueue: (() => void)[] = [];
  let rafId = 1;

  const indexedDB = {
    open() {
      const req: any = { result: null, onupgradeneeded: null, onsuccess: null, onerror: null };
      const db = {
        createObjectStore() {},
        close() {},
        transaction(_name: string, _mode: string) {
          const tx: any = { oncomplete: null, onerror: null, error: null };
          return Object.assign(tx, {
            objectStore() {
              return {
                get() { const r = { result: storedIdentity }; queueMicrotask(() => tx.oncomplete?.()); return r; },
                put(v: any) {
                  const r = { result: undefined };
                  queueMicrotask(() => {
                    if (opts.failSaveIdentity) { tx.error = new Error('QuotaExceededError'); tx.onerror?.(); }
                    else { storedIdentity = v; tx.oncomplete?.(); }
                  });
                  return r;
                },
                delete() {
                  const r = { result: undefined };
                  queueMicrotask(() => {
                    if (opts.failDropIdentity) { tx.error = new Error('IDBDeleteError'); tx.onerror?.(); }
                    else { storedIdentity = undefined; tx.oncomplete?.(); }
                  });
                  return r;
                },
              };
            },
          });
        },
      };
      req.result = db;
      queueMicrotask(() => req.onsuccess?.());
      return req;
    },
  };

  class HarnessWebSocket extends FakeWebSocket {
    constructor(url: string, protocol: string) {
      super(url, protocol, opts.onSend);
      const index = sockets.length;
      sockets.push(this);
      opts.onSocketCreated?.(this, index);
    }
  }

  const trackedSetTimeout = (fn: any, ms?: number) => { const h = setTimeout(() => { timers.delete(h); fn(); }, ms); timers.add(h); return h; };
  const trackedClearTimeout = (h: any) => { timers.delete(h); clearTimeout(h); };
  const raf = (fn: () => void) => { rafQueue.push(fn); return rafId++; };
  const cancelRaf = () => { rafQueue.length = 0; };
  const flushRaf = () => { while (rafQueue.length) rafQueue.shift()!(); };
  const addEventListener = (name: string, fn: Function) => { const arr = listeners.get(name) || []; arr.push(fn); listeners.set(name, arr); };
  const fireEvent = (name: string) => { for (const fn of listeners.get(name) || []) fn(); };
  const fetchFn = opts.fetchHandler || (async (url: string) => {
    assert.equal(url, '/words.json');
    return { ok: true, json: async () => wordsFixture };
  });

  const body = appSource.replace(/^import \{[^}]+\} from '\/protocol\.js';\s*/m, '') + '\nreturn { state, open, pair, sync, choose, request, forgotten, compareRevision, drawMessages };';
  const fakeGlobal = { crypto: webcrypto, indexedDB };
  const runner = new Function(
    'base64', 'canonical', 'derSignature', 'digest', 'pairingCode', 'random', 'sha256',
    'document', 'location', 'navigator', 'crypto', 'indexedDB', 'WebSocket', 'fetch',
    'addEventListener', 'setTimeout', 'clearTimeout', 'requestAnimationFrame', 'cancelAnimationFrame', 'globalThis',
    body,
  );
  const exports = runner(
    page.base64, page.canonical, page.derSignature, page.digest, page.pairingCode, page.random, page.sha256,
    doc, { protocol: 'http:', host: '127.0.0.1:1' }, { userAgent: 'Chrome' }, webcrypto, indexedDB,
    HarnessWebSocket, fetchFn, addEventListener, trackedSetTimeout, trackedClearTimeout, raf, cancelRaf, fakeGlobal,
  );
  const cleanup = () => { for (const h of [...timers]) clearTimeout(h); timers.clear(); };
  await new Promise(done => setTimeout(done, 15));
  const { state, open, pair, sync, choose, request, forgotten, compareRevision, drawMessages } = exports as Record<string, any>;
  return {
    doc, sockets, fireEvent, flushRaf, cleanup,
    getIdentity: () => storedIdentity,
    setFailDrop: (v: boolean) => { opts.failDropIdentity = v; },
    $: (id: string) => doc.getElementById(id)!,
    state, open, pair, sync, choose, request, forgotten, compareRevision, drawMessages,
  };
}

async function makeBrowserIdentity(deviceId = randomUUID(), desktopId = randomUUID()) {
  const connection = await webcrypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, false, ['sign', 'verify']);
  const action = await webcrypto.subtle.generateKey({ name: 'ECDSA', namedCurve: 'P-256' }, false, ['sign', 'verify']);
  return { deviceId, desktopId, desktop: 'TestDesk', name: 'TestBrowser', connection: connection.privateKey, action: action.privateKey };
}

async function connectAndWelcome(ws: FakeWebSocket, extraWelcome: any = {}) {
  ws.emitOpen();
  await until(() => typeof ws.onmessage === 'function');
  ws.emitFrame({
    v: 1, type: 'auth.challenge', challengeId: 'ch-1', serverNonce: 'n-1', epoch: 1,
    audience: 'browser', expiresAt: Date.now() + 60_000,
  });
  await until(() => ws.sent.some(m => m.type === 'auth'));
  ws.emitFrame({
    v: 1, type: 'welcome', role: 'limited', scopeVersion: '1', epoch: 1, authSessionId: 'auth-1',
    operations: ['sync.open', 'sessions.batch', 'sessions.list', 'sessions.get', 'sessions.messages', 'sessions.messagePart', 'sessions.send', 'sessions.stop', 'sessions.read', 'approvals.list', 'approvals.answer', 'commands.challenge', 'commands.status', 'devices.self', 'devices.selfRevoke'],
    ...extraWelcome,
  });
}

test('T09 (PAL-006/PAL-019) pairing handles delayed words with immediate confirmation, bad frames, reconnect races, SCOPE_CHANGED, revoke and offline forget', async t => {
  // 1) Delayed /words.json with immediate pair.confirmed does not hang pairing.
  let releaseWords!: () => void;
  const wordsReady = new Promise<void>(done => { releaseWords = done; });
  const h1 = await mountBrowserApp({
    fetchHandler: async () => { await wordsReady; return { ok: true, json: async () => wordsFixture }; },
    onSocketCreated(ws) { queueMicrotask(() => ws.emitOpen()); },
    onSend(_raw, msg, ws) {
      if (msg.type === 'browser.offer') {
        ws.emitFrame({ v: 1, type: 'browser.offer', offer: { v: 1, pairingId: 'p1', desktopId: 'd1', name: 'Desk', role: 'limited', nonce: 'n1', expiresAt: Date.now() + 60_000 } });
      } else if (msg.type === 'browser.pair') {
        // Send pair.received AND immediate pair.confirmed while /words.json is still blocked!
        ws.emitFrame({ v: 1, type: 'pair.received' });
        ws.emitFrame({ v: 1, type: 'pair.confirmed' });
      }
    },
  });
  t.after(h1.cleanup);
  const pairingPromise = h1.pair('ABCDE-FGHIJ', 'Laptop');
  await new Promise(done => setTimeout(done, 40));
  releaseWords();
  const pairedId = await pairingPromise;
  assert.equal(pairedId.desktopId, 'd1');
  assert.equal(h1.getIdentity().deviceId, pairedId.deviceId);

  // 2) Bad JSON / unexpected close during pairing fails cleanly without unhandled rejection.
  const h2 = await mountBrowserApp({
    onSocketCreated(ws) { queueMicrotask(() => ws.emitOpen()); },
    onSend(_raw, msg, ws) { if (msg.type === 'browser.offer') ws.emitFrame('{not-json'); },
  });
  t.after(h2.cleanup);
  await assert.rejects(h2.pair('ABCDE-FGHIJ', 'Laptop'), /invalid pairing data/);

  // 3) Reconnect race: online event cancels old retry timer, older attempt finishing last is ignored.
  const identity = await makeBrowserIdentity();
  const h3 = await mountBrowserApp({ initialIdentity: identity });
  t.after(h3.cleanup);
  await until(() => h3.sockets.length === 1);
  const firstSock = h3.sockets[0];
  firstSock.emitOpen();
  await until(() => typeof firstSock.onclose === 'function' && h3.state.socket === firstSock);
  firstSock.emitClose(1006, ''); // schedules retry timer
  assert.ok(h3.state.retryTimer !== undefined);
  h3.fireEvent('online'); // cancels retry timer and opens attempt #2
  await until(() => h3.sockets.length === 2);
  assert.equal(h3.state.retryTimer, undefined);
  const secondSock = h3.sockets[1];
  // A third open() supersedes secondSock before secondSock opens; late open on secondSock must close it!
  const thirdPromise = h3.open();
  await until(() => h3.sockets.length === 3);
  const thirdSock = h3.sockets[2];
  secondSock.emitOpen(); // older attempt finishes last -> ignored & closed
  await until(() => secondSock.closed);
  assert.equal(secondSock.closed, true);
  assert.equal(h3.state.socket, undefined);
  await connectAndWelcome(thirdSock);
  await thirdPromise;
  assert.equal(h3.state.socket, thirdSock);

  // 4) Complete sync, open dialogs + pending request, then SCOPE_CHANGED clears private views immediately.
  await until(() => thirdSock.sent.some(m => m.method === 'sync.open'));
  const syncReq = thirdSock.sent.find(m => m.method === 'sync.open');
  thirdSock.emitFrame({
    v: 1, type: 'response', id: syncReq.id, result: {
      cacheEpoch: 'e1', sessionIds: ['s1'], total: 1,
      sessions: [{ id: 's1', title: 'Secret Chat', provider: 'codex', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0' }],
      approvals: [{ id: 'a1', sessionId: 's1', title: 'Run?', detail: 'ls', revision: '1', digest: 'd', choices: ['allow', 'deny'], canAnswer: true }],
      projects: [{ id: 'p1', name: 'Proj' }], providers: {},
    },
  });
  await until(() => h3.$('sessions').children.length === 1);
  h3.$('approvals').showModal();
  h3.$('access').showModal();
  const pendingReq = h3.request('devices.self');
  thirdSock.emitClose(4003, 'SCOPE_CHANGED');
  await assert.rejects(pendingReq, /connection ended/);
  assert.equal(h3.$('sessions').children.length, 0, 'SCOPE_CHANGED hides private sessions immediately');
  assert.equal(h3.$('approvals').open, false, 'dialogs closed on SCOPE_CHANGED');
  assert.equal(h3.$('workspace').hidden, true);
  assert.ok(h3.state.identity, 'SCOPE_CHANGED preserves pairing for authenticated refresh');

  // 5) Revoke with open dialogs + pending request leaves zero private DOM, zero waiters, and reports local/remote forget separately.
  h3.fireEvent('online');
  await until(() => h3.sockets.length === 4);
  const fourthSock = h3.sockets[3];
  await connectAndWelcome(fourthSock, { scopeVersion: '2' });
  await until(() => fourthSock.sent.some(m => m.method === 'sync.open'));
  const sync2 = fourthSock.sent.find(m => m.method === 'sync.open');
  fourthSock.emitFrame({
    v: 1, type: 'response', id: sync2.id, result: {
      cacheEpoch: 'e1', sessionIds: ['s1'], total: 1,
      sessions: [{ id: 's1', title: 'Secret Chat', provider: 'codex', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0' }],
      approvals: [], projects: [], providers: {},
    },
  });
  await until(() => h3.$('sessions').children.length === 1);
  h3.$('text').value = 'Unsent secret draft';
  h3.$('text').oninput();
  h3.$('confirm').showModal();
  const reqBeforeRevoke = h3.request('devices.self');
  fourthSock.emitClose(4003, 'AUTH_REVOKED');
  await assert.rejects(reqBeforeRevoke, /no longer paired/);
  await until(() => h3.getIdentity() === undefined);
  assert.equal(h3.state.pending.size, 0);
  assert.equal(h3.$('sessions').children.length, 0);
  assert.equal(h3.$('messages').children.length, 0);
  assert.equal(h3.$('text').value, '');
  assert.equal(h3.$('confirm').open, false);
  assert.equal(h3.state.editors.size, 0);
  assert.equal(h3.state.wanted, false);

  // Offline forget reports local deletion succeeded while remote could not be notified.
  const id4 = await makeBrowserIdentity();
  const h4 = await mountBrowserApp({ initialIdentity: id4 });
  t.after(h4.cleanup);
  await until(() => h4.sockets.length === 1);
  h4.sockets[0].emitClose(1006, ''); // offline
  const resOffline = await h4.forgotten('', { remoteStatus: 'failed' });
  assert.equal(resOffline.localDeleted, true);
  assert.match(h4.$('pairError').textContent, /Local browser keys were removed, but the desktop could not be notified remotely/);
  // Local deletion failure also reported clearly.
  h4.setFailDrop(true);
  const resLocalFail = await h4.forgotten('', { remoteStatus: 'ok' });
  assert.equal(resLocalFail.localDeleted, false);
  assert.match(h4.$('pairError').textContent, /local browser storage could not be cleared/);
});

test('T10 (PAL-004/PAL-020) browser catalog loads all 60 sessions via sessions.batch, stops no-progress legacy offsets, guards A-B-A races, decimal revisions and expansion', async t => {
  const identity = await makeBrowserIdentity();
  const sessions60 = Array.from({ length: 60 }, (_, i) => ({
    id: `s-${String(i).padStart(2, '0')}`, title: `Chat ${i}`, provider: 'codex', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0',
  }));
  const allIds = sessions60.map(s => s.id);
  const h = await mountBrowserApp({ initialIdentity: identity });
  t.after(h.cleanup);
  await until(() => h.sockets.length === 1);
  const ws = h.sockets[0];
  await connectAndWelcome(ws);
  await until(() => ws.sent.some(m => m.method === 'sync.open'));
  const initialSync = ws.sent.find(m => m.method === 'sync.open');
  // Initial snapshot returns first 49 plus selected index 55 (50 total, missing indices 49..54 and 56..59).
  ws.emitFrame({
    v: 1, type: 'response', id: initialSync.id, result: {
      cacheEpoch: 'e1', sessionIds: allIds, total: 60,
      sessions: [...sessions60.slice(0, 49), sessions60[55]],
      nextSessionOffset: 49, approvals: [], projects: [], providers: {},
    },
  });
  await until(() => h.$('sessions').children.length === 50);
  assert.equal(h.$('more').hidden, false);

  // Press More: must use sessions.batch for the exact missing IDs including index 50!
  const moreClick = h.$('more').click();
  await until(() => ws.sent.some(m => m.method === 'sessions.batch'));
  const batchReq = ws.sent.find(m => m.method === 'sessions.batch');
  assert.ok(batchReq.params.sessionIds.includes('s-49'));
  assert.ok(batchReq.params.sessionIds.includes('s-50'));
  assert.ok(!batchReq.params.sessionIds.includes('s-55'));
  ws.emitFrame({
    v: 1, type: 'response', id: batchReq.id, result: {
      items: batchReq.params.sessionIds.map((id: string) => sessions60.find(s => s.id === id)),
      missing: [],
    },
  });
  await moreClick;
  assert.equal(h.state.sessions.length, 60);
  assert.deepEqual(h.state.sessions.map((s: any) => s.id), allIds, 'all 60 sessions in authoritative order including index 50');
  assert.equal(h.$('more').hidden, true);

  // A-B-A race: select A (slow), select B (fast), select A again (fresh). Old A reply must NOT overwrite!
  const pA1 = h.choose('s-00');
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 1);
  const reqA1 = ws.sent.filter(m => m.method === 'sessions.messages')[0];
  assert.equal(h.$('messages').children.length, 0, 'clears old rows immediately');
  assert.equal(h.$('historyStatus').hidden, false, 'shows loading state');

  const pB = h.choose('s-01');
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 2);
  const reqB = ws.sent.filter(m => m.method === 'sessions.messages')[1];
  ws.emitFrame({ v: 1, type: 'response', id: reqB.id, result: { items: [{ id: 'mb', sessionId: 's-01', role: 'assistant', text: 'Body B', revision: '1', time: 1 }], before: null } });
  await pB;
  assert.equal(h.$('title').textContent, 'Chat 1');
  assert.match(h.$('messages').allText(), /Body B/);

  const pA2 = h.choose('s-00');
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 3);
  const reqA2 = ws.sent.filter(m => m.method === 'sessions.messages')[2];
  // Deliver OLD A1 response first -> must be ignored because selectionGen advanced!
  ws.emitFrame({ v: 1, type: 'response', id: reqA1.id, result: { items: [{ id: 'ma-old', sessionId: 's-00', role: 'assistant', text: 'STALE A1', revision: '1', time: 1 }], before: null } });
  await pA1;
  assert.equal(h.$('messages').children.length, 0, 'stale A1 response ignored after A-B-A');

  // Deliver live revision-2 push (huge decimal revision > 2^53), then older revision-1 page -> rev 2 survives!
  const revNew = '9007199254740995', revOld = '9007199254740994';
  assert.equal(h.compareRevision(revNew, revOld), 1);
  ws.emitFrame({ v: 1, type: 'event', name: 'message.upsert', data: { id: 'm1', sessionId: 's-00', role: 'assistant', text: 'Newer Rev 2', revision: revNew, time: 2 } });
  h.flushRaf();
  ws.emitFrame({ v: 1, type: 'response', id: reqA2.id, result: { items: [{ id: 'm1', sessionId: 's-00', role: 'assistant', text: 'Stale Rev 1', revision: revOld, time: 2, contentTruncated: true, textParts: { count: 2 } }], before: null } });
  await pA2;
  assert.equal(h.state.messages.get('m1').text, 'Newer Rev 2', 'older page never rolls back newer decimal revision');

  // Expansion: verify revision/part/count and abort cleanly if session changes mid-expansion.
  ws.emitFrame({ v: 1, type: 'event', name: 'message.upsert', data: { id: 'm2', sessionId: 's-00', role: 'assistant', text: 'Part 0...', revision: '5', time: 3, contentTruncated: true, textParts: { count: 2 } } });
  h.flushRaf();
  const rowM2 = h.state.messageNodes.get('m2');
  const expandBtn = rowM2.querySelector('button');
  assert.ok(expandBtn);
  expandBtn.click();
  await until(() => ws.sent.some(m => m.method === 'sessions.messagePart'));
  const part0 = ws.sent.find(m => m.method === 'sessions.messagePart');
  // Switch away while expansion is in flight -> late part must not corrupt new session.
  const pSwitch = h.choose('s-01');
  ws.emitFrame({ v: 1, type: 'response', id: part0.id, result: { messageId: 'm2', revision: '5', part: 0, count: 2, content: 'Full 0' } });
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 4);
  ws.emitFrame({ v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.messages')[3].id, result: { items: [], before: null } });
  await pSwitch;
  assert.equal(h.state.messages.has('m2'), false);

  // Legacy offset fallback with no-progress guard.
  h.state.operations.delete('sessions.batch');
  h.state.nextSessionOffset = 50;
  const legacyMore = h.$('more').click();
  await until(() => ws.sent.some(m => m.method === 'sessions.list'));
  const listReq = ws.sent.find(m => m.method === 'sessions.list');
  assert.equal(listReq.params.offset, 50);
  // Server returns non-advancing nextOffset 50 -> client stops cleanly and hides More.
  ws.emitFrame({ v: 1, type: 'response', id: listReq.id, result: { items: [], nextOffset: 50, total: 60 } });
  await legacyMore;
  assert.equal(h.state.nextSessionOffset, null);
  assert.equal(h.$('more').hidden, true);
});

test('T11 & T12 (PAL-005/PAL-007) browser isolates editors, enforces conflict/attachment review, tracks uncertain commands via commands.status and keeps notices across redraws', async t => {
  const identity = await makeBrowserIdentity();
  const h = await mountBrowserApp({ initialIdentity: identity });
  t.after(h.cleanup);
  await until(() => h.sockets.length === 1);
  const ws = h.sockets[0];
  await connectAndWelcome(ws);
  await until(() => ws.sent.some(m => m.method === 'sync.open'));
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.find(m => m.method === 'sync.open').id, result: {
      cacheEpoch: 'e1', sessionIds: ['sa', 'sb'], total: 2,
      sessions: [
        { id: 'sa', title: 'Session A', provider: 'codex', status: 'idle', canSend: true, draft: '', draftRevision: '1', configRevision: '1' },
        { id: 'sb', title: 'Session B', provider: 'codex', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0' },
      ],
      approvals: [], projects: [], providers: {},
    },
  });
  await until(() => h.$('sessions').children.length === 2);

  // Select A, type draft, switch to B -> B editor is empty; return to A -> A draft restored!
  const cA = h.choose('sa');
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 1);
  ws.emitFrame({ v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.messages')[0].id, result: { items: [], before: null } });
  await cA;
  h.$('text').value = 'Draft for A';
  h.$('text').oninput();

  const cB = h.choose('sb');
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 2);
  ws.emitFrame({ v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.messages')[1].id, result: { items: [], before: null } });
  await cB;
  assert.equal(h.$('text').value, '', 'draft from A never crosses into B');

  const cA2 = h.choose('sa');
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 3);
  ws.emitFrame({ v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.messages')[2].id, result: { items: [], before: null } });
  await cA2;
  assert.equal(h.$('text').value, 'Draft for A', 'A draft restored on return');

  // 1) Desktop attachment / excluded draft blocks browser send with visible notice that survives drawConversation().
  const subAttach = h.$('composer').requestSubmit();
  await until(() => ws.sent.filter(m => m.method === 'sessions.get').length === 1);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.get')[0].id,
    result: { id: 'sa', canSend: true, draftIncluded: false, draftAttachmentCount: 1, draftRevision: '2', configRevision: '1' },
  });
  await subAttach;
  assert.equal(h.$('notice').hidden, false, 'notice remains visible after finally drawConversation()');
  assert.match(h.$('notice').textContent, /attachments or excluded content/);
  assert.equal(ws.sent.filter(m => m.method === 'sessions.send').length, 0);

  // 2) Differing nonempty desktop draft opens review dialog; cancelling sends nothing.
  const subConflict = h.$('composer').requestSubmit();
  await until(() => ws.sent.filter(m => m.method === 'sessions.get').length === 2);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.get')[1].id,
    result: { id: 'sa', canSend: true, draftIncluded: true, draft: 'Desktop unsent draft', draftAttachmentCount: 0, draftRevision: '3', configRevision: '1' },
  });
  await until(() => h.$('confirm').open);
  assert.match(h.$('confirmBody').textContent, /Desktop unsent draft/);
  assert.match(h.$('confirmBody').textContent, /Draft for A/);
  h.$('confirmNo').click();
  await subConflict;
  assert.equal(ws.sent.filter(m => m.method === 'sessions.send').length, 0);

  // 3) Challenge failure BEFORE dispatch does NOT create an uncertain command ledger entry.
  const subChallFail = h.$('composer').requestSubmit();
  await until(() => ws.sent.filter(m => m.method === 'sessions.get').length === 3);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.get')[2].id,
    result: { id: 'sa', canSend: true, draftIncluded: true, draft: '', draftAttachmentCount: 0, draftRevision: '1', configRevision: '1' },
  });
  await until(() => ws.sent.filter(m => m.method === 'commands.challenge').length === 1);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'commands.challenge')[0].id,
    error: { code: 'SCOPE_DENIED', message: 'Challenge refused' },
  });
  await subChallFail;
  assert.equal(h.state.commands.size, 0, 'pre-dispatch challenge failure leaves no uncertain command');
  assert.match(h.$('notice').textContent, /Challenge refused/);

  // 4) Dispatched send + follow-up typed during flight + disconnect -> reconnect reconciles ORIGINAL commandId via commands.status, preserving follow-up text!
  const subLive = h.$('composer').requestSubmit();
  await until(() => ws.sent.filter(m => m.method === 'sessions.get').length === 4);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.get')[3].id,
    result: { id: 'sa', canSend: true, draftIncluded: true, draft: '', draftAttachmentCount: 0, draftRevision: '1', configRevision: '1' },
  });
  await until(() => ws.sent.filter(m => m.method === 'commands.challenge').length === 2);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'commands.challenge')[1].id,
    result: { challengeId: 'ac-1', nonce: 'an-1' },
  });
  await until(() => ws.sent.filter(m => m.method === 'sessions.send').length === 1);
  const sentFrame = ws.sent.filter(m => m.method === 'sessions.send')[0];
  const origCommandId = sentFrame.commandId;
  assert.ok(origCommandId);
  // Duplicate activation while send is pending is blocked!
  assert.equal(h.$('send').disabled, true);
  // User types a follow-up while the send is in flight!
  h.$('text').value = 'Follow-up typed during send';
  h.$('text').oninput();
  // Disconnect before reply arrives -> command becomes uncertain, banner shown!
  ws.emitClose(1006, '');
  await subLive;
  assert.equal(h.state.commands.get(origCommandId)?.phase, 'uncertain');
  assert.equal(h.$('commandBanner').hidden, false);

  // Reconnect: browser automatically queries commands.status with the EXACT original commandId!
  h.fireEvent('online');
  await until(() => h.sockets.length === 2);
  const ws2 = h.sockets[1];
  await connectAndWelcome(ws2);
  await until(() => ws2.sent.some(m => m.method === 'sync.open'));
  ws2.emitFrame({
    v: 1, type: 'response', id: ws2.sent.find(m => m.method === 'sync.open').id, result: {
      cacheEpoch: 'e1', sessionIds: ['sa', 'sb'], total: 2,
      sessions: [
        { id: 'sa', title: 'Session A', provider: 'codex', status: 'idle', canSend: true, draft: '', draftRevision: '2', configRevision: '1' },
        { id: 'sb', title: 'Session B', provider: 'codex', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0' },
      ],
      messages: [], messagesBefore: null, approvals: [], projects: [], providers: {},
    },
  });
  await until(() => ws2.sent.some(m => m.method === 'commands.status'));
  const statusReq = ws2.sent.find(m => m.method === 'commands.status');
  assert.equal(statusReq.params.commandId, origCommandId, 'reconciles original commandId without auto-replaying');
  ws2.emitFrame({ v: 1, type: 'response', id: statusReq.id, result: { status: 'completed' } });
  await until(() => h.state.commands.size === 0);
  assert.equal(h.$('text').value, 'Follow-up typed during send', 'follow-up typed during delivery is preserved!');
  assert.equal(ws2.sent.filter(m => m.method === 'sessions.send').length, 0, 'no duplicate resend');
});

test('T23 (PAL-021/PAL-032) browser patches message DOM incrementally, preserves focus & prepend anchor, separates liveStatus, attributes delegation/continuation to PAL and exposes quotaWait cancel', async t => {
  const html = await readFile(new URL('../broker/remote/browser/index.html', import.meta.url), 'utf8');
  assert.ok(!/<ol[^>]*id="messages"[^>]*aria-live/i.test(html), '#messages must not have aria-live');
  assert.match(html, /id="liveStatus"[^>]*aria-live="polite"/);

  const identity = await makeBrowserIdentity();
  const h = await mountBrowserApp({ initialIdentity: identity });
  t.after(h.cleanup);
  await until(() => h.sockets.length === 1);
  const ws = h.sockets[0];
  await connectAndWelcome(ws);
  await until(() => ws.sent.some(m => m.method === 'sync.open'));
  const dueAt = Date.UTC(2026, 11, 23, 15, 30, 0);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.find(m => m.method === 'sync.open').id, result: {
      cacheEpoch: 'e1', sessionIds: ['sq'], total: 1,
      sessions: [{
        id: 'sq', title: 'Quota Chat', provider: 'claude', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0',
        quotaWait: { state: 'waiting', dueAt, estimated: true },
      }],
      approvals: [], projects: [], providers: {},
    },
  });
  await until(() => h.$('sessions').children.length === 1);

  const cQ = h.choose('sq');
  await until(() => ws.sent.some(m => m.method === 'sessions.messages'));
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.find(m => m.method === 'sessions.messages').id,
    result: {
      items: [
        { id: 'm1', sessionId: 'sq', role: 'user', text: 'User prompt', revision: '1', time: 1 },
        { id: 'm2', sessionId: 'sq', role: 'user', kind: 'delegation', text: 'Worker result', revision: '1', time: 2 },
        { id: 'm3', sessionId: 'sq', role: 'user', kind: 'continuation', text: 'Automatic resume prompt', revision: '1', time: 3 },
        { id: 'm4', sessionId: 'sq', role: 'assistant', text: 'Streaming chunk 1', revision: '1', time: 4, contentTruncated: true, textParts: { count: 2 } },
      ],
      before: 'cursor-1',
    },
  });
  await cQ;

  // Attribution: personal user -> You, delegation & continuation -> PAL notes (never "You")!
  const nodeM1 = h.state.messageNodes.get('m1');
  const nodeM2 = h.state.messageNodes.get('m2');
  const nodeM3 = h.state.messageNodes.get('m3');
  const nodeM4 = h.state.messageNodes.get('m4');
  assert.equal(nodeM1.className, 'mine');
  assert.match(nodeM1.allText(), /You/);
  assert.equal(nodeM2.className, 'note');
  assert.match(nodeM2.allText(), /PAL · Delegated update/);
  assert.doesNotMatch(nodeM2.allText(), /\bYou\b/);
  assert.equal(nodeM3.className, 'note');
  assert.match(nodeM3.allText(), /PAL · Automatic continuation/);
  assert.doesNotMatch(nodeM3.allText(), /\bYou\b/);

  // Focus a button inside m4, push tail update to m5 -> unrelated rows keep EXACT DOM identity and focus stays!
  const expandBtn = nodeM4.querySelector('button');
  expandBtn.focus();
  assert.equal(h.doc.activeElement, expandBtn);
  ws.emitFrame({ v: 1, type: 'event', name: 'message.upsert', data: { id: 'm5', sessionId: 'sq', role: 'assistant', text: 'Tail 1', revision: '1', time: 5 } });
  ws.emitFrame({ v: 1, type: 'event', name: 'message.upsert', data: { id: 'm5', sessionId: 'sq', role: 'assistant', text: 'Tail 2', revision: '2', time: 5 } });
  h.flushRaf();
  assert.equal(h.state.messageNodes.get('m1'), nodeM1, 'unrelated DOM node preserved');
  assert.equal(h.state.messageNodes.get('m4'), nodeM4, 'focused row DOM node preserved');
  assert.equal(h.doc.activeElement, expandBtn, 'focus preserved across tail updates');

  // Scroll anchor preserved on prepend (Earlier messages).
  h.$('messages').scrollTop = 120; // viewing inside m3 (offsetTop=100, offset=20)
  const earlierClick = h.$('earlier').click();
  await until(() => ws.sent.filter(m => m.method === 'sessions.messages').length === 2);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.messages')[1].id,
    result: {
      items: [
        { id: 'm0a', sessionId: 'sq', role: 'user', text: 'Older A', revision: '1', time: 0 },
        { id: 'm0b', sessionId: 'sq', role: 'assistant', text: 'Older B', revision: '1', time: 0 },
      ],
      before: null,
    },
  });
  await earlierClick;
  // Two 50px rows prepended -> m3 is now at offsetTop=200, so scrollTop must be 220 (keeping pixel offset 20)!
  assert.equal(h.$('messages').scrollTop, 220, 'prepend preserves exact first-visible-row pixel anchor');

  // Quota wait banner shows estimated local time, announces in compact #liveStatus, and cancels once via sessions.stop.
  assert.equal(h.$('quotaWait').hidden, false);
  assert.match(h.$('quotaWaitText').textContent, /estimated/);
  assert.match(h.$('liveStatus').textContent, /Paused at usage limit/);
  assert.equal(h.$('cancelWait').hidden, false);

  // In 'checking' state cancel is withheld.
  h.state.sessionById.get('sq').quotaWait = { state: 'checking', dueAt, estimated: false };
  h.state.sessions[0].quotaWait = { state: 'checking', dueAt, estimated: false };
  h.drawMessages(false);
  ws.emitFrame({ v: 1, type: 'event', name: 'message.upsert', data: { id: 'm5', sessionId: 'sq', role: 'assistant', text: 'Tail 2', revision: '2', time: 5 } });
  // Trigger drawConversation via sync response with checking state:
  const sCheck = h.sync();
  await until(() => ws.sent.filter(m => m.method === 'sync.open').length === 2);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sync.open')[1].id, result: {
      cacheEpoch: 'e1', sessionIds: ['sq'], total: 1,
      sessions: [{ id: 'sq', title: 'Quota Chat', provider: 'claude', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0', quotaWait: { state: 'checking', dueAt, estimated: false } }],
      messages: [], messagesBefore: null, approvals: [], projects: [], providers: {},
    },
  });
  await sCheck;
  assert.equal(h.$('cancelWait').hidden, true, 'cancellation withheld during checking');

  // Switch back to waiting and cancel once via sessions.stop (double click issues one Stop!).
  const sWait = h.sync();
  await until(() => ws.sent.filter(m => m.method === 'sync.open').length === 3);
  ws.emitFrame({
    v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sync.open')[2].id, result: {
      cacheEpoch: 'e1', sessionIds: ['sq'], total: 1,
      sessions: [{ id: 'sq', title: 'Quota Chat', provider: 'claude', status: 'idle', canSend: true, draft: '', draftRevision: '0', configRevision: '0', quotaWait: { state: 'waiting', dueAt, estimated: false } }],
      messages: [], messagesBefore: null, approvals: [], projects: [], providers: {},
    },
  });
  await sWait;
  assert.equal(h.$('cancelWait').hidden, false);
  h.$('cancelWait').click();
  h.$('cancelWait').click(); // duplicate click ignored while stop in flight
  await until(() => ws.sent.filter(m => m.method === 'sessions.stop').length === 1);
  assert.equal(ws.sent.filter(m => m.method === 'sessions.stop').length, 1);
  ws.emitFrame({ v: 1, type: 'response', id: ws.sent.filter(m => m.method === 'sessions.stop')[0].id, result: { stopped: true } });
});
