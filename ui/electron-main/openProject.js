'use strict';

// Which project the engine has open, taken from the engine's own replies, so
// every way to open, create or save one is covered (Welcome, start-up, the File
// menu). worker.js reports each successful call. No electron: unit-tested.

const path = require('path');

let touchRecent = () => {};
let open = null; // { dir, name }, or null: no project, or one that was never saved

function init(deps) {
  touchRecent = deps.touchRecent;
  open = null;
}

function onEngineReply(method, args, result) {
  switch (method) {
    case 'project_create':
    case 'project_saveAs':
      if (result === true) setOpen(args[0], args[1]);
      break;
    case 'project_load':
      if (result === true) setOpen(args[0]);
      break;
    case 'project_newBlank':
      if (result && result.ok) open = null;
      break;
    default:
  }
}

// touchRecent returns the list with this project first, under the name it is known by.
function setOpen(dir, name) {
  open = { dir, name: name || path.basename(dir) };
  const [entry] = touchRecent({ dir, name }) || [];
  if (entry) open.name = entry.name;
}

module.exports = { init, onEngineReply, current: () => open };
