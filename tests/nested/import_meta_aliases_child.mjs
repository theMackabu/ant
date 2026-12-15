export const meta = import.meta;

export function readMeta() {
  return import.meta;
}

export function resolveSelf() {
  return import.meta.resolve('./import_meta_aliases_child.mjs');
}

export function importSelf() {
  return import('./import_meta_aliases_child.mjs');
}

export async function readAsyncMeta() {
  await 0;
  return import.meta;
}
