#!/usr/bin/env node
// Claude Code PreToolUse hook for Edit / Write / NotebookEdit.
//
// If the checkout that holds the edited file contains .claude/active-module
// (written by the module-dev agent when it starts), edits outside that module's
// paths and the shared list are blocked (exit code 2, reason on stderr).
// With no active-module file, every edit is allowed, so normal sessions are unaffected.
//
// This is a guard against mistakes, not a security boundary: Bash edits bypass it,
// which is why scripts/check_scope.mjs also runs before work is reported.

import { existsSync, readFileSync } from 'node:fs';
import { dirname, join } from 'node:path';
import { findRepoRoot, isAllowed, loadManifest, toRepoPath } from './lib/modules.mjs';

let input = '';
process.stdin.setEncoding('utf8');
process.stdin.on('data', (c) => (input += c));
process.stdin.on('end', () => {
  let file;
  try {
    const data = JSON.parse(input || '{}');
    file = data.tool_input?.file_path ?? data.tool_input?.notebook_path;
  } catch {
    process.exit(0); // never block on a parsing problem
  }
  if (!file) process.exit(0);

  const root = findRepoRoot(dirname(file));
  if (!root) process.exit(0);

  const marker = join(root, '.claude', 'active-module');
  if (!existsSync(marker)) process.exit(0);

  const module = readFileSync(marker, 'utf8').trim();
  const rel = toRepoPath(root, file);
  if (!rel || rel === '.claude/active-module') process.exit(0);

  let manifest;
  try {
    manifest = loadManifest(root);
  } catch {
    process.exit(0);
  }

  if (!manifest.modules[module]) {
    console.error(`scope_guard: .claude/active-module names unknown module "${module}". ` +
      `Valid: ${Object.keys(manifest.modules).join(', ')}`);
    process.exit(2);
  }

  if (!isAllowed(manifest, module, rel)) {
    console.error(`scope_guard: "${rel}" is outside module "${module}". ` +
      `Do not edit it; report the needed change to the caller instead ` +
      `(see .claude/modules.json for ownership).`);
    process.exit(2);
  }
  process.exit(0);
});
