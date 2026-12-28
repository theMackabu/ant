export let state = 'before';
await null;
state = 'after';
export function setState(value) { state = value; }
