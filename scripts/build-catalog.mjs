import fs from 'node:fs';
import path from 'node:path';

const ROOT = process.cwd();
const FIRMWARE_DIR = path.join(ROOT, 'firmware');
const DIST_DIR = path.join(ROOT, 'dist');
const TOOLS_DIR = path.join(ROOT, 'tools');

const FLASH_EXTS = new Set(['.hex', '.bin', '.eep']);

function parseIntelHexSize(content) {
  let totalBytes = 0;
  let lineNo = 0;
  for (const raw of content.split(/\r?\n/)) {
    const line = raw.trim();
    if (!line) continue;
    lineNo++;
    if (!line.startsWith(':')) {
      throw new Error(`Invalid Intel HEX at line ${lineNo}: missing ':'`);
    }
    const bytes = [];
    for (let i = 1; i < line.length; i += 2) {
      const v = parseInt(line.slice(i, i + 2), 16);
      if (Number.isNaN(v)) throw new Error(`Invalid HEX byte at line ${lineNo}`);
      bytes.push(v);
    }
    const sum = bytes.reduce((a, b) => a + b, 0) & 0xff;
    if (sum !== 0) {
      throw new Error(`Intel HEX checksum mismatch at line ${lineNo}`);
    }
    const len = bytes[0];
    const type = bytes[3];
    if (type === 0x00) totalBytes += len;
  }
  return totalBytes;
}

function copyDir(src, dest, skipPrefix = null, allowedExts = null) {
  if (!fs.existsSync(src)) return;
  fs.mkdirSync(dest, { recursive: true });
  for (const entry of fs.readdirSync(src, { withFileTypes: true })) {
    if (skipPrefix && entry.name.startsWith(skipPrefix)) continue;
    if (entry.name.startsWith('.')) continue;
    const s = path.join(src, entry.name);
    const d = path.join(dest, entry.name);
    if (entry.isDirectory()) {
      copyDir(s, d, null, allowedExts);
    } else {
      if (allowedExts && !allowedExts.has(path.extname(entry.name).toLowerCase())) continue;
      fs.copyFileSync(s, d);
    }
  }
}

function build() {
  if (!fs.existsSync(FIRMWARE_DIR)) {
    throw new Error('Missing firmware/ directory');
  }

  const projects = [];
  const entries = fs.readdirSync(FIRMWARE_DIR, { withFileTypes: true });

  for (const entry of entries) {
    if (!entry.isDirectory()) continue;
    if (entry.name.startsWith('_') || entry.name.startsWith('.')) continue;

    const projDir = path.join(FIRMWARE_DIR, entry.name);
    const infoPath = path.join(projDir, 'info.json');
    let info = {
      code: entry.name,
      name: entry.name,
      mcu: 'Chưa khai báo',
      version: 'v1.0',
      updatedAt: new Date().toISOString().slice(0, 10),
      files: []
    };

    if (fs.existsSync(infoPath)) {
      info = { ...info, ...JSON.parse(fs.readFileSync(infoPath, 'utf8')) };
    }

    const declaredMap = new Map();
    if (Array.isArray(info.files)) {
      for (const f of info.files) {
        if (f && f.filename) declaredMap.set(f.filename, f);
      }
    }

    const diskFiles = fs.readdirSync(projDir, { withFileTypes: true })
      .filter((f) => f.isFile() && FLASH_EXTS.has(path.extname(f.name).toLowerCase()))
      .map((f) => f.name)
      .sort();

    const filesOut = [];
    for (const filename of diskFiles) {
      const full = path.join(projDir, filename);
      const stat = fs.statSync(full);
      const ext = path.extname(filename).toLowerCase();
      let flashBytes = stat.size;
      if (ext === '.hex') {
        const text = fs.readFileSync(full, 'utf8');
        flashBytes = parseIntelHexSize(text);
      }
      const meta = declaredMap.get(filename) || {};
      filesOut.push({
        filename,
        label: meta.label || filename,
        description: meta.description || '',
        ext: ext.replace('.', '').toUpperCase(),
        fileSize: stat.size,
        flashBytes,
        url: `firmware/${encodeURIComponent(entry.name)}/${encodeURIComponent(filename)}`
      });
    }

    projects.push({
      folder: entry.name,
      code: info.code || entry.name,
      aliases: Array.isArray(info.aliases) ? info.aliases : [],
      name: info.name || entry.name,
      category: info.category || 'Chung',
      mcu: info.mcu || 'Khác',
      package: info.package || '',
      clock: info.clock || '',
      programmer: info.programmer || '',
      version: info.version || 'v1.0',
      updatedAt: info.updatedAt || '',
      fuses: info.fuses || null,
      ispPinout: info.ispPinout || '',
      behavior: info.behavior || '',
      notes: Array.isArray(info.notes) ? info.notes : [],
      tags: Array.isArray(info.tags) ? info.tags : [],
      toolUrl: info.toolUrl || '',
      toolLabel: info.toolLabel || '',
      patchConfig: info.patchConfig || null,
      files: filesOut
    });
  }

  projects.sort((a, b) => (b.updatedAt || '').localeCompare(a.updatedAt || '') || a.code.localeCompare(b.code));

  const catalog = {
    generatedAt: new Date().toISOString(),
    projectCount: projects.length,
    fileCount: projects.reduce((sum, p) => sum + p.files.length, 0),
    projects
  };

  // Prepare clean dist/ output
  fs.rmSync(DIST_DIR, { recursive: true, force: true });
  fs.mkdirSync(DIST_DIR, { recursive: true });
  fs.copyFileSync(path.join(ROOT, 'index.html'), path.join(DIST_DIR, 'index.html'));
  copyDir(TOOLS_DIR, path.join(DIST_DIR, 'tools'));
  /* Only publish compiled flash binaries (.hex/.bin/.eep); keep source files private in GitHub */
  copyDir(FIRMWARE_DIR, path.join(DIST_DIR, 'firmware'), '_', FLASH_EXTS);

  const jsonStr = JSON.stringify(catalog, null, 2) + '\n';
  fs.writeFileSync(path.join(DIST_DIR, 'catalog.json'), jsonStr, 'utf8');
  fs.writeFileSync(path.join(ROOT, 'catalog.json'), jsonStr, 'utf8');

  console.log(`Built catalog: ${catalog.projectCount} projects, ${catalog.fileCount} firmware files -> dist/`);
}

build();
