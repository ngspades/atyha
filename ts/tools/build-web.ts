import { build } from 'esbuild';
await build({ entryPoints: ['examples/web/main.ts'], bundle: true, format: 'esm', outfile: 'examples/web/main.js', logLevel: 'info' });
console.log('serve examples/web/ with any static server and open index.html');
