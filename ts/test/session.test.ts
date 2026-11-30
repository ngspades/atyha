import { test } from 'node:test';
import assert from 'node:assert/strict';
import { Host, join, JoinError, memoryHub, generateCode, parseCode, displayCode, ALPHABET } from '../src/index.ts';

test('codes', () => {
  for (let i = 0; i < 200; i++) {
    const c = generateCode();
    assert.equal(c.length, 8);
    for (const ch of c) assert.ok(ALPHABET.includes(ch));
    assert.equal(parseCode(displayCode(c)), c);
  }
  assert.equal(parseCode('hk4m 7trw'), 'HK4M7TRW');
  assert.equal(parseCode('myapp://HK4M-7TRW'), 'HK4M7TRW');
  assert.equal(parseCode('HK4M-7TR'), null);
  assert.equal(parseCode('HK4M-7TR0'), null); // 0 is not in the alphabet
  assert.equal(parseCode('HK4M-7TRG'), null); // nor is G
});

function room(password: string, reply: (sdp: string) => { sdp: string } | { reject: string } = (sdp) => ({ sdp: 'answer to ' + sdp })) {
  const bus = memoryHub();
  const host = new Host({ app: 'test', password, bus, meta: { name: 'room' }, ice: [{ urls: 'stun:example.org' }], onOffer: ({ sdp }) => reply(sdp) });
  return { bus, host };
}

test('right password: the answer comes back, with the host ICE and meta', async () => {
  const { bus, host } = room('123');
  let seenIce: unknown;
  const r = await join({
    app: 'test',
    code: displayCode(host.code).toLowerCase(),
    password: '123',
    bus,
    meta: { player: 'p' },
    makeOffer: async (ice) => {
      seenIce = ice;
      return 'OFFER';
    },
  });
  assert.equal(r.sdp, 'answer to OFFER');
  assert.deepEqual(r.hostMeta, { name: 'room' });
  assert.deepEqual(seenIce, [{ urls: 'stun:example.org' }]);
  host.close();
});

test('no password on either side', async () => {
  const { bus, host } = room('');
  const r = await join({ app: 'test', code: host.code, bus, makeOffer: async () => 'X' });
  assert.equal(r.sdp, 'answer to X');
  host.close();
});

test('wrong password', async () => {
  const { bus, host } = room('123');
  await assert.rejects(
    join({ app: 'test', code: host.code, password: '124', bus, makeOffer: async () => 'X' }),
    (e: JoinError) => e.code === 'wrong_password',
  );
  host.close();
});

test('another app never reaches the host', async () => {
  const { bus, host } = room('');
  await assert.rejects(
    join({ app: 'other', code: host.code, bus, timeoutMs: 300, makeOffer: async () => 'X' }),
    (e: JoinError) => e.code === 'no_room',
  );
  host.close();
});

test('rejected by the application', async () => {
  const { bus, host } = room('', () => ({ reject: 'server full' }));
  await assert.rejects(
    join({ app: 'test', code: host.code, bus, makeOffer: async () => 'X' }),
    (e: JoinError) => e.code === 'rejected' && e.message === 'server full',
  );
  host.close();
});

test('the hello budget', async () => {
  const bus = memoryHub();
  const host = new Host({ app: 'test', password: 'pw', bus, helloBudget: 2, onOffer: ({ sdp }) => ({ sdp }) });
  for (const pw of ['a', 'b']) {
    await assert.rejects(join({ app: 'test', code: host.code, password: pw, bus, makeOffer: async () => 'X' }));
  }
  // the right password, but the budget is spent: nobody answers
  await assert.rejects(
    join({ app: 'test', code: host.code, password: 'pw', bus, timeoutMs: 300, makeOffer: async () => 'X' }),
    (e: JoinError) => e.code === 'no_room',
  );
  host.close();
});
