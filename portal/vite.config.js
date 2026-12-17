import { defineConfig } from 'vite';
import { viteSingleFile } from 'vite-plugin-singlefile';

// Build: `npm run build` writes the single-file portal to build/index.html.
// That file is committed; the firmware build gzips it into the image
// (embed_portal.py, ADR 0006), so building firmware needs no Node.js.
// Rebuild and commit it with every portal change (CI checks it is not stale).
//
// Develop against a real device without flashing: the dev server serves the
// local sources and proxies /api/* to the gateway (default: its setup
// hotspot). The device's basic-auth challenge is passed through, so the
// browser asks for the portal login as usual.
//   bash:        GATEWAY_URL=http://192.168.1.50 npm run dev
//   PowerShell:  $env:GATEWAY_URL="http://192.168.1.50"; npm run dev
const gatewayUrl = process.env.GATEWAY_URL || 'http://192.168.4.1';

// Sources checked out with CRLF (Windows) would otherwise leave CR bytes in the
// page, and CI's clean LF build would call the committed file stale.
const lfOutput = {
  name: 'lf-output',
  enforce: 'post',
  generateBundle(_options, bundle) {
    for (const file of Object.values(bundle)) {
      if (file.type === 'asset' && file.fileName.endsWith('.html')) {
        file.source = String(file.source).replace(/\r/g, '');
      }
    }
  },
};

export default defineConfig({
  build: {
    outDir: 'build',
    emptyOutDir: true,
  },
  server: {
    proxy: {
      '/api': {
        target: gatewayUrl,
        changeOrigin: true,
      },
    },
  },
  plugins: [
    viteSingleFile(),
    lfOutput,
  ]
});
