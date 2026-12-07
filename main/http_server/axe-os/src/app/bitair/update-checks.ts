// Browser-side checks for Bitair firmware updates (docs/updates.md).
//
// The device UI is served over plain http from a LAN address, which is not a
// secure context, so crypto.subtle is unavailable. A small SHA-256 is
// implemented here instead (about 50 ms for a 3 MB image).

// Same marker the firmware looks for (main/bitair/bitair_ota_logic.h).
export const IMAGE_MARKER = 'ESP-MINER-BITAIR-OTA-IMAGE-V1';
export const STOCK_PROJECT = 'bitair-miner';
export const OUR_PROJECT = 'esp-miner';
export const DEFAULT_UPDATE_REPO = 'vortexopenclaw/axeair';
export const RELEASE_ASSET = 'esp-miner.bin';
export const SUMS_ASSET = 'SHA256SUMS';

const K = new Uint32Array([
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
]);

export function sha256Hex(data: Uint8Array): string {
  const h = new Uint32Array([0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19]);
  const len = data.length;
  const total = ((len + 9 + 63) >> 6) << 6;
  const buf = new Uint8Array(total);
  buf.set(data);
  buf[len] = 0x80;
  const view = new DataView(buf.buffer);
  const bits = len * 8;
  view.setUint32(total - 8, Math.floor(bits / 0x100000000));
  view.setUint32(total - 4, bits >>> 0);
  const w = new Uint32Array(64);
  for (let off = 0; off < total; off += 64) {
    for (let i = 0; i < 16; i++) w[i] = view.getUint32(off + i * 4);
    for (let i = 16; i < 64; i++) {
      const a = w[i - 15], b = w[i - 2];
      const s0 = ((a >>> 7) | (a << 25)) ^ ((a >>> 18) | (a << 14)) ^ (a >>> 3);
      const s1 = ((b >>> 17) | (b << 15)) ^ ((b >>> 19) | (b << 13)) ^ (b >>> 10);
      w[i] = (w[i - 16] + s0 + w[i - 7] + s1) | 0;
    }
    let a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (let i = 0; i < 64; i++) {
      const S1 = ((e >>> 6) | (e << 26)) ^ ((e >>> 11) | (e << 21)) ^ ((e >>> 25) | (e << 7));
      const ch = (e & f) ^ (~e & g);
      const t1 = (k + S1 + ch + K[i] + w[i]) | 0;
      const S0 = ((a >>> 2) | (a << 30)) ^ ((a >>> 13) | (a << 19)) ^ ((a >>> 22) | (a << 10));
      const maj = (a & b) ^ (a & c) ^ (b & c);
      const t2 = (S0 + maj) | 0;
      k = g; g = f; f = e; e = (d + t1) | 0; d = c; c = b; b = a; a = (t1 + t2) | 0;
    }
    h[0] = (h[0] + a) | 0; h[1] = (h[1] + b) | 0; h[2] = (h[2] + c) | 0; h[3] = (h[3] + d) | 0;
    h[4] = (h[4] + e) | 0; h[5] = (h[5] + f) | 0; h[6] = (h[6] + g) | 0; h[7] = (h[7] + k) | 0;
  }
  return Array.from(h, x => (x >>> 0).toString(16).padStart(8, '0')).join('');
}

// "<64 hex>  <name>" lines (sha256sum format, optional '*' for binary mode).
export function parseSha256Sums(text: string): Map<string, string> {
  const out = new Map<string, string>();
  for (const raw of text.split(/\r?\n/)) {
    const m = /^([0-9a-fA-F]{64})\s+\*?(.+?)\s*$/.exec(raw);
    if (m) out.set(m[2].replace(/^\.\//, ''), m[1].toLowerCase());
  }
  return out;
}

export interface AppDesc {
  ok: boolean;
  chipId: number;
  project: string;
  version: string;
}

function cstr(bytes: Uint8Array, off: number, len: number): string {
  let s = '';
  for (let i = 0; i < len; i++) {
    const c = bytes[off + i];
    if (c === 0 || c === undefined) break;
    s += c >= 0x20 && c < 0x7f ? String.fromCharCode(c) : '?';
  }
  return s;
}

// ESP image header (24 bytes) + segment header (8) + esp_app_desc_t.
export function parseAppDesc(bytes: Uint8Array): AppDesc {
  const bad: AppDesc = { ok: false, chipId: -1, project: '', version: '' };
  if (bytes.length < 32 + 112 || bytes[0] !== 0xe9) return bad;
  const chipId = bytes[12] | (bytes[13] << 8);
  const magic = (bytes[32] | (bytes[33] << 8) | (bytes[34] << 16) | (bytes[35] << 24)) >>> 0;
  if (magic !== 0xabcd5432) return { ...bad, chipId };
  return { ok: chipId === 9, chipId, version: cstr(bytes, 48, 32), project: cstr(bytes, 80, 32) };
}

// Same rule as bitair_img_version_looks_ours() in bitair_ota_logic.c:
// v<major>.<minor>.<patch>, then optionally '-' and anything (git describe).
// Both sides run the cases in version-looks-ours.vectors.json.
export function versionLooksOurs(v: string): boolean {
  if (!v || v[0] !== 'v' || !/^[0-9]$/.test(v[1] ?? '')) return false;
  let dots = 0;
  for (let i = 1; i < v.length && v[i] !== '-'; i++) {
    if (v[i] === '.') dots++;
    else if (!/^[0-9]$/.test(v[i])) return false;
  }
  return dots === 2;
}

export function containsMarker(bytes: Uint8Array): boolean {
  const m = new TextEncoder().encode(IMAGE_MARKER);
  const first = m[0];
  outer: for (let i = bytes.indexOf(first); i >= 0 && i <= bytes.length - m.length; i = bytes.indexOf(first, i + 1)) {
    for (let j = 1; j < m.length; j++) {
      if (bytes[i + j] !== m[j]) continue outer;
    }
    return true;
  }
  return false;
}

export type ImageKind = 'ours' | 'stock' | 'foreign' | 'invalid';

export interface ImageCheck {
  kind: ImageKind;
  desc: AppDesc;
  message: string;
}

export function checkImage(bytes: Uint8Array): ImageCheck {
  const desc = parseAppDesc(bytes);
  if (!desc.ok) {
    return { kind: 'invalid', desc, message: 'Not an ESP32-S3 firmware image.' };
  }
  if (desc.project === STOCK_PROJECT) {
    return { kind: 'stock', desc, message: `Heatbit stock firmware ${desc.version}. Use Settings > Return to Heatbit firmware instead.` };
  }
  if (desc.project === OUR_PROJECT && versionLooksOurs(desc.version) && containsMarker(bytes)) {
    return { kind: 'ours', desc, message: `${desc.project} ${desc.version}` };
  }
  if (desc.project === OUR_PROJECT && !containsMarker(bytes)) {
    return { kind: 'foreign', desc, message: `${desc.version} is upstream ESP-Miner, not a Bitair build. It would not drive the purifier.` };
  }
  return { kind: 'foreign', desc, message: `Not a build of this firmware (${desc.project} ${desc.version}).` };
}

export function repoValid(repo: string | undefined | null): boolean {
  return !!repo && /^[A-Za-z0-9](?:[A-Za-z0-9-]{0,37}[A-Za-z0-9])?\/[A-Za-z0-9._-]{1,100}$/.test(repo) && !/\/\.\.?$/.test(repo);
}

// Release notes as shown in the Update page modal: the first heading is
// dropped when it repeats the release name (the modal shows it already), and
// "this repository" names the repository, because on the device it isn't
// obvious which one is meant.
export function prepareReleaseNotes(body: string | null | undefined, name: string | null | undefined, repo: string): string {
  let text = (body ?? '').replace(/^\uFEFF/, '');
  const m = text.match(/^\s*#{1,6}\s+(.+?)\s*(\r?\n|$)/);
  if (m && name && m[1].trim() === name.trim()) {
    text = text.slice(m[0].length).replace(/^(\s*\r?\n)+/, '');
  }
  if (repoValid(repo)) {
    text = text.replace(/\bthis repository\b/g, `the ${repo} repository on GitHub`);
  }
  return text;
}

// Which firmware a slot on the Update page holds: AxeAir builds use the git
// describe version (v...), Heatbit stock firmware a plain 0.0.N version.
export type SlotKind = 'axeair' | 'heatbit-stock' | 'other' | 'empty';
export function slotKind(version: string | null | undefined, label: string, stockSlot?: string): SlotKind {
  if (!version) return 'empty';
  if (versionLooksOurs(version)) return 'axeair';
  if ((stockSlot && label === stockSlot) || /^\d+\.\d+\.\d+$/.test(version)) return 'heatbit-stock';
  return 'other';
}
