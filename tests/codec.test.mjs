import test from 'node:test';
import assert from 'node:assert/strict';

const store = new Map();
globalThis.localStorage ??= {
  getItem: (k) => (store.has(k) ? store.get(k) : null),
  setItem: (k, v) => store.set(k, String(v)),
  removeItem: (k) => store.delete(k),
};
globalThis.sessionStorage ??= { getItem: () => null, setItem() {}, removeItem() {} };

const { setViewerOffer } = await import('../web/codec.js');

// H.264 payloads as offered by Chrome on Ubuntu (no High profile, Main 3.1 instead).
const CHROME_LINUX_OFFER = [
  'v=0',
  'm=video 9 UDP/TLS/RTP/SAVPF 102 108 114 116 41',
  'a=rtpmap:102 H264/90000',
  'a=fmtp:102 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42001f',
  'a=rtpmap:108 H264/90000',
  'a=fmtp:108 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e02a',
  'a=rtpmap:114 H264/90000',
  'a=fmtp:114 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=42e01f',
  'a=rtpmap:116 H264/90000',
  'a=fmtp:116 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d001f',
  'a=rtpmap:41 H264/90000',
  'a=fmtp:41 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=f4001f',
  '',
].join('\r\n');

function setDecoder(info) {
  // Node 21+ exposes a getter-only globalThis.navigator.
  Object.defineProperty(globalThis, 'navigator', {
    configurable: true,
    value: { mediaCapabilities: { decodingInfo: async () => info } },
  });
}

function fakePeer(sdp) {
  return {
    local: null,
    async createOffer() { return { type: 'offer', sdp }; },
    async setLocalDescription(desc) { this.local = desc; },
  };
}

test('setViewerOffer raises Main and Baseline H.264 levels for 1080p60', async () => {
  store.clear();
  setDecoder({ supported: true, smooth: true, powerEfficient: false });
  const pc = fakePeer(CHROME_LINUX_OFFER);
  await setViewerOffer(pc, { pixelWidth: 1920, pixelHeight: 1080 }, 60, 'H264');
  const ids = [...pc.local.sdp.matchAll(/a=fmtp:(\d+) [^\r\n]*profile-level-id=([0-9a-f]{6})/g)]
    .map(([, pt, id]) => `${pt}=${id}`);
  // 1080p60 needs level 4.2 (8160 macroblocks * 60 fps <= 522240).
  assert.deepEqual(ids, ['102=42002a', '108=42e02a', '114=42e02a', '116=4d002a', '41=f4001f']);
});

test('setViewerOffer keeps levels the decoder cannot play smoothly', async () => {
  store.clear();
  setDecoder({ supported: true, smooth: false, powerEfficient: false });
  const pc = fakePeer(CHROME_LINUX_OFFER);
  await setViewerOffer(pc, { pixelWidth: 1920, pixelHeight: 1080 }, 60, 'H264');
  assert.equal(pc.local.sdp, CHROME_LINUX_OFFER);
});
