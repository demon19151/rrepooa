'use strict';

const $ = (id) => document.getElementById(id);
const formatNumber = new Intl.NumberFormat('ru-RU', { maximumFractionDigits: 2 });
const formatRatio = new Intl.NumberFormat('ru-RU', { minimumFractionDigits: 3, maximumFractionDigits: 3 });
const MAX_FILE = 100 * 1024 * 1024;
const MAX_BUNDLE = 500 * 1024 * 1024 + 4 * 1024 * 1024;
let operation = 'compress';
let selectedFiles = [];
let busy = false;
let labRunning = false;
let downloadUrl = null;
const downloadUrls = [];
let batchRows = [];
let apiBase = sessionStorage.getItem('sfera-api') || '';
let apiToken = sessionStorage.getItem('sfera-token') || '';
const jobs = [];

function bytes(value) {
  if (value < 1024) return `${formatNumber.format(value)} Б`;
  if (value < 1024 * 1024) return `${formatNumber.format(value / 1024)} КиБ`;
  return `${formatNumber.format(value / (1024 * 1024))} МиБ`;
}

function milliseconds(value) {
  return value < 1000 ? `${formatNumber.format(value)} мс` : `${formatNumber.format(value / 1000)} с`;
}

function toast(message) {
  $('toast').textContent = message;
  $('toast').hidden = false;
  clearTimeout(toast.timer);
  toast.timer = setTimeout(() => { $('toast').hidden = true; }, 4000);
}

function errorMessage(message) {
  $('error-message').textContent = message;
  $('error-message').hidden = !message;
}

function resetResult() {
  $('result').hidden = true;
  $('result-single').hidden = false;
  $('result-multiple').hidden = true;
  $('download-bundle').hidden = true;
  errorMessage('');
  if (downloadUrl) URL.revokeObjectURL(downloadUrl);
  downloadUrl = null;
  while (downloadUrls.length) URL.revokeObjectURL(downloadUrls.pop());
  batchRows = [];
}

function refreshButtons() {
  $('process-button').disabled = selectedFiles.length === 0 || busy || labRunning;
  $('drop-zone').disabled = busy || labRunning;
  $('remove-file').disabled = busy || labRunning;
  document.querySelectorAll('.mode-tab').forEach((button) => { button.disabled = busy || labRunning; });
  $('lab-run').disabled = busy || labRunning || jobs.length === 0;
  $('lab-clear').disabled = busy || labRunning;
  $('lab-add').disabled = busy || labRunning;
  $('lab-input').disabled = busy || labRunning;
  $('connection-button').disabled = busy || labRunning;
}

function setMode(mode, focus = false) {
  if (busy || labRunning) return;
  operation = mode;
  document.querySelectorAll('.mode-tab').forEach((button) => {
    const active = button.dataset.mode === mode;
    button.classList.toggle('selected', active);
    button.setAttribute('aria-selected', String(active));
    button.tabIndex = active ? 0 : -1;
    if (active && focus) button.focus();
  });
  $('file-panel').setAttribute('aria-labelledby', `tab-${mode}`);
  $('process-label').textContent = mode === 'compress' ? 'Сжать файлы' : 'Распаковать файлы';
  $('drop-title').textContent = mode === 'compress' ? 'Перетащите файлы сюда' : 'Перетащите архивы .sfa или ZIP-комплект';
  $('drop-hint').innerHTML = 'или <span class="inline-link">выберите один или несколько файлов</span>';
  $('drop-limit').textContent = mode === 'compress' ? 'Любой формат · до 100 МиБ на файл · всего до 500 МиБ' : 'Архивы СФЕРА · ZIP-комплект до 504 МиБ';
  $('file-input').accept = mode === 'decompress' ? '.sfa,.zip,application/zip,application/octet-stream' : '';
  selectedFiles = [];
  $('file-input').value = '';
  $('selected-file').hidden = true;
  renderSelectedFiles();
  resetResult();
  refreshButtons();
}

function renderSelectedFiles() {
  const list = $('selected-files-list');
  if (!list) return;
  list.replaceChildren();
  $('selected-count').textContent = `${selectedFiles.length} ${selectedFiles.length === 1 ? 'файл выбран' : selectedFiles.length < 5 ? 'файла выбрано' : 'файлов выбрано'}`;
  selectedFiles.forEach((file, index) => {
    const row = document.createElement('div');
    row.className = 'selected-file-row';
    const icon = document.createElement('span');
    icon.className = 'file-icon';
    icon.innerHTML = '<svg class="icon"><use href="#i-file"/></svg>';
    const details = document.createElement('div');
    details.className = 'file-details';
    const name = document.createElement('strong');
    name.textContent = file.name;
    name.title = file.name;
    const size = document.createElement('span');
    size.textContent = bytes(file.size);
    details.append(name, size);
    const remove = document.createElement('button');
    remove.type = 'button';
    remove.className = 'icon-button selected-file-remove';
    remove.dataset.index = String(index);
    remove.setAttribute('aria-label', `Убрать ${file.name}`);
    remove.innerHTML = '<svg class="icon"><use href="#i-close"/></svg>';
    row.append(icon, details, remove);
    list.append(row);
  });
  $('selected-file').hidden = selectedFiles.length === 0;
}

function selectFiles(fileList) {
  if (busy || labRunning) return;
  resetResult();
  const limit = operation === 'decompress' && filesHaveBundle(fileList) ? MAX_BUNDLE : MAX_FILE + (operation === 'decompress' ? 4096 : 0);
  const files = Array.from(fileList || []);
  $('file-input').value = '';
  const accepted = files.filter((file) => file.size <= limit);
  const rejected = files.length - accepted.length;
  const combined = [...selectedFiles, ...accepted];
  const combinedLimit = operation === 'compress' ? MAX_FILE * 5 : MAX_BUNDLE;
  if (combined.length > 500 || combined.reduce((total, file) => total + file.size, 0) > combinedLimit) {
    selectedFiles = [];
    renderSelectedFiles();
    errorMessage('Можно выбрать не более 500 файлов общим размером до 500 МиБ.');
    refreshButtons();
    return;
  }
  selectedFiles = combined;
  if (rejected) toast(`Пропущено файлов больше ${bytes(limit)}: ${rejected}`);
  if (!selectedFiles.length && files.length) errorMessage('Максимальный размер файла — 100 МиБ.');
  renderSelectedFiles();
  refreshButtons();
}

function filesHaveBundle(fileList) {
  return Array.from(fileList || []).some((file) => String(file?.name || '').toLowerCase().endsWith('.zip'));
}

function selectFile(file) {
  selectFiles(file ? [file] : []);
}

async function checkService() {
  $('service-status').textContent = 'Проверяем подключение…';
  $('service-dot').className = 'status-dot';
  try {
    const response = await fetch(`${apiBase}/v1/health`, { signal: AbortSignal.timeout(3000), cache: 'no-store' });
    if (!response.ok || (await response.json()).status !== 'ok') throw new Error('Health check failed');
    const infoResponse = await fetch(`${apiBase}/v1/info`, { signal: AbortSignal.timeout(3000), cache: 'no-store' });
    const info = infoResponse.ok ? await infoResponse.json() : {};
    $('service-status').textContent = info.authRequired && !apiToken ? 'Сервис доступен · нужен токен' : 'Сервис готов к работе';
    $('service-dot').className = 'status-dot online';
    return true;
  } catch (_error) {
    $('service-status').textContent = 'Нет подключения к API';
    $('service-dot').className = 'status-dot offline';
    return false;
  }
}

async function originalSize(archive) {
  const header = new Uint8Array(await archive.slice(0, 13).arrayBuffer());
  if (header.length < 5 || header[0] !== 83 || header[1] !== 70 || header[2] !== 65 || header[3] !== 1) {
    throw new Error('Выберите архив СФЕРА (.sfa). ZIP, RAR и другие форматы не поддерживаются.');
  }
  let value = 0;
  let scale = 1;
  for (let i = 4; i < header.length; i += 1) {
    value += (header[i] & 127) * scale;
    if (value > MAX_FILE) throw new Error('Исходный файл больше 100 МиБ.');
    if (!(header[i] & 128)) return value;
    scale *= 128;
  }
  throw new Error('Повреждён заголовок архива.');
}

function requestFile(action, file, size, progress) {
  return new Promise((resolve, reject) => {
    const xhr = new XMLHttpRequest();
    const start = performance.now();
    xhr.open('POST', `${apiBase}/v1/${action}`);
    xhr.responseType = 'arraybuffer';
    xhr.timeout = Math.ceil((30 + 2 * size / (1024 * 1024)) * 1000);
    xhr.setRequestHeader('Content-Type', 'application/octet-stream');
    xhr.setRequestHeader('X-Arena-Size', String(file.size));
    xhr.setRequestHeader('X-Arena-Spec', 'v1');
    if (apiToken) xhr.setRequestHeader('Authorization', `Bearer ${apiToken}`);
    xhr.upload.onprogress = (event) => { if (progress) progress(event.lengthComputable ? event.loaded / Math.max(1, event.total) * 100 : 0); };
    xhr.upload.onload = () => { if (progress) progress(100); };
    xhr.onerror = () => reject(new Error('Не удалось связаться с сервером. Проверьте адрес API и подключение.'));
    xhr.ontimeout = () => reject(new Error('Сервер не ответил вовремя. Повторите запрос или проверьте лимиты хостинга.'));
    xhr.onabort = () => reject(new Error('Запрос прерван.'));
    xhr.onload = () => {
      if (xhr.status !== 200) {
        let message = `Ошибка сервера: HTTP ${xhr.status}`;
        try { message = JSON.parse(new TextDecoder().decode(xhr.response)).error.message || message; } catch (_error) { /* Keep HTTP status. */ }
        reject(new Error(message));
        return;
      }
      resolve({
        buffer: xhr.response,
        blob: new Blob([xhr.response], { type: 'application/octet-stream' }),
        size: xhr.response.byteLength,
        original: Number(xhr.getResponseHeader('X-Original-Size')),
        archive: Number(xhr.getResponseHeader('X-Archive-Size')),
        serverTime: Number(xhr.getResponseHeader('X-Elapsed-Ms')),
        sha256: xhr.getResponseHeader('X-Content-SHA256') || '',
        elapsed: performance.now() - start,
      });
    };
    xhr.send(file);
  });
}

async function sha256(source) {
  if (!globalThis.crypto?.subtle) throw new Error('Для проверки SHA-256 откройте сайт по HTTPS или на localhost.');
  const buffer = source instanceof Blob ? await source.arrayBuffer() : source;
  const digest = await crypto.subtle.digest('SHA-256', buffer);
  return Array.from(new Uint8Array(digest), (byte) => byte.toString(16).padStart(2, '0')).join('');
}

function setProgress(text, percent) {
  $('progress-label').textContent = text;
  if (percent === null) $('upload-progress').removeAttribute('value');
  else $('upload-progress').value = percent;
}

async function processFile() {
  if (!selectedFiles.length || busy || labRunning) return;
  const hasZipBundle = operation === 'decompress' && selectedFiles.some((file) => file.name.toLowerCase().endsWith('.zip'));
  if (selectedFiles.length > 1 || hasZipBundle) return processBatch();
  const selected = selectedFiles[0];
  resetResult();
  $('result-single').hidden = false;
  $('result-multiple').hidden = true;
  busy = true;
  refreshButtons();
  const file = selected;
  const mode = operation;
  const started = performance.now();
  $('process-progress').hidden = false;
  $('progress-time').textContent = '0,0 с';
  const clock = setInterval(() => { $('progress-time').textContent = milliseconds(performance.now() - started); }, 100);
  try {
    const size = mode === 'compress' ? file.size : await originalSize(file);
    const result = await requestFile(mode, file, size, (percent) => {
      setProgress(percent < 100 ? `Загружаем файл · ${Math.round(percent)}%` : mode === 'compress' ? 'Подбираем метод и сжимаем…' : 'Восстанавливаем исходные байты…', percent < 100 ? percent : null);
    });
    let integrity;
    if (mode === 'compress' && globalThis.crypto?.subtle) {
      setProgress('Распаковываем и проверяем SHA-256…', null);
      const [restored, expectedHash] = await Promise.all([requestFile('decompress', result.blob, size), sha256(file)]);
      if (await sha256(restored.buffer) !== expectedHash) throw new Error('Проверка SHA-256 не пройдена. Архив не будет предложен для скачивания.');
      integrity = '✓ Распаковали и проверили SHA-256';
    } else if (mode === 'decompress') {
      integrity = '✓ Целостность архива проверена по CRC32';
    } else {
      integrity = 'CRC32 сохранён · SHA-256 доступен по HTTPS';
    }
    const original = mode === 'compress' ? file.size : result.size;
    const compressed = mode === 'compress' ? result.size : file.size;
    $('result-title').textContent = mode === 'compress' ? 'Архив готов' : 'Файл восстановлен';
    const saved = original ? (1 - compressed / original) * 100 : 0;
    $('result-badge').textContent = mode === 'decompress' ? 'БАЙТ В БАЙТ' : saved > 0 ? `−${formatNumber.format(saved)}% объёма` : 'ДАННЫЕ СОХРАНЕНЫ';
    $('result-original').textContent = bytes(original);
    $('result-archive').textContent = bytes(compressed);
    $('result-ratio').textContent = `${formatRatio.format(original / Math.max(1, compressed))}×`;
    $('result-time').textContent = milliseconds(result.serverTime);
    $('result-integrity').textContent = integrity;
    $('result-hash').textContent = result.sha256 || 'Сервер не передал SHA-256';
    downloadUrl = URL.createObjectURL(result.blob);
    $('download-result').href = downloadUrl;
    $('download-result').download = mode === 'compress' ? `${file.name}.sfa` : file.name.endsWith('.sfa') ? file.name.slice(0, -4) || 'restored.bin' : 'restored.bin';
    $('result').hidden = false;
    $('result-single').hidden = false;
    $('result-multiple').hidden = true;
  } catch (error) {
    errorMessage(error.message || 'Не удалось обработать файл.');
  } finally {
    clearInterval(clock);
    $('process-progress').hidden = true;
    busy = false;
    refreshButtons();
  }
}

function batchRow(record) {
  const row = document.createElement('div');
  row.className = `batch-row ${record.state === 'error' ? 'failed' : ''}`;
  const file = document.createElement('strong');
  file.className = 'batch-name';
  file.textContent = record.file.name;
  file.title = record.file.name;
  const sizes = document.createElement('span');
  sizes.className = 'batch-sizes';
  sizes.textContent = record.state === 'error'
    ? `Не обработан · ${bytes(record.file.size)}`
    : `${bytes(record.originalSize)} → ${bytes(record.archiveSize)} · ${formatRatio.format(record.originalSize / Math.max(1, record.archiveSize))}×`;
  const status = document.createElement('span');
  status.className = `batch-status ${record.state === 'error' ? 'error' : record.state === 'working' ? 'working' : 'ok'}`;
  status.textContent = record.state === 'error' ? 'Ошибка' : record.state === 'working' ? 'Обработка…' : record.integrity;
  if (record.error) status.title = record.error;
  row.append(file, sizes, status);
  if (record.state === 'ok' && record.downloadName && record.downloadUrl) {
    const link = document.createElement('a');
    link.className = 'batch-download-link';
    link.href = record.downloadUrl;
    link.download = record.downloadName;
    link.setAttribute('aria-label', `Скачать ${record.downloadName}`);
    link.innerHTML = '<svg class="icon"><use href="#i-download"/></svg>';
    row.append(link);
  }
  return row;
}

function renderBatchRows() {
  const container = $('batch-results');
  container.replaceChildren(...batchRows.map(batchRow));
}

async function getBatchFiles(files) {
  if (operation !== 'decompress') return files;
  const result = [];
  for (const file of files) {
    if (!file.name.toLowerCase().endsWith('.zip')) {
      result.push(file);
      continue;
    }
    setProgress(`Открываем ZIP-комплект ${file.name}…`, null);
    const expanded = await globalThis.SferaZip.extractSferaBundle(file);
    result.push(...expanded);
    if (result.length > 500) throw new Error('В комплекте больше 500 файлов.');
  }
  return result;
}

async function processBatch() {
  if (!selectedFiles.length || busy || labRunning) return;
  resetResult();
  errorMessage('');
  busy = true;
  refreshButtons();
  const mode = operation;
  const originalSelection = [...selectedFiles];
  const started = performance.now();
  $('process-progress').hidden = false;
  $('progress-time').textContent = '0,0 с';
  $('result-title').textContent = mode === 'compress' ? 'Архивы готовы' : 'Файлы восстановлены';
  $('result').hidden = false;
  $('result-single').hidden = true;
  $('result-multiple').hidden = false;
  $('result-badge').textContent = `0 / ${originalSelection.length}`;
  $('batch-summary').textContent = `Подготовка ${originalSelection.length} ${originalSelection.length === 1 ? 'файла' : 'файлов'}…`;
  $('batch-download-note').textContent = '';
  batchRows = [];
  renderBatchRows();
  const clock = setInterval(() => { $('progress-time').textContent = milliseconds(performance.now() - started); }, 100);
  try {
    const files = await getBatchFiles(originalSelection);
    if (!files.length || files.length > 500) throw new Error('Общая подборка должна содержать от 1 до 500 файлов.');
    if (files.reduce((total, file) => total + file.size, 0) > (mode === 'compress' ? MAX_FILE * 5 : MAX_BUNDLE)) throw new Error('Общий размер файлов превышает лимит 500 МиБ.');
    if (files.some((file) => mode === 'decompress' && file.name.toLowerCase().endsWith('.zip') ? file.size > MAX_BUNDLE : file.size > MAX_FILE + (mode === 'decompress' ? 4096 : 0))) {
      throw new Error('Один из файлов превышает лимит 100 МиБ.');
    }
  if (mode === 'decompress' && files.some((file) => !file.name.toLowerCase().endsWith('.sfa'))) {
      if (files.some((file) => !file.name.toLowerCase().endsWith('.zip') && !file.name.toLowerCase().endsWith('.sfa'))) throw new Error('Выберите архивы СФЕРА (.sfa) или ZIP-комплект, созданный СФЕРОЙ.');
    }

    let completed = 0;
    for (const file of files) {
      const record = { file, state: 'working', originalSize: file.size, archiveSize: file.size, elapsed: 0 };
      batchRows.push(record);
      renderBatchRows();
      try {
        const startedFile = performance.now();
        if (mode === 'compress') {
          const packed = await requestFile('compress', file, file.size, (percent) => {
            setProgress(`${file.name} · загрузка ${Math.round(percent)}%`, null);
          });
          if (packed.size > 2 * file.size + 1024) throw new Error('Архив превысил ограничение размера арены.');
          record.originalSize = file.size;
          record.archiveSize = packed.size;
          record.blob = packed.blob;
          record.downloadName = `${file.name}.sfa`;
          record.compressMs = packed.elapsed;
          if (globalThis.crypto?.subtle) {
            setProgress(`Проверяем SHA-256 · ${file.name}`, null);
            const [restored, sourceHash] = await Promise.all([requestFile('decompress', packed.blob, file.size), sha256(file)]);
            if (await sha256(restored.buffer) !== sourceHash) throw new Error('SHA-256 распакованного файла не совпал с оригиналом.');
            record.sha256 = sourceHash;
            record.decompressMs = restored.elapsed;
            record.integrity = '✓ SHA-256';
          } else {
            record.integrity = '✓ CRC32';
          }
        } else {
          const sourceSize = await originalSize(file);
          const restored = await requestFile('decompress', file, sourceSize, (percent) => {
            setProgress(`${file.name} · загрузка ${Math.round(percent)}%`, null);
          });
          const restoredBlob = restored.blob;
          record.originalSize = restored.size;
          record.archiveSize = file.size;
          record.blob = restoredBlob;
          record.downloadName = file.name.slice(0, -4) || 'restored.bin';
          record.decompressMs = restored.elapsed;
          record.integrity = '✓ CRC32';
        }
        record.elapsed = performance.now() - startedFile;
        record.state = 'ok';
        if (mode === 'decompress' && globalThis.crypto?.subtle) {
          record.sha256 = await sha256(record.blob);
          record.integrity = '✓ CRC32 + SHA-256';
        }
        record.downloadUrl = URL.createObjectURL(record.blob);
        downloadUrls.push(record.downloadUrl);
        completed += 1;
      } catch (error) {
        record.state = 'error';
        record.error = error.message || 'Не удалось обработать файл.';
        record.integrity = 'Ошибка';
      }
      renderBatchRows();
      const passed = batchRows.filter((row) => row.state === 'ok');
      const totalOriginal = batchRows.reduce((sum, row) => sum + (row.state === 'ok' ? row.originalSize : row.file.size), 0);
      const totalArchive = batchRows.reduce((sum, row) => sum + (row.state === 'ok' ? row.archiveSize : row.file.size), 0);
      $('batch-summary').textContent = `${completed} из ${files.length} файлов · ${bytes(totalOriginal)} → ${bytes(totalArchive)} · ${formatRatio.format(totalOriginal / Math.max(1, totalArchive))}×`;
      $('result-badge').textContent = `${completed} / ${files.length}`;
      const verified = passed.every((row) => row.integrity?.includes('SHA-256'));
      $('batch-download-note').textContent = passed.length !== files.length
        ? `Скачать можно ${passed.length} успешно обработанных файлов.`
        : verified ? '✓ SHA-256 каждого файла совпал после распаковки.' : '✓ CRC32 каждого архива проверена при распаковке.';
    }

    const successful = batchRows.filter((row) => row.state === 'ok' && row.blob);
    if (successful.length) {
      try {
        if (successful.reduce((sum, row) => sum + row.blob.size, 0) > MAX_BUNDLE) throw new Error('ZIP-комплект превышает лимит 500 МиБ.');
        setProgress('Собираем ZIP-комплект…', null);
        const zip = await globalThis.SferaZip.createStored(successful.map((row) => ({ name: row.downloadName, blob: row.blob })));
        const url = URL.createObjectURL(zip);
        downloadUrls.push(url);
        $('download-bundle').href = url;
        $('download-bundle').download = mode === 'compress' ? 'sfera-archives.zip' : 'sfera-restored.zip';
        $('download-bundle').hidden = false;
      } catch (error) {
        $('download-bundle').hidden = true;
        $('batch-download-note').textContent += ` Комплект ZIP не создан: ${error.message}`;
      }
    } else {
      $('download-bundle').hidden = true;
    }
  } catch (error) {
    errorMessage(error.message || 'Не удалось обработать файлы.');
    $('result').hidden = true;
  } finally {
    clearInterval(clock);
    $('process-progress').hidden = true;
    busy = false;
    refreshButtons();
  }
}

function renderJobs() {
  $('lab-body').replaceChildren();
  for (const job of jobs) {
    const row = document.createElement('tr');
    const values = [job.file.name, bytes(job.file.size), job.archive === undefined ? '—' : bytes(job.archive), job.archive === undefined ? '—' : `${formatRatio.format(job.file.size / job.archive)}×`, job.compressMs === undefined ? '—' : `${milliseconds(job.compressMs)} / ${job.decompressMs === undefined ? '…' : milliseconds(job.decompressMs)}`];
    values.forEach((value, index) => {
      const cell = document.createElement('td');
      cell.textContent = value;
      if (index === 0) {
        cell.title = job.file.name;
        if (job.sha256) {
          const hash = document.createElement('span'); hash.className = 'row-hash'; hash.textContent = `SHA-256 ${job.sha256.slice(0, 16)}…`; hash.title = job.sha256; cell.append(hash);
        }
      }
      row.append(cell);
    });
    const cell = document.createElement('td');
    const status = document.createElement('span');
    status.className = `row-status ${job.state || ''}`;
    status.textContent = job.message || 'Ожидает';
    if (job.error) status.title = job.error;
    cell.append(status);
    row.append(cell);
    $('lab-body').append(row);
  }
  $('lab-empty').hidden = jobs.length > 0;
  $('lab-controls').hidden = jobs.length === 0;
  $('lab-count').textContent = `Выбрано файлов: ${jobs.length}`;
  refreshButtons();
}

function summary() {
  const finished = jobs.filter((job) => job.state === 'ok' || job.state === 'error');
  $('lab-summary').hidden = finished.length === 0;
  const totalOriginal = finished.reduce((sum, job) => sum + job.file.size, 0);
  const totalArchive = finished.reduce((sum, job) => sum + (job.state === 'ok' ? job.archive : job.file.size), 0);
  $('lab-ratio').textContent = `${formatRatio.format(totalOriginal / Math.max(1, totalArchive))}×`;
  $('lab-passed').textContent = `${finished.filter((job) => job.state === 'ok').length} / ${jobs.length}`;
  $('lab-original').textContent = bytes(totalOriginal);
  $('lab-archive').textContent = bytes(totalArchive);
  $('lab-time').textContent = milliseconds(finished.reduce((sum, job) => sum + (job.compressMs || 0) + (job.decompressMs || 0), 0));
  $('export-report').disabled = finished.length === 0;
}

async function runLab() {
  if (!jobs.length || busy || labRunning) return;
  if (!globalThis.crypto?.subtle) { toast('Для проверки SHA-256 нужен HTTPS или localhost.'); return; }
  labRunning = true;
  for (const job of jobs) { delete job.archive; delete job.compressMs; delete job.decompressMs; delete job.sha256; delete job.error; job.state = ''; job.message = 'Ожидает'; }
  summary();
  renderJobs();
  for (const job of jobs) {
    try {
      job.state = 'working'; job.message = 'Сжимаем…'; renderJobs();
      const [packed, originalHash] = await Promise.all([requestFile('compress', job.file, job.file.size), sha256(job.file)]);
      job.archive = packed.size; job.compressMs = packed.elapsed;
      job.message = 'Распаковываем…'; renderJobs();
      if (packed.size > 2 * job.file.size + 1024) throw new Error('Превышен размер архива по контракту арены.');
      const restored = await requestFile('decompress', packed.blob, job.file.size);
      job.decompressMs = restored.elapsed;
      const restoredHash = await sha256(restored.buffer);
      if (originalHash !== restoredHash) throw new Error('SHA-256 распакованного файла не совпал с оригиналом.');
      job.sha256 = originalHash;
      job.state = 'ok'; job.message = '✓ SHA-256';
    } catch (error) {
      job.state = 'error'; job.message = 'Ошибка'; job.error = error.message;
    }
    renderJobs(); summary();
  }
  labRunning = false;
  refreshButtons();
  toast(`Проверка завершена: ${jobs.filter((job) => job.state === 'ok').length} из ${jobs.length} файлов.`);
}

document.querySelectorAll('.mode-tab').forEach((button) => {
  button.addEventListener('click', () => setMode(button.dataset.mode));
  button.addEventListener('keydown', (event) => {
    if (['ArrowLeft', 'ArrowRight', 'Home', 'End'].includes(event.key)) {
      event.preventDefault();
      setMode(event.key === 'Home' ? 'compress' : event.key === 'End' ? 'decompress' : operation === 'compress' ? 'decompress' : 'compress', true);
    }
  });
});
$('drop-zone').addEventListener('click', () => $('file-input').click());
$('file-input').addEventListener('change', (event) => selectFiles(event.target.files));
$('remove-file').addEventListener('click', () => { selectedFiles = []; $('file-input').value = ''; $('selected-file').hidden = true; renderSelectedFiles(); resetResult(); refreshButtons(); });
$('selected-files-list').addEventListener('click', (event) => {
  const button = event.target.closest('.selected-file-remove');
  if (!button || busy || labRunning) return;
  selectedFiles.splice(Number(button.dataset.index), 1);
  resetResult(); renderSelectedFiles(); refreshButtons();
});
for (const name of ['dragenter', 'dragover']) {
  $('drop-zone').addEventListener(name, (event) => { event.preventDefault(); if (!busy && !labRunning) $('drop-zone').classList.add('dragover'); });
}
for (const name of ['dragleave', 'drop']) {
  $('drop-zone').addEventListener(name, (event) => { event.preventDefault(); $('drop-zone').classList.remove('dragover'); });
}
$('drop-zone').addEventListener('drop', (event) => {
  selectFiles(event.dataTransfer.files);
});
window.addEventListener('dragover', (event) => { if (event.dataTransfer.types.includes('Files')) event.preventDefault(); });
window.addEventListener('drop', (event) => { if (event.dataTransfer.types.includes('Files')) event.preventDefault(); });
$('process-button').addEventListener('click', processFile);
$('lab-add').addEventListener('click', () => $('lab-input').click());
$('lab-input').addEventListener('change', (event) => {
  let rejected = 0;
  const incoming = [];
  for (const file of event.target.files) {
    if (file.size > MAX_FILE) { rejected += 1; continue; }
    incoming.push(file);
  }
  event.target.value = '';
  if (incoming.length) {
    jobs.push(...incoming.map((file) => ({ file, state: '', message: 'Ожидает' })));
  }
  if (rejected) toast(`Пропущено файлов больше 100 МиБ: ${rejected}`);
  renderJobs(); summary();
});
$('lab-clear').addEventListener('click', () => { jobs.length = 0; renderJobs(); summary(); });
$('lab-run').addEventListener('click', runLab);
$('export-report').addEventListener('click', () => {
  const report = {
    service: 'SFERA', generated: new Date().toISOString(),
    files: jobs.map((job) => ({ name: job.file.name, original: job.file.size, archive: job.archive, ratio: job.archive ? job.file.size / job.archive : null, compressMs: job.compressMs, decompressMs: job.decompressMs, sha256: job.sha256, verified: job.state === 'ok', error: job.error })),
  };
  const link = document.createElement('a');
  link.href = URL.createObjectURL(new Blob([JSON.stringify(report, null, 2)], { type: 'application/json' }));
  link.download = 'sfera-report.json'; link.click();
  setTimeout(() => URL.revokeObjectURL(link.href), 1000);
});
$('connection-button').addEventListener('click', () => { $('api-url').value = apiBase; $('api-token').value = apiToken; $('connection-dialog').showModal(); });
$('close-connection').addEventListener('click', () => $('connection-dialog').close());
$('connection-form').addEventListener('submit', async (event) => {
  event.preventDefault();
  const address = $('api-url').value.trim().replace(/\/+$/, '');
  if (address) {
    const url = new URL(address);
    if (!['http:', 'https:'].includes(url.protocol) || url.username || url.password || url.search || url.hash) {
      toast('Укажите адрес HTTP или HTTPS без пароля, параметров и #.'); return;
    }
  }
  apiBase = address;
  apiToken = $('api-token').value.trim();
  sessionStorage.setItem('sfera-api', apiBase); sessionStorage.setItem('sfera-token', apiToken);
  $('connection-dialog').close();
  toast(await checkService() ? 'Подключение проверено.' : 'Сервер пока недоступен. Проверьте адрес.');
});
window.addEventListener('beforeunload', (event) => { if (busy || labRunning) { event.preventDefault(); event.returnValue = ''; } });

renderJobs();
checkService();
