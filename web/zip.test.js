'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const { createStored, extractSferaBundle } = require('./zip.js');

test('creates an ordinary UTF-8 ZIP and extracts independent SFERA archives', async () => {
  const input = [
    { name: 'данные one.sfa', blob: new Blob(['first']) },
    { name: 'данные two.sfa', blob: new Blob(['second']) },
  ];
  const zip = await createStored(input);
  assert.equal(zip.type, 'application/zip');
  assert.equal(new DataView(await zip.slice(0, 4).arrayBuffer()).getUint32(0, true), 0x04034b50);
  const files = await extractSferaBundle(zip);
  assert.equal(files.length, 2);
  assert.deepEqual(files.map((file) => file.name), ['данные one.sfa', 'данные two.sfa']);
  assert.deepEqual(await Promise.all(files.map((file) => file.text())), ['first', 'second']);
});

test('sanitizes path traversal and makes duplicate names unique', async () => {
  const zip = await createStored([
    { name: '../../same.sfa', blob: new Blob(['a']) },
    { name: 'C:\\private\\same.sfa', blob: new Blob(['b']) },
  ]);
  const files = await extractSferaBundle(zip);
  assert.deepEqual(files.map((file) => file.name), ['same.sfa', 'same (2).sfa']);
});

test('rejects malformed files, corrupted checksums, and unrelated ZIP contents', async () => {
  await assert.rejects(extractSferaBundle(new Blob(['not a zip'])), /короткий/);
  const zip = await createStored([{ name: 'archive.sfa', blob: new Blob(['contents']) }]);
  const damaged = new Uint8Array(await zip.arrayBuffer());
  damaged[45] ^= 0xff;
  await assert.rejects(extractSferaBundle(new Blob([damaged])), /Контрольная сумма/);
  const wrongExtension = await createStored([{ name: 'picture.png', blob: new Blob(['png']) }]);
  await assert.rejects(extractSferaBundle(wrongExtension), /\.sfa/);
});

test('rejects more entries than the supported bundle limit', async () => {
  const entries = Array.from({ length: 501 }, (_, i) => ({ name: `${i}.sfa`, blob: new Blob() }));
  await assert.rejects(createStored(entries), /от 1 до 500 файлов/);
});
