// Shared helpers for the module manifest (.claude/modules.json).
// No dependencies: runs on any Node >= 18.

import { existsSync, readFileSync } from 'node:fs';
import { dirname, join, relative, resolve, sep } from 'node:path';

export const MANIFEST_REL = '.claude/modules.json';

/** Walks up from `start` to the directory that holds .claude/modules.json. */
export function findRepoRoot(start) {
  let dir = resolve(start);
  while (true) {
    if (existsSync(join(dir, MANIFEST_REL))) return dir;
    const parent = dirname(dir);
    if (parent === dir) return null;
    dir = parent;
  }
}

export function loadManifest(root) {
  return JSON.parse(readFileSync(join(root, MANIFEST_REL), 'utf8'));
}

/** Converts a manifest glob (* = one segment, ** = any depth) to a RegExp. */
export function globToRegExp(glob) {
  let re = '';
  for (let i = 0; i < glob.length; i++) {
    const c = glob[i];
    if (c === '*') {
      if (glob[i + 1] === '*') {
        i++;
        if (glob[i + 1] === '/') { i++; re += '(?:.*/)?'; } else { re += '.*'; }
      } else {
        re += '[^/]*';
      }
    } else if (c === '?') {
      re += '[^/]';
    } else {
      re += c.replace(/[.+^${}()|[\]\\]/g, '\\$&');
    }
  }
  return new RegExp('^' + re + '$');
}

export function matchesAny(path, globs) {
  return globs.some((g) => globToRegExp(g).test(path));
}

/** Repo-relative path with forward slashes, or null if outside the repo. */
export function toRepoPath(root, file) {
  const rel = relative(root, resolve(file));
  if (rel.startsWith('..') || rel === '' || /^[a-zA-Z]:/.test(rel)) return null;
  return rel.split(sep).join('/');
}

/** Names of the modules whose paths match `path`. */
export function ownersOf(manifest, path) {
  return Object.entries(manifest.modules)
    .filter(([, m]) => matchesAny(path, m.paths))
    .map(([name]) => name);
}

/** True if `module` may edit `path` (owned by it, or shared). */
export function isAllowed(manifest, module, path) {
  const m = manifest.modules[module];
  if (!m) return false;
  return matchesAny(path, m.paths) || matchesAny(path, manifest.shared?.paths ?? []);
}
