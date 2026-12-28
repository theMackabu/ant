export let ready = 'no';
await null;
ready = 'yes';
export const done = await Promise.resolve(9);
