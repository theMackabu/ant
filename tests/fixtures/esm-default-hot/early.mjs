import { probe } from './early-probe.mjs';
export const before = probe();
export default 'ready';
export const after = probe();
