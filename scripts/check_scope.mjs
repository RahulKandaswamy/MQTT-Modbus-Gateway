#!/usr/bin/env node
// Checks that a branch only changes files owned by one module.
//
//   node scripts/check_scope.mjs <module> [--base <ref>]   # default base: merge-base with develop
//   node scripts/check_scope.mjs --verify                  # every src/ and include/ file has exactly one owner
//   node scripts/check_scope.mjs --list                    # print modules and their test filters
//
// Exit code 0 = OK, 1 = violation, 2 = usage error.

import { execFileSync } from 'node:child_process';
import { findRepoRoot, isAllowed, loadManifest, matchesAny, ownersOf } from './lib/modules.mjs';

const root = findRepoRoot(process.cwd());
if (!root) {
  console.error('check_scope: .claude/modules.json not found above the current directory');
  process.exit(2);
}
const manifest = loadManifest(root);
const git = (...args) => execFileSync('git', args, { cwd: root, encoding: 'utf8' }).trim();
const lines = (s) => s.split('\n').map((l) => l.trim()).filter(Boolean);

const args = process.argv.slice(2);

if (args[0] === '--list') {
  for (const [name, m] of Object.entries(manifest.modules)) {
    console.log(`${name.padEnd(12)} ${m.description}\n${''.padEnd(12)} tests: ${m.tests.join(' ')}`);
  }
  process.exit(0);
}

if (args[0] === '--verify') {
  const files = lines(git('ls-files', 'src', 'include'));
  let bad = 0;
  for (const f of files) {
    const owners = ownersOf(manifest, f);
    if (owners.length !== 1) {
      bad++;
      console.error(`${f}: ${owners.length === 0 ? 'no owner' : 'owned by ' + owners.join(', ')}`);
    }
  }
  if (bad) {
    console.error(`\n${bad} file(s) need exactly one owner in .claude/modules.json`);
    process.exit(1);
  }
  console.log(`OK: all ${files.length} files in src/ and include/ have exactly one owner`);
  process.exit(0);
}

const module = args[0];
if (!module || module.startsWith('--') || !manifest.modules[module]) {
  console.error(`usage: check_scope.mjs <module> [--base <ref>] | --verify | --list`);
  console.error(`modules: ${Object.keys(manifest.modules).join(', ')}`);
  process.exit(2);
}

const baseIdx = args.indexOf('--base');
let base = baseIdx > -1 ? args[baseIdx + 1] : null;
if (!base) {
  try {
    base = git('merge-base', 'HEAD', 'develop');
  } catch {
    base = 'HEAD';
  }
}

// Committed + staged + unstaged changes since base, plus untracked files.
const changed = new Set([
  ...lines(git('diff', '--name-only', base)),
  ...lines(git('ls-files', '--others', '--exclude-standard')),
]);

const outside = [...changed].filter((f) => !isAllowed(manifest, module, f));
const shared = [...changed].filter(
  (f) => !outside.includes(f) && !matchesAny(f, manifest.modules[module].paths),
);

console.log(`Scope check for module "${module}" (base ${base.slice(0, 12)}): ${changed.size} changed file(s)`);
if (shared.length) console.log(`  shared files changed (allowed, mention them in the report): ${shared.join(', ')}`);
if (outside.length) {
  console.error('  OUT OF SCOPE:');
  for (const f of outside) {
    const owners = ownersOf(manifest, f);
    console.error(`    ${f}${owners.length ? `  (owned by ${owners.join(', ')})` : '  (not in any module)'}`);
  }
  process.exit(1);
}
console.log('  OK: every change is inside the module or the shared list');
