'use strict';

(() => {
  const encoder = new TextEncoder();
  const decoder = new TextDecoder('utf-8', { fatal: true });
  const MAX_ENTRIES = 500;
  const MAX_FILE = 100 * 1024 * 1024;
  const MAX_TOTAL = 504 * 1024 * 1024;
  const crcTable = new Uint32Array(256);
  for (let i = 0; i < 256; i += 1) {
    let value = i;
    for (let bit = 0; bit < 8; bit += 1) value = (value >>> 1) ^ ((value & 1) ? 0xedb88320 : 0);
    crcTable[i] = value >>> 0;
  }

  function safeName(name) {
    const leaf = String(name).replace(/\\/g, '/').split('/').pop().replace(/[\u0000-\u001f\u007f]/g, '').trim();
    if (!leaf || leaf === '.' || leaf === '..') throw new Error('В ZIP найден файл без безопасного имени.');
    if (encoder.encode(leaf).length > 1024) throw new Error('Имя файла в ZIP длиннее 1024 байт.');
    return leaf;
  }

  function uniqueNames(entries) {
    const used = new Set();
    return entries.map((entry) => {
      const original = safeName(entry.name);
      let name = original;
      let counter = 2;
      const dot = original.lastIndexOf('.');
      const stem = dot > 0 ? original.slice(0, dot) : original;
      const extension = dot > 0 ? original.slice(dot) : '';
      while (used.has(name.toLocaleLowerCase('en-US'))) name = `${stem} (${counter++})${extension}`;
      used.add(name.toLocaleLowerCase('en-US'));
      return { ...entry, name };
    });
  }

  async function crc32(blob) {
    let crc = 0xffffffff;
    for (let offset = 0; offset < blob.size; offset += 256 * 1024) {
      const chunk = new Uint8Array(await blob.slice(offset, offset + 256 * 1024).arrayBuffer());
      for (const byte of chunk) crc = crcTable[(crc ^ byte) & 255] ^ (crc >>> 8);
    }
    return (crc ^ 0xffffffff) >>> 0;
  }

  async function createStored(input) {
    if (!input.length || input.length > MAX_ENTRIES) throw new Error(`ZIP должен содержать от 1 до ${MAX_ENTRIES} файлов.`);
    const entries = uniqueNames(input);
    if (entries.reduce((sum, entry) => sum + entry.blob.size, 0) > MAX_TOTAL) throw new Error('Общий размер файлов ZIP превышает 500 МиБ.');
    const localParts = [];
    const centralParts = [];
    let offset = 0;
    let total = 22;
    for (const entry of entries) {
      const blob = entry.blob instanceof Blob ? entry.blob : new Blob([entry.blob]);
      if (blob.size > 0xffffffff || offset + blob.size > 0xffffffff) throw new Error('Комплект ZIP превышает 4 ГиБ.');
      const nameBytes = encoder.encode(entry.name);
      const crc = await crc32(blob);

      const local = new Uint8Array(30 + nameBytes.length);
      const localView = new DataView(local.buffer);
      localView.setUint32(0, 0x04034b50, true);
      localView.setUint16(4, 20, true);
      localView.setUint16(6, 0x0800, true);
      localView.setUint16(8, 0, true);
      localView.setUint16(10, 0, true);
      localView.setUint16(12, 33, true);
      localView.setUint32(14, crc, true);
      localView.setUint32(18, blob.size, true);
      localView.setUint32(22, blob.size, true);
      localView.setUint16(26, nameBytes.length, true);
      localView.setUint16(28, 0, true);
      local.set(nameBytes, 30);
      localParts.push(local, blob);

      const central = new Uint8Array(46 + nameBytes.length);
      const centralView = new DataView(central.buffer);
      centralView.setUint32(0, 0x02014b50, true);
      centralView.setUint16(4, 20, true);
      centralView.setUint16(6, 20, true);
      centralView.setUint16(8, 0x0800, true);
      centralView.setUint16(10, 0, true);
      centralView.setUint16(12, 0, true);
      centralView.setUint16(14, 33, true);
      centralView.setUint32(16, crc, true);
      centralView.setUint32(20, blob.size, true);
      centralView.setUint32(24, blob.size, true);
      centralView.setUint16(28, nameBytes.length, true);
      centralView.setUint16(30, 0, true);
      centralView.setUint16(32, 0, true);
      centralView.setUint16(34, 0, true);
      centralView.setUint16(36, 0, true);
      centralView.setUint32(38, 0, true);
      centralView.setUint32(42, offset, true);
      central.set(nameBytes, 46);
      centralParts.push(central);
      offset += local.length + blob.size;
      total += local.length + blob.size + central.length;
    }
    if (offset + centralParts.reduce((sum, part) => sum + part.length, 0) > 0xffffffff) throw new Error('Комплект ZIP превышает 4 ГиБ.');

    const directorySize = centralParts.reduce((sum, part) => sum + part.length, 0);
    const end = new Uint8Array(22);
    const endView = new DataView(end.buffer);
    endView.setUint32(0, 0x06054b50, true);
    endView.setUint16(4, 0, true);
    endView.setUint16(6, 0, true);
    endView.setUint16(8, entries.length, true);
    endView.setUint16(10, entries.length, true);
    endView.setUint32(12, directorySize, true);
    endView.setUint32(16, offset, true);
    endView.setUint16(20, 0, true);
    return new Blob([...localParts, ...centralParts, end], { type: 'application/zip' });
  }

  async function extractSferaBundle(blob) {
    if (blob.size < 22) throw new Error('Файл ZIP слишком короткий.');
    const tailStart = Math.max(0, blob.size - 65557);
    const tail = new DataView(await blob.slice(tailStart).arrayBuffer());
    let endOffset = -1;
    for (let i = tail.byteLength - 22; i >= Math.max(0, tail.byteLength - 65557); i -= 1) {
      if (tail.getUint32(i, true) === 0x06054b50) { endOffset = i; break; }
    }
    if (endOffset < 0) throw new Error('ZIP не содержит таблицу файлов SFERA. ZIP64 не поддерживается.');
    const disk = tail.getUint16(endOffset + 4, true);
    const centralDisk = tail.getUint16(endOffset + 6, true);
    const diskEntries = tail.getUint16(endOffset + 8, true);
    const count = tail.getUint16(endOffset + 10, true);
    const directorySize = tail.getUint32(endOffset + 12, true);
    const directoryOffset = tail.getUint32(endOffset + 16, true);
    const commentLength = tail.getUint16(endOffset + 20, true);
    if (disk || centralDisk || diskEntries !== count || count < 1 || count > MAX_ENTRIES || endOffset + 22 + commentLength !== tail.byteLength) {
      throw new Error('Некорректная или слишком большая таблица файлов ZIP.');
    }
    if (directorySize > 2 * 1024 * 1024 || directoryOffset + directorySize > tailStart + endOffset || directoryOffset + directorySize > blob.size) {
      throw new Error('Таблица файлов ZIP повреждена или превышает лимит.');
    }
    const directory = new DataView(await blob.slice(directoryOffset, directoryOffset + directorySize).arrayBuffer());
    let position = 0;
    let total = 0;
    const extracted = [];
    for (let index = 0; index < count; index += 1) {
      if (position + 46 > directory.byteLength || directory.getUint32(position, true) !== 0x02014b50) {
        throw new Error('Некорректная запись в таблице ZIP.');
      }
      const flags = directory.getUint16(position + 8, true);
      const method = directory.getUint16(position + 10, true);
      const expectedCrc = directory.getUint32(position + 16, true);
      const compressedSize = directory.getUint32(position + 20, true);
      const size = directory.getUint32(position + 24, true);
      const nameLength = directory.getUint16(position + 28, true);
      const extraLength = directory.getUint16(position + 30, true);
      const commentSize = directory.getUint16(position + 32, true);
      const startDisk = directory.getUint16(position + 34, true);
      const localOffset = directory.getUint32(position + 42, true);
      const recordEnd = position + 46 + nameLength + extraLength + commentSize;
      if (recordEnd > directory.byteLength || startDisk !== 0 || !(flags & 0x0800) || (flags & 1) || method !== 0 || size !== compressedSize) {
        throw new Error('Поддерживаются только несжатые UTF-8 комплекты ZIP, созданные СФЕРОЙ.');
      }
      let name;
      try { name = safeName(decoder.decode(new Uint8Array(directory.buffer, directory.byteOffset + position + 46, nameLength))); }
      catch (_error) { throw new Error('В ZIP найдено некорректное имя файла.'); }
      if (!name.toLowerCase().endsWith('.sfa')) throw new Error('Выберите ZIP-комплект архивов СФЕРА (.sfa).');
      total += size;
      if (total > MAX_TOTAL || size > MAX_FILE + 4096) throw new Error('Общий размер файлов ZIP превышает 500 МиБ.');
      if (localOffset + 30 > directoryOffset || localOffset + 30 > blob.size) throw new Error('Смещение записи ZIP выходит за границы файла.');
      const local = new DataView(await blob.slice(localOffset, localOffset + 30).arrayBuffer());
      if (local.getUint32(0, true) !== 0x04034b50 || local.getUint16(8, true) !== 0) throw new Error('Повреждён локальный заголовок ZIP.');
      const localNameLength = local.getUint16(26, true);
      const localExtraLength = local.getUint16(28, true);
      const dataOffset = localOffset + 30 + localNameLength + localExtraLength;
      if (localNameLength !== nameLength || localOffset + 30 + localNameLength > blob.size) throw new Error('Имя файла в заголовках ZIP не совпадает.');
      const localName = new Uint8Array(await blob.slice(localOffset + 30, localOffset + 30 + localNameLength).arrayBuffer());
      const centralName = new Uint8Array(directory.buffer, directory.byteOffset + position + 46, nameLength);
      if (localName.some((byte, i) => byte !== centralName[i])) throw new Error('Имя файла в заголовках ZIP не совпадает.');
      if (dataOffset + size > directoryOffset || dataOffset + size > blob.size) throw new Error('Содержимое записи ZIP обрезано.');
      const entry = blob.slice(dataOffset, dataOffset + size, 'application/octet-stream');
      if (await crc32(entry) !== expectedCrc || local.getUint32(14, true) !== expectedCrc || local.getUint32(18, true) !== size || local.getUint32(22, true) !== size) {
        throw new Error(`Контрольная сумма ZIP не совпала: ${name}`);
      }
      extracted.push(new File([entry], name, { type: 'application/octet-stream' }));
      position = recordEnd;
    }
    if (position !== directory.byteLength) throw new Error('В таблице ZIP есть лишние данные.');
    return extracted;
  }

  globalThis.SferaZip = Object.freeze({ createStored, extractSferaBundle, safeName, crc32 });
  if (typeof module !== 'undefined' && module.exports) module.exports = globalThis.SferaZip;
})();
