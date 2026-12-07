import {
  IMAGE_MARKER, checkImage, containsMarker, parseAppDesc, parseSha256Sums, prepareReleaseNotes, repoValid, sha256Hex, slotKind,
  versionLooksOurs,
} from './update-checks';
import VERSION_VECTORS from './version-looks-ours.vectors.json';

function image(project: string, version: string, chip = 9, marker = true, size = 4096): Uint8Array {
  const b = new Uint8Array(size);
  b[0] = 0xe9;
  b[12] = chip & 0xff;
  b[13] = chip >> 8;
  b.set([0x32, 0x54, 0xcd, 0xab], 32);
  b.set(new TextEncoder().encode(version), 48);
  b.set(new TextEncoder().encode(project), 80);
  if (marker) b.set(new TextEncoder().encode(IMAGE_MARKER), 3000);
  return b;
}

describe('update checks', () => {
  it('computes SHA-256 like sha256sum', () => {
    expect(sha256Hex(new Uint8Array())).toBe('e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855');
    expect(sha256Hex(new TextEncoder().encode('abc'))).toBe('ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad');
    // two-block message
    expect(sha256Hex(new TextEncoder().encode('abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq')))
      .toBe('248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1');
    // 1,000,000 x 'a'
    expect(sha256Hex(new Uint8Array(1000000).fill(0x61)))
      .toBe('cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0');
  });

  it('parses SHA256SUMS', () => {
    const m = parseSha256Sums('E3B0C44298FC1C149AFBF4C8996FB92427AE41E4649B934CA495991B7852B855  esp-miner.bin\n' +
      'ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad *otadata-select-ota0.bin\r\ngarbage line\n');
    expect(m.get('esp-miner.bin')).toBe('e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855');
    expect(m.get('otadata-select-ota0.bin')).toBe('ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad');
    expect(m.size).toBe(2);
  });

  it('reads the app description', () => {
    const d = parseAppDesc(image('esp-miner', 'v2.15.4-air.1'));
    expect(d).toEqual({ ok: true, chipId: 9, project: 'esp-miner', version: 'v2.15.4-air.1' });
    expect(parseAppDesc(image('esp-miner', 'v2.15.4', 0)).ok).toBeFalse();
    expect(parseAppDesc(new Uint8Array(10)).ok).toBeFalse();
  });

  it('accepts only builds of this firmware', () => {
    expect(checkImage(image('esp-miner', 'v2.15.4-air.1')).kind).toBe('ours');
    expect(checkImage(image('esp-miner', 'v2.15.4-1-ga6a2ab37-dirty')).kind).toBe('ours');
    expect(checkImage(image('esp-miner', 'v2.15.4', 9, false)).kind).toBe('foreign');   // upstream
    expect(checkImage(image('esp-miner', 'v2.15.4', 9, false)).message).toContain('upstream');
    expect(checkImage(image('bitair-miner', '0.0.38', 9, false)).kind).toBe('stock');
    expect(checkImage(image('bitair-miner', '0.0.38', 9, false)).message).toContain('Return to Heatbit');
    expect(checkImage(image('other', 'v1.0.0')).kind).toBe('foreign');
    expect(checkImage(image('esp-miner', '0.0.38')).kind).toBe('foreign');
    expect(checkImage(new Uint8Array(200)).kind).toBe('invalid');
  });

  it('finds the marker anywhere', () => {
    const b = new Uint8Array(100).fill(0x45);
    b.set(new TextEncoder().encode(IMAGE_MARKER), 60);
    expect(containsMarker(b)).toBeTrue();
    expect(containsMarker(new TextEncoder().encode(IMAGE_MARKER.slice(0, -1)))).toBeFalse();
  });

  it('accepts the same versions as the firmware (shared vectors)', () => {
    const vectors = VERSION_VECTORS as [string, boolean][];
    expect(vectors.length).toBeGreaterThan(10);
    for (const [v, ours] of vectors) {
      expect(versionLooksOurs(v)).withContext(v).toBe(ours);
    }
  });

  it('drops a heading that repeats the release name and names the repository', () => {
    const body = '# AxeAir v2.15.4-air.6\n\nSee docs/web-install.md in this repository.\n';
    const out = prepareReleaseNotes(body, 'AxeAir v2.15.4-air.6', 'vortexopenclaw/axeair');
    expect(out.startsWith('See docs/web-install.md')).toBeTrue();
    expect(out).toContain('the vortexopenclaw/axeair repository on GitHub');
    expect(out).not.toContain('this repository');
    // a different first heading stays
    expect(prepareReleaseNotes('## What is new\n- x', 'AxeAir v1', 'a/b')).toContain('## What is new');
    expect(prepareReleaseNotes(undefined, 'x', 'a/b')).toBe('');
  });

  it('labels firmware slots', () => {
    expect(slotKind('v2.15.4-air.6', 'ota_1', 'factory')).toBe('axeair');
    expect(slotKind('0.0.30', 'factory', 'factory')).toBe('heatbit-stock');
    expect(slotKind('0.0.38', 'ota_0', 'factory')).toBe('heatbit-stock');
    expect(slotKind('something', 'ota_0', 'ota_0')).toBe('heatbit-stock');
    expect(slotKind('v2.16.0', 'ota_0')).toBe('axeair');
    expect(slotKind('esp-idf', 'ota_0')).toBe('other');
    expect(slotKind(null, 'ota_0')).toBe('empty');
  });

  it('validates versions and repositories', () => {
    expect(versionLooksOurs('v2.16.0')).toBeTrue();
    expect(versionLooksOurs('2.16.0')).toBeFalse();
    expect(repoValid('vortexopenclaw/axeair')).toBeTrue();
    expect(repoValid('a/b/c')).toBeFalse();
    expect(repoValid('owner/..')).toBeFalse();
    expect(repoValid('https://github.com/o/r')).toBeFalse();
    expect(repoValid('')).toBeFalse();
  });
});
