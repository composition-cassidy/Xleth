'use strict';

// ── xleth-media:// requests → local files ────────────────────────────────────
// Pure helpers behind registerMediaProtocol() in main.js. src/constants/labels.js
// (buildAudioUrl) writes these URLs.

const path = require('path');

const MIME_TYPES = {
  '.mp4': 'video/mp4', '.mov': 'video/quicktime', '.avi': 'video/x-msvideo',
  '.mkv': 'video/x-matroska', '.webm': 'video/webm', '.wmv': 'video/x-ms-wmv',
  '.wav': 'audio/wav', '.mp3': 'audio/mpeg', '.flac': 'audio/flac',
  '.ogg': 'audio/ogg', '.aac': 'audio/aac', '.m4a': 'audio/mp4',
  '.png': 'image/png', '.jpg': 'image/jpeg', '.jpeg': 'image/jpeg', '.webp': 'image/webp',
  '.bmp': 'image/bmp', '.gif': 'image/gif',
};

// { filePath, contentType }, or null when the URL is malformed or does not name a
// media file: this scheme serves samples and videos, not the rest of the disk.
//   xleth-media://e/Shows/file.mp4      E:\Shows\file.mp4   (drive letter = host)
//   xleth-media:///C%3A/Shows/file.mp4  C:/Shows/file.mp4
//   xleth-media://local/home/me/a.wav   /home/me/a.wav
function resolveMediaUrl(url) {
  let filePath;
  try {
    const { hostname, pathname } = new URL(url);
    const decoded = decodeURIComponent(pathname);
    if (/^[a-zA-Z]$/.test(hostname)) filePath = `${hostname.toUpperCase()}:${decoded}`;
    else if (hostname === 'local') filePath = decoded;
    else if (hostname === '') filePath = decoded.slice(1);
    else return null;
  } catch {
    return null;
  }
  if (filePath.includes('\0')) return null;
  const contentType = MIME_TYPES[path.extname(filePath).toLowerCase()];
  return contentType ? { filePath: path.normalize(filePath), contentType } : null;
}

module.exports = { resolveMediaUrl };
