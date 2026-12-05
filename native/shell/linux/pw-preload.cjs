// Squash VR native shell, Linux test build: 'playwright' resolves to linux/fakepw.cjs (the game's tests, in the shell).
'use strict';
const Module = require('node:module');
const path = require('node:path');
const fake = path.join(__dirname, 'fakepw.cjs');
const orig = Module._resolveFilename;
Module._resolveFilename = function (request, ...rest) { return request === 'playwright' ? fake : orig.call(this, request, ...rest); };
