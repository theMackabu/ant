const assert = require('node:assert');
const tls = require('node:tls');

function rejects(host, cert, reason) {
  const err = tls.checkServerIdentity(host, cert);
  assert.ok(err, `${JSON.stringify(host)} should be rejected`);
  assert.strictEqual(err.code, 'ERR_TLS_CERT_ALTNAME_INVALID');
  assert.strictEqual(err.host, host);
  if (reason) assert.strictEqual(err.reason, reason);
}

function accepts(host, cert) {
  assert.strictEqual(tls.checkServerIdentity(host, cert), undefined, `${JSON.stringify(host)} should be accepted`);
}

for (const [host, normalized] of [
  ['0127.0.0.1', '87.0.0.1'],
  ['0177.0.0.1', '127.0.0.1'],
  ['0x7f.0.0.1', '127.0.0.1'],
  ['2130706433', '127.0.0.1'],
  ['127.1', '127.0.0.1'],
  ['0x7f000001', '127.0.0.1'],
  ['127.0.1', '127.0.0.1'],
]) {
  rejects(host, { subjectaltname: `DNS:${normalized}`, subject: {} }, 'Host is a non-canonical IP address');
  rejects(host, { subjectaltname: `IP Address:${normalized}`, subject: {} }, 'Host is a non-canonical IP address');
  rejects(host, { subjectaltname: 'IP Address:127.0.0.1', subject: { CN: normalized } }, 'Host is a non-canonical IP address');
}

rejects('0127.0.0.1', { subjectaltname: 'IP Address:127.0.0.1', subject: {} }, 'Host is a non-canonical IP address');

rejects('１２７.0.0.1', { subjectaltname: 'DNS:127.0.0.1', subject: {} });
rejects('１２７.0.0.1', { subject: { CN: '127.0.0.1' } });
rejects('127。0.0.1', { subjectaltname: 'DNS:127.0.0.1', subject: {} });

for (const host of [
  'good.example.com\0.invalid',
  'good.example.com\0',
  'é.example.com',
  '１２７.example.com',
  '.example.com',
  'good.example.com..',
]) {
  rejects(host, { subjectaltname: 'DNS:*.example.com' });
  rejects(host, { subject: { CN: '*.example.com' } });
}

for (const host of [
  '08.0.0.1',
  '256.0.0.1',
  '4294967296',
  '0x100000000',
  '1.2.3.4.5',
  '::1%lo0',
  '[::1]',
  '::ffff:127.00.0.1',
  '2001:db8:::1',
]) {
  rejects(host, { subjectaltname: `DNS:${host}` });
  rejects(host, { subject: { CN: host } });
}

const mixed = { subjectaltname: 'DNS:example.com, IP Address:127.0.0.1, IP Address:::1' };
accepts('example.com', mixed);
accepts('::1', mixed);
rejects('::2', mixed, "IP: ::2 is not in the cert's list: 127.0.0.1, ::1");
rejects('127.0.0.1\0.invalid', mixed);
rejects('::ffff:127.00.0.1', { subjectaltname: 'IP Address:::ffff:127.0.0.1' });
accepts('::ffff:127.0.0.1', { subjectaltname: 'IP Address:::ffff:7f00:1' });

accepts('127.0.0.1', { subjectaltname: 'IP Address:127.0.0.1', subject: {} });
accepts('10.0.0.1', { subjectaltname: 'IP Address:10.0.0.1', subject: {} });
accepts('0.0.0.0', { subjectaltname: 'IP Address:0.0.0.0', subject: {} });
accepts('::1', { subjectaltname: 'IP Address:::1', subject: {} });
accepts('2001:db8::1', { subjectaltname: 'IP Address:2001:DB8:0:0:0:0:0:1', subject: {} });
rejects('::1', { subjectaltname: 'IP Address:::2', subject: {} }, "IP: ::1 is not in the cert's list: ::2");
rejects('example.com', { subjectaltname: 'DNS:', subject: { CN: 'example.com' } });
accepts('example.com', { subjectaltname: 'DNS:example.com', subject: {} });
accepts('0x.example.com', { subjectaltname: 'DNS:0x.example.com', subject: {} });
accepts('123.example.com', { subjectaltname: 'DNS:*.example.com', subject: {} });

console.log('ok');
