// Copyright Joyent, Inc. and other Node contributors.
//
// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the
// "Software"), to deal in the Software without restriction, including
// without limitation the rights to use, copy, modify, merge, publish,
// distribute, sublicense, and/or sell copies of the Software, and to permit
// persons to whom the Software is furnished to do so, subject to the
// following conditions:
//
// The above copyright notice and this permission notice shall be included
// in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
// OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
// MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN
// NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
// DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
// OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE
// USE OR OTHER DEALINGS IN THE SOFTWARE.

'use strict';

// Adapted from Node.js v26.5.1 lib/path.js; keep the algorithms in sync upstream.

const { defineProperty: ObjectDefineProperty } = Object;

const {
  isWindows,
} = require('ant:internal/path_helpers');

const native = require(isWindows ? 'ant:internal/path_win32' : 'ant:internal/path_posix');
const nativeName = isWindows ? 'win32' : 'posix';
const foreignName = isWindows ? 'posix' : 'win32';

function setForeign(value) {
  ObjectDefineProperty(native, foreignName, {
    __proto__: null,
    value,
    writable: true,
    enumerable: true,
    configurable: true,
  });
}

function loadForeign() {
  const foreign = require(isWindows ? 'ant:internal/path_posix' : 'ant:internal/path_win32');
  foreign[nativeName] = native;
  foreign[foreignName] = foreign;
  setForeign(foreign);
  return foreign;
}

ObjectDefineProperty(native, foreignName, {
  __proto__: null,
  enumerable: true,
  configurable: true,
  get: loadForeign,
  set: setForeign,
});

native[nativeName] = native;
module.exports = native;
