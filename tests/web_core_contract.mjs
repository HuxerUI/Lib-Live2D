import fs from 'node:fs';
import vm from 'node:vm';
import assert from 'node:assert/strict';
import path from 'node:path';
import { build } from '../.cache/web-tools/node_modules/esbuild/lib/main.js';

const sdkRoot = path.resolve('.cache/cubism/CubismSdkForWeb-5-r.5');
const shaderDir = path.join(sdkRoot, 'Framework/Shaders/WebGL');

const inlineShadersPlugin = {
  name: 'live2d-inline-web-shaders-test',
  setup(b) {
    b.onResolve({ filter: /^virtual:live2d-web-shaders$/ }, () => ({
      path: 'virtual:live2d-web-shaders',
      namespace: 'live2d-shaders',
    }));
    b.onLoad({ filter: /.*/, namespace: 'live2d-shaders' }, () => {
      const shaders = {};
      for (const file of fs.readdirSync(shaderDir)) {
        if (file.endsWith('.vert') || file.endsWith('.frag')) {
          shaders[file] = fs.readFileSync(path.join(shaderDir, file), 'utf8');
        }
      }
      return {
        contents: `export const WEB_SHADERS = ${JSON.stringify(shaders)};`,
        loader: 'js',
      };
    });
  },
};

// Expose bridge internals only in this in-memory test bundle; the shipped bridge has no test API.
const source = fs.readFileSync('platform/web/bridge.ts', 'utf8') +
    '\n(globalThis as any).bridgeTest = { Model, retireContext, CubismShaderManager_WebGL, WEB_SHADERS };';
const bundle = await build({
  stdin: { contents: source, resolveDir: path.resolve('platform/web'), loader: 'ts' },
  bundle: true, format: 'iife', target: 'es2020', write: false,
  alias: { '@cubism': path.join(sdkRoot, 'Framework/src') },
  plugins: [inlineShadersPlugin],
});

// Image decoding and GPU calls are replaced here; browser pixel rendering is a separate verification.
const context = vm.createContext({
  console, Uint8Array, Uint16Array, Uint32Array, Int8Array, Int16Array, Int32Array,
  Float32Array, Float64Array, ArrayBuffer, DataView, TextDecoder, Blob, performance,
  setTimeout, clearTimeout, atob, BigInt, VideoFrame: class {}, createImageBitmap: async () => ({ close() {} }),
});
vm.runInContext(fs.readFileSync(path.join(sdkRoot, 'Core/live2dcubismcore.js'), 'utf8'), context);
vm.runInContext(bundle.outputFiles[0].text, context);
const bridge = context.HuxerLive2D;
const { Model, retireContext, CubismShaderManager_WebGL, WEB_SHADERS } = context.bridgeTest;

// 1. Verify WebGL shaders are inlined into the bundle
assert.ok(Object.keys(WEB_SHADERS).length > 0, 'Inline WebGL shader map is empty');

// 2. Manifest parsing & path traversal validation
const root = '.cache/cubism/CubismSdkForNative-5-r.5/Samples/Resources/Wanko';
const entry = 'Wanko.model3.json';
const bytesFrom = (dir, rel) => {
  const data = fs.readFileSync(`${dir}/${rel}`);
  return data.buffer.slice(data.byteOffset, data.byteOffset + data.byteLength);
};
const parsed = bridge.manifest(bytesFrom(root, entry), entry);
assert.equal(parsed.error, '');
assert.equal(parsed.value.motions.length, 5);
const malformed = bridge.manifest(new TextEncoder().encode('{}').buffer, entry);
assert.notEqual(malformed.error, '');
assert.equal(malformed.invalidPath, false);
for (const moc of ['../outside.moc3', '/absolute.moc3', 'C:/model.moc3', 'bad\\path.moc3', 'bad\0path', '']) {
  const invalid = bridge.manifest(new TextEncoder().encode(JSON.stringify({
    Version: 3, FileReferences: { Moc: moc, Textures: ['texture.png'] },
  })).buffer, entry);
  assert.equal(invalid.invalidPath, true, `Path error category was lost: ${moc}`);
}

// 3. Prepare Wanko & Mao assets and verify v2 metadata (MotionInfo, parts, eye_blink_parameters)
const prepareDir = async (dir, manifestName) => {
  const m = bridge.manifest(bytesFrom(dir, manifestName), manifestName);
  assert.equal(m.error, '');
  const files = Object.fromEntries([manifestName, ...m.value.dependencies].map(p => [p, bytesFrom(dir, p)]));
  const prepared = bridge.prepare(files, manifestName, 8192, 256 * 1024 * 1024);
  const deadline = performance.now() + 10000;
  while (!prepared.ready && performance.now() < deadline) await new Promise(r => setTimeout(r, 10));
  assert.equal(prepared.ready, true);
  assert.equal(prepared.error, '');
  return prepared;
};

const wanko = await prepareDir(root, entry);
assert.equal(wanko.info.width, 1200);
assert.equal(wanko.info.height, 1200);
assert.equal(wanko.info.parameters.length, 25);
assert.ok(wanko.info.parts.length > 0, 'Parts metadata missing');
assert.ok(wanko.info.motion_groups.some(g => g.motions.some(m => m.duration_seconds > 0)),
          'MotionInfo duration_seconds missing');

const mao = await prepareDir('examples/preview/resources/raw/Mao', 'Mao.model3.json');
assert.ok(mao.info.eye_blink_parameters.length > 0, 'Mao EyeBlink metadata missing');

// 4. SimulationOnly (mode = 2): BeforePhysics vs AfterPhysics on Mao
const angleIdx = mao.info.parameters.find(p => p.id === 'ParamAngleX').index;
const hairIdx = mao.info.parameters.find(p => p.id === 'ParamHairFront').index;
const blinkIdx = mao.info.eye_blink_parameters[0];

const beforeModel = bridge.create(mao, 2, '12345').value;
const afterModel = bridge.create(mao, 2, '12345').value;
let maxHairBefore = 0;
let maxHairAfter = 0;
for (let i = 0; i < 30; ++i) {
  beforeModel.step(1 / 60, {
    auto_blink: false, auto_breath: false, stabilize_physics: false,
    parameters: [{ index: angleIdx, value: 30, weight: 1, blend: 0, stage: 0 }], parts: [],
  });
  afterModel.step(1 / 60, {
    auto_blink: false, auto_breath: false, stabilize_physics: false,
    parameters: [{ index: angleIdx, value: 30, weight: 1, blend: 0, stage: 1 }], parts: [],
  });
  maxHairBefore = Math.max(maxHairBefore, Math.abs(beforeModel.getParameterValue(hairIdx)));
  maxHairAfter = Math.max(maxHairAfter, Math.abs(afterModel.getParameterValue(hairIdx)));
}
assert.ok(maxHairBefore > 0.05, `BeforePhysics did not drive Mao hair physics (got ${maxHairBefore})`);
assert.ok(maxHairAfter < 0.001, `AfterPhysics unexpectedly drove Mao hair physics (got ${maxHairAfter})`);

// 5. Deterministic SeededEyeBlink reset
const recordBlink = (seed) => {
  beforeModel.reset(seed);
  const trace = [];
  for (let i = 0; i < 300; ++i) {
    beforeModel.step(1 / 30, { auto_blink: true, auto_breath: false, stabilize_physics: false, parameters: [], parts: [] });
    trace.push(beforeModel.getParameterValue(blinkIdx));
  }
  return trace;
};
const t1 = recordBlink('12345');
const t2 = recordBlink('12345');
const t3 = recordBlink('987654321');
assert.deepEqual(t1, t2, 'SeededEyeBlink was not deterministic across reset');
assert.notDeepEqual(t1, t3, 'Different blink seed produced identical trace');

beforeModel.dispose();
afterModel.dispose();

// 6. Eightfold playback time preservation
const wankoSim = bridge.create(wanko, 2, '1').value;
assert.equal(wankoSim.play('1', 'TapBody', 0, 1, true, false, 0), 0);
let finished = [];
for (let frame = 0; frame < 19; ++frame) {
  wankoSim.step(8 / 60, { auto_blink: false, auto_breath: false, stabilize_physics: false, parameters: [], parts: [] });
  finished.push(...wankoSim.takeFinished());
}
assert.ok(finished.some(e => e.playback === '1' && e.reason === 0), 'Eightfold playback did not finish in 19 frames');
wankoSim.dispose();

// 7. Deferred shader context cleanup
const manager = CubismShaderManager_WebGL.getInstance();
const survivor = { getExtension: () => ({ loseContext() {} }), isProgram: () => false };
manager.setGlContext(survivor);
for (let i = 0; i < 3; ++i) {
  let lost = false;
  const gl = { getExtension: () => ({ loseContext() { lost = true; } }), isProgram: () => false };
  manager.setGlContext(gl);
  const shader = manager.getShader(gl);
  shader._isShaderLoading = true;
  retireContext(gl);
  assert.equal(manager.getShader(gl), shader, 'Loading shaders were detached too early');
  assert.equal(lost, false);
  shader._isShaderLoading = false;
  const disposalDeadline = performance.now() + 1000;
  while (!lost && performance.now() < disposalDeadline) await new Promise(r => setTimeout(r, 10));
  assert.equal(lost, true, 'Finished shader context was not retired');
  assert.equal(manager.getShader(gl), undefined, 'Retired context remains registered');
  assert.ok(manager.getShader(survivor), 'Retiring one context removed a live context');
}
retireContext(survivor);
assert.equal(manager.getShader(survivor), undefined);
bridge.release(mao);
bridge.release(wanko);
bridge.release(wanko);
console.log('Web v2 Core contract (inline shaders, BeforePhysics, SeededEyeBlink, metadata, 8x timing, deferred cleanup) passed');
