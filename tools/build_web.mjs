import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { build } from '../.cache/web-tools/node_modules/esbuild/lib/main.js';

const project = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const [sdk, output] = process.argv.slice(2);
if (!sdk || !output) throw Error('Usage: node tools/build_web.mjs <Cubism Web SDK> <output.js>');

const shaderDir = path.resolve(sdk, 'Framework/Shaders/WebGL');
const inlineShadersPlugin = {
  name: 'live2d-inline-web-shaders',
  setup(pluginBuild) {
    pluginBuild.onResolve({ filter: /^virtual:live2d-web-shaders$/ }, () => ({
      path: 'virtual:live2d-web-shaders',
      namespace: 'live2d-web-shaders',
    }));
    pluginBuild.onLoad({ filter: /.*/, namespace: 'live2d-web-shaders' }, () => {
      const map = {};
      for (const name of fs.readdirSync(shaderDir)) {
        if (name.endsWith('.vert') || name.endsWith('.frag')) {
          map[name] = fs.readFileSync(path.join(shaderDir, name), 'utf8');
        }
      }
      return {
        contents: `export const WEB_SHADERS = ${JSON.stringify(map)};`,
        loader: 'js',
      };
    });
  },
};

await build({
  entryPoints: [path.join(project, 'platform/web/bridge.ts')],
  bundle: true,
  format: 'iife',
  target: 'es2020',
  outfile: output,
  alias: { '@cubism': path.resolve(sdk, 'Framework/src') },
  plugins: [inlineShadersPlugin],
});
