export * from './index.mjs';
export { count as deep, main as deepMain, space } from './index.mjs';
import { n, word } from './source.mjs';
import main from './source.mjs';
import * as whole from './source.mjs';
export { n as imported, word, main as importedMain, whole };
export const own = 'outer';
