import { test } from 'node:test';
import assert from 'node:assert/strict';
import { hexToBytes, bytesToHex } from '@noble/hashes/utils.js';
import { lvCat, prependLen, transcriptIR, calculateGenerator, share, scalarMultVfy, isk } from '../src/cpace.ts';

const enc = new TextEncoder();

// draft-irtf-cfrg-cpace-21, A.1 and A.3
test('length encodings', () => {
  assert.equal(bytesToHex(prependLen(new Uint8Array(0))), '00');
  assert.equal(bytesToHex(prependLen(enc.encode('1234'))), '0431323334');
  assert.equal(bytesToHex(prependLen(new Uint8Array(128))).slice(0, 4), '8001');
  assert.equal(bytesToHex(lvCat(enc.encode('1234'), enc.encode('5'), enc.encode(''), enc.encode('678'))), '043132333401350003363738');
  assert.equal(
    bytesToHex(transcriptIR(enc.encode('123'), enc.encode('PartyA'), enc.encode('234'), enc.encode('PartyB'))),
    '03313233065061727479410332333406506172747942',
  );
});

// draft-irtf-cfrg-cpace-21, B.3 (ristretto255, SHA-512)
test('CPace ristretto255 vector', () => {
  const prs = enc.encode('Password');
  const ci = hexToBytes('0b415f696e69746961746f720b425f726573706f6e646572');
  const sid = hexToBytes('7e4b4791d6a8ef019b936c79fb7f2c57');
  const ya = hexToBytes('da3d23700a9e5699258aef94dc060dfda5ebb61f02a5ea77fad53f4ff0976d08');
  const yb = hexToBytes('d2316b454718c35362d83d69df6320f38578ed5984651435e2949762d900b80d');
  assert.equal(bytesToHex(calculateGenerator(prs, ci, sid).toBytes()), '222b6b195fe84b1652badb6f6a3ae3d24341e7306967f0b8115b40d5698c7e56');
  const A = share(prs, ci, sid, ya);
  const B = share(prs, ci, sid, yb);
  assert.equal(bytesToHex(A.Y), 'd6bac480f2c386c394efc7c47adb9925dcd2630b64f240c50f8d0eec482b9157');
  assert.equal(bytesToHex(B.Y), '3ea7e0b19560d7c0b0f5734f63b955286dfa8232b5ebe63324e2d9e7433f7258');
  const K = '80b69a8a76457ab6a4d7f887a4bf6b55a2f80ac19c333f917a05fc9887c8b40f';
  assert.equal(bytesToHex(scalarMultVfy(ya, B.Y)!), K);
  assert.equal(bytesToHex(scalarMultVfy(yb, A.Y)!), K);
  const iskA = isk(sid, scalarMultVfy(ya, B.Y)!, A.Y, enc.encode('ADa'), B.Y, enc.encode('ADb'));
  const iskB = isk(sid, scalarMultVfy(yb, A.Y)!, A.Y, enc.encode('ADa'), B.Y, enc.encode('ADb'));
  assert.deepEqual(iskA, iskB);
  assert.equal(bytesToHex(iskA), 'b69effbf61b51d56401c0f65601abe428de8206feaaf0e32198896dcae7b35cd2b38950a39dfd5d4a79164614c2984f7daa460b588c1e80c3fa2068af7900447');
});

test('identity and garbage are refused', () => {
  const y = hexToBytes('da3d23700a9e5699258aef94dc060dfda5ebb61f02a5ea77fad53f4ff0976d08');
  assert.equal(scalarMultVfy(y, new Uint8Array(32)), null);
  assert.equal(scalarMultVfy(y, new Uint8Array(32).fill(0xff)), null);
});
