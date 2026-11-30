// dist/atyha.global.js: one script that defines the global Atyha, for
// pages and Emscripten programs that load plain scripts (--pre-js).
import { build } from 'esbuild';
const { version } = JSON.parse(await (await import('node:fs/promises')).readFile('package.json', 'utf8'));
await build({
  entryPoints: ['src/index.ts'],
  bundle: true,
  format: 'iife',
  globalName: 'Atyha',
  target: 'es2020',
  minify: true,
  outfile: 'dist/atyha.global.js',
  banner: { js: `/* atyha ${version} (MIT) https://github.com/ngspades/atyha - built from ts/src by tools/build-global.ts; includes @noble/curves, @noble/hashes, @noble/ciphers (MIT, Paul Miller) */` },
  logLevel: 'info',
});
