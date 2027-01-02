// hermit remote control: the browser side. No dependencies, no network
// access other than to hermit itself. Everything shown comes from models,
// files and commands, so it is put into the page as text nodes, never as HTML.
'use strict';
(() => {

// ---------------------------------------------------------------- helpers

const $ = (id) => document.getElementById(id);

function h(tag, props, ...kids) {
  const el = document.createElement(tag);
  if (props) {
    for (const [key, value] of Object.entries(props)) {
      if (value == null || value === false) continue;
      if (key === 'class') el.className = value;
      else if (key === 'text') el.textContent = value;
      else if (key.startsWith('on')) el.addEventListener(key.slice(2), value);
      else el.setAttribute(key, value === true ? '' : value);
    }
  }
  for (const kid of kids.flat()) if (kid != null && kid !== false) el.append(kid);
  return el;
}

const cap = (s) => (s ? s[0].toUpperCase() + s.slice(1) : '');
const plural = (n, one, many) => n + ' ' + (n === 1 ? one : many);
const wide = () => window.matchMedia('(min-width: 901px)').matches;

function formatTokens(n) {
  if (n >= 1e6) return (n / 1e6).toFixed(1) + 'M';
  if (n >= 1e3) return (n / 1e3).toFixed(1) + 'K';
  return String(n);
}

function formatBytes(n) {
  if (n >= 1 << 20) return (n / (1 << 20)).toFixed(1) + ' MB';
  if (n >= 1024) return Math.round(n / 1024) + ' KB';
  return n + ' B';
}

function ago(ms) {
  const s = Math.max(0, (Date.now() - ms) / 1000);
  if (s < 60) return 'now';
  if (s < 3600) return Math.floor(s / 60) + 'm';
  if (s < 86400) return Math.floor(s / 3600) + 'h';
  if (s < 86400 * 14) return Math.floor(s / 86400) + 'd';
  return new Date(ms).toISOString().slice(0, 10);
}

const store = {
  get(key, fallback) {
    try {
      const v = localStorage.getItem('hermit.' + key);
      return v == null ? fallback : v;
    } catch { return fallback; }
  },
  set(key, value) {
    try { localStorage.setItem('hermit.' + key, String(value)); } catch { /* private mode */ }
  },
};

const api = {
  async request(path, options) {
    let response;
    try {
      response = await fetch(path, options);
    } catch {
      throw new Error('hermit is not reachable');
    }
    if (response.status === 401) {
      location.reload();  // the token is gone: back to the sign-in page
      throw new Error('signed out');
    }
    return response;
  },
  async post(path, body) {
    const response = await api.request(path, {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body || {}),
    });
    let data = {};
    try { data = await response.json(); } catch { /* not JSON */ }
    if (!response.ok) throw new Error(data.error || response.statusText);
    return data;
  },
  async get(path) {
    const response = await api.request(path);
    const data = await response.json();
    if (!response.ok) throw new Error(data.error || response.statusText);
    return data;
  },
  async text(path) {
    const response = await api.request(path);
    if (!response.ok) throw new Error('could not load ' + path);
    return response.text();
  },
};

// Runs a request and reports a failure as a toast.
const act = (promise) => promise.catch((e) => { toast(e.message, 'error'); });

function copyText(text, button) {
  const done = () => {
    if (!button) return;
    const old = button.textContent;
    button.textContent = 'copied';
    setTimeout(() => { button.textContent = old; }, 1200);
  };
  // The clipboard API only exists on https and localhost; a LAN address needs the old way.
  if (navigator.clipboard && window.isSecureContext) {
    navigator.clipboard.writeText(text).then(done, () => toast('Could not copy', 'error'));
    return;
  }
  const area = h('textarea', { 'aria-hidden': 'true' });
  area.value = text;
  area.style.position = 'fixed';
  area.style.opacity = '0';
  document.body.append(area);
  area.select();
  try { document.execCommand('copy'); done(); } catch { toast('Could not copy', 'error'); }
  area.remove();
}

// ------------------------------------------------------------------ state

const S = { config: null, state: null, items: [], artifacts: [], history: [], mcp: [], jobs: [], skew: 0, connected: false };
const UI = {
  theme: store.get('theme', ''),
  details: Math.min(2, Math.max(0, parseInt(store.get('details', '0'), 10) || 0)),
  thinking: store.get('thinking', '1') !== '0',
  notify: store.get('notify', '0') === '1',
  artifact: null,       // { id, version (null: latest), source }
  attachments: [],      // { name, data (base64), url }
  stick: true,
  historyIndex: -1,
  draft: '',
  escAt: 0,
  popup: null,          // { kind, options, sel, tokenStart }
  unseen: '',
};

const el = {
  app: $('app'), transcript: $('transcript'), scroll: $('scroll'), home: $('home'), input: $('input'), popup: $('popup'),
  composer: $('composer'), permission: $('permission'), todos: $('todos'), queue: $('queue'), jump: $('jump'),
  panel: $('artifact-panel'), tabs: $('artifact-tabs'), bar: $('artifact-bar'), body: $('artifact-body'),
  dialogs: $('dialog-layer'), lightbox: $('lightbox'), toasts: $('toasts'), sessions: $('session-list'),
};

const SPINNER = ['⠋', '⠙', '⠹', '⠸', '⠼', '⠴', '⠦', '⠧', '⠇', '⠏'];
const ICONS = { read: '→', list: '→', edit: '←', write: '←', glob: '✱', grep: '✱', bash: '$', bash_output: '$', bash_stop: '$', todowrite: '☰', todoread: '☰', task: '◈', artifact: '◫' };
const AGENT_COLORS = ['--secondary', '--accent', '--success', '--warning', '--info', '--primary'];
const THEMES = ['hermit', 'tokyonight', 'gruvbox', 'catppuccin', 'nord', 'paper'];
const TYPE_ICONS = { image: '▨', svg: '▨', html: '◫', markdown: '¶', code: '≡', text: '≡' };

function agentColor(name) {
  const agents = (S.config && S.config.agents) || [];
  const index = Math.max(0, agents.findIndex((a) => a.name === name));
  return 'var(' + AGENT_COLORS[index % AGENT_COLORS.length] + ')';
}

function toast(text, level) {
  const node = h('div', { class: 'toast ' + (level || 'info'), text });
  el.toasts.append(node);
  setTimeout(() => node.remove(), 4000 + text.length * 30);
}

function applyTheme(name) {
  document.documentElement.dataset.theme = THEMES.includes(name) ? name : 'hermit';
}

// --------------------------------------------------------------- markdown

const RE_FENCE = /^ {0,3}(`{3,}|~{3,})\s*([^\s`]*)/;
const RE_HEADING = /^ {0,3}(#{1,6})\s+(.*?)(?:\s+#+)?\s*$/;
const RE_HR = /^ {0,3}([-*_])(?:\s*\1){2,}\s*$/;
const RE_QUOTE = /^ {0,3}>\s?/;
const RE_LIST = /^(\s*)([-*+]|\d{1,9}[.)])\s+(.*)$/;
const RE_TABLE_SEP = /^\s*\|?\s*:?-+:?\s*(\|\s*:?-+:?\s*)*\|?\s*$/;
const RE_INLINE = new RegExp([
  '(`+)(?!`)([\\s\\S]*?[^`])\\1(?!`)',                                              // 1,2 code
  '!\\[([^\\]]*)\\]\\(\\s*<?([^)\\s>]+)>?(?:\\s+["\'][^"\')]*["\'])?\\s*\\)',        // 3,4 image
  '\\[((?:\\\\.|[^\\[\\]\\\\]|\\[[^\\[\\]]*\\])+)\\]\\(\\s*<?([^)\\s>]+)>?(?:\\s+["\'][^"\')]*["\'])?\\s*\\)',  // 5,6 link
  '\\*\\*(?=\\S)([\\s\\S]+?)(?<=\\S)\\*\\*(?!\\*)',                                  // 7 bold
  '(?<![A-Za-z0-9_])__(?=\\S)([\\s\\S]+?)(?<=\\S)__(?![A-Za-z0-9_])',                // 8 bold
  '~~(?=\\S)([\\s\\S]+?)(?<=\\S)~~',                                                 // 9 strike
  '\\*(?=[^\\s*])([^*\\n]+?)(?<=[^\\s*])\\*(?!\\*)',                                 // 10 italic
  '(?<![A-Za-z0-9_])_(?=[^\\s_])([^_\\n]+?)(?<=[^\\s_])_(?![A-Za-z0-9_])',           // 11 italic
  '<(https?:\\/\\/[^\\s<>]+)>',                                                      // 12 autolink
  '(?<![\\w/"\'=(])(https?:\\/\\/[^\\s<>`]*[^\\s<>`.,;:!?\'")\\]}])',                // 13 bare link
  '\\\\([\\\\`*_{}\\[\\]()#+\\-.!|~<>])',                                            // 14 escape
].join('|'), 'g');

function appendText(out, text) {
  const parts = text.split('\n');
  parts.forEach((part, k) => {
    if (k) out.append(h('br'));
    if (part) out.append(part);
  });
}

function linkNode(label, url, ctx) {
  if (/^(https?:|mailto:)/i.test(url)) {
    const a = h('a', { href: url, target: '_blank', rel: 'noopener noreferrer' });
    inline(label, a, ctx);
    return a;
  }
  // A path in the project: there is nothing to navigate to from here.
  const span = h('span', { class: 'path', title: url });
  inline(label, span, ctx);
  return span;
}

function imageNode(alt, url, ctx) {
  const remote = /^[a-z][a-z0-9+.-]*:/i.test(url) || url.startsWith('//');
  if (remote && !/^data:image\//i.test(url)) {
    // Never fetched: an address in a model's reply must not make the browser call out.
    return h('a', { href: url, target: '_blank', rel: 'noopener noreferrer', text: (alt || url) + ' (image on the web, not loaded)' });
  }
  const src = remote ? url : '/api/file?path=' + encodeURIComponent(url);
  // While a reply streams it is rendered again and again: keep the element so the image loads once.
  if (ctx && ctx.images.has(src)) return ctx.images.get(src);
  const img = h('img', { class: 'md-img', src, alt, loading: 'lazy', title: remote ? alt : url });
  img.addEventListener('click', () => openLightbox(src, alt || url));
  img.addEventListener('error', () => {
    const missing = h('span', { class: 'missing', text: '[image not found: ' + url + ']' });
    if (ctx) ctx.images.set(src, missing);
    img.replaceWith(missing);
  });
  if (ctx) ctx.images.set(src, img);
  return img;
}

function inline(text, out, ctx) {
  const re = new RegExp(RE_INLINE.source, 'g');
  let last = 0, m;
  while ((m = re.exec(text))) {
    if (m.index > last) appendText(out, text.slice(last, m.index));
    last = re.lastIndex;
    if (m[1] !== undefined) {
      let code = m[2].replace(/\n/g, ' ');
      if (code.length > 2 && code.startsWith(' ') && code.endsWith(' ')) code = code.slice(1, -1);
      out.append(h('code', { text: code }));
    } else if (m[4] !== undefined) {
      out.append(imageNode(m[3], m[4], ctx));
    } else if (m[6] !== undefined) {
      out.append(linkNode(m[5], m[6], ctx));
    } else if (m[7] !== undefined || m[8] !== undefined) {
      const strong = h('strong');
      inline(m[7] !== undefined ? m[7] : m[8], strong, ctx);
      out.append(strong);
    } else if (m[9] !== undefined) {
      const del = h('del');
      inline(m[9], del, ctx);
      out.append(del);
    } else if (m[10] !== undefined || m[11] !== undefined) {
      const em = h('em');
      inline(m[10] !== undefined ? m[10] : m[11], em, ctx);
      out.append(em);
    } else if (m[12] !== undefined || m[13] !== undefined) {
      const url = m[12] !== undefined ? m[12] : m[13];
      out.append(h('a', { href: url, target: '_blank', rel: 'noopener noreferrer', text: url }));
    } else if (m[14] !== undefined) {
      out.append(m[14]);
    }
  }
  if (last < text.length) appendText(out, text.slice(last));
}

function codeBlock(code, lang) {
  const button = h('button', { text: 'copy', type: 'button' });
  button.addEventListener('click', () => copyText(code, button));
  return h('div', { class: 'code' },
    h('div', { class: 'code-head' }, h('span', { text: lang || 'text' }), button),
    h('pre', null, h('code', null, highlight(code, lang))));
}

function splitRow(line) {
  let s = line.trim();
  if (s.startsWith('|')) s = s.slice(1);
  if (s.endsWith('|') && !s.endsWith('\\|')) s = s.slice(0, -1);
  return s.split(/(?<!\\)\|/).map((cell) => cell.trim().replace(/\\\|/g, '|'));
}

function startsBlock(lines, i) {
  const line = lines[i];
  return RE_FENCE.test(line) || RE_HEADING.test(line) || RE_HR.test(line) || RE_QUOTE.test(line) || RE_LIST.test(line) ||
    (line.includes('|') && i + 1 < lines.length && lines[i + 1].includes('-') && RE_TABLE_SEP.test(lines[i + 1]));
}

function listBlock(lines, start, out, ctx) {
  const first = RE_LIST.exec(lines[start]);
  const base = first[1].length;
  const ordered = /\d/.test(first[2]);
  const list = h(ordered ? 'ol' : 'ul');
  if (ordered && parseInt(first[2], 10) !== 1) list.setAttribute('start', String(parseInt(first[2], 10)));
  let i = start;
  while (i < lines.length) {
    const m = RE_LIST.exec(lines[i]);
    if (!m || m[1].length < base || m[1].length > base + 1 || /\d/.test(m[2]) !== ordered) break;
    const offset = m[1].length + m[2].length + 1;
    let text = m[3];
    const li = h('li');
    const task = /^\[([ xX])\]\s+/.exec(text);
    if (task) {
      text = text.slice(task[0].length);
      li.className = 'task' + (task[1] === ' ' ? '' : ' checked');
      li.append(h('span', { class: 'box', text: task[1] === ' ' ? '☐' : '☑' }));
    }
    const body = [text];
    i++;
    while (i < lines.length) {
      const line = lines[i];
      const indent = line.length - line.trimStart().length;
      if (!line.trim()) {
        // A blank line stays in the item only if indented text follows.
        let k = i + 1;
        while (k < lines.length && !lines[k].trim()) k++;
        if (k >= lines.length || lines[k].length - lines[k].trimStart().length <= base) break;
        body.push('');
        i++;
        continue;
      }
      if (indent > base + 1) {
        body.push(line.slice(Math.min(offset, indent)));
        i++;
        continue;
      }
      if (RE_LIST.test(line) || startsBlock(lines, i)) break;
      body.push(line.trimStart());  // lazy continuation of the paragraph
      i++;
    }
    const holder = document.createDocumentFragment();
    blocks(body, holder, ctx);
    // A tight item is one paragraph: no <p> around it.
    const kids = Array.from(holder.childNodes);
    if (kids.length && kids[0].nodeName === 'P' && kids.slice(1).every((n) => n.nodeName === 'UL' || n.nodeName === 'OL')) {
      li.append(...kids[0].childNodes);
      li.append(...kids.slice(1));
    } else {
      li.append(holder);
    }
    list.append(li);
    while (i < lines.length && !lines[i].trim()) {
      // blank lines between items of the same list
      let k = i;
      while (k < lines.length && !lines[k].trim()) k++;
      const next = k < lines.length ? RE_LIST.exec(lines[k]) : null;
      if (!next || next[1].length < base || next[1].length > base + 1) break;
      i = k;
    }
  }
  out.append(list);
  return i;
}

function blocks(lines, out, ctx) {
  let i = 0;
  while (i < lines.length) {
    const line = lines[i];
    if (!line.trim()) { i++; continue; }
    let m;
    if ((m = RE_FENCE.exec(line))) {
      const close = new RegExp('^ {0,3}' + (m[1][0] === '`' ? '`' : '~') + '{' + m[1].length + ',}\\s*$');
      const body = [];
      i++;
      while (i < lines.length && !close.test(lines[i])) body.push(lines[i++]);
      i++;  // the closing fence, or the end of a reply that is still streaming
      out.append(codeBlock(body.join('\n'), m[2].toLowerCase()));
      continue;
    }
    if ((m = RE_HEADING.exec(line))) {
      const heading = h('h' + m[1].length);
      inline(m[2], heading, ctx);
      out.append(heading);
      i++;
      continue;
    }
    if (RE_HR.test(line)) { out.append(h('hr')); i++; continue; }
    if (RE_QUOTE.test(line)) {
      const body = [];
      while (i < lines.length && RE_QUOTE.test(lines[i])) body.push(lines[i++].replace(RE_QUOTE, ''));
      const quote = h('blockquote');
      blocks(body, quote, ctx);
      out.append(quote);
      continue;
    }
    if (line.includes('|') && i + 1 < lines.length && lines[i + 1].includes('-') && RE_TABLE_SEP.test(lines[i + 1])) {
      const header = splitRow(line);
      const aligns = splitRow(lines[i + 1]).map((c) => (c.startsWith(':') && c.endsWith(':') ? 'center' : c.endsWith(':') ? 'right' : ''));
      const row = (cells, tag) => {
        const tr = h('tr');
        for (let c = 0; c < header.length; c++) {
          const cell = h(tag);
          if (aligns[c]) cell.style.textAlign = aligns[c];
          inline(cells[c] || '', cell, ctx);
          tr.append(cell);
        }
        return tr;
      };
      const table = h('table', null, h('thead', null, row(header, 'th')));
      const tbody = h('tbody');
      i += 2;
      while (i < lines.length && lines[i].trim() && lines[i].includes('|')) tbody.append(row(splitRow(lines[i++]), 'td'));
      table.append(tbody);
      out.append(table);
      continue;
    }
    if (RE_LIST.test(line)) { i = listBlock(lines, i, out, ctx); continue; }
    const para = [lines[i++].trim()];
    while (i < lines.length && lines[i].trim() && !startsBlock(lines, i)) para.push(lines[i++].trim());
    const p = h('p');
    inline(para.join('\n'), p, ctx);
    out.append(p);
  }
}

function renderMarkdown(source, ctx) {
  const out = document.createDocumentFragment();
  blocks(String(source || '').replace(/\r\n?/g, '\n').split('\n'), out, ctx || { images: new Map() });
  return out;
}

// ------------------------------------------------------ syntax highlighting

const FAMILY = {};
for (const lang of ('c cpp c++ cc cxx h hpp hxx js jsx mjs ts tsx javascript typescript java go golang rust rs cs csharp kotlin kt swift php scala ' +
  'dart zig glsl css scss less json jsonc json5 proto objc').split(' ')) FAMILY[lang] = 'slash';
for (const lang of ('py python sh bash zsh shell console yaml yml toml rb ruby pl perl r dockerfile docker make makefile cmake ini conf cfg nix ' +
  'tcl awk ps1 powershell elixir ex gitignore env').split(' ')) FAMILY[lang] = 'hash';
for (const lang of 'html xml svg vue htm xhtml'.split(' ')) FAMILY[lang] = 'markup';
FAMILY.sql = 'sql';
FAMILY.diff = FAMILY.patch = 'diff';

const KEYWORDS = {
  slash: new Set(('abstract as async auto await bool break case catch char class const constexpr continue crate default defer delete do double dyn ' +
    'else enum explicit export extends extern false final finally float fn for friend from func function go if impl implements import in inline ' +
    'instanceof int interface let long loop match mod mut namespace new nil noexcept null nullptr of operator override package private protected ' +
    'pub public readonly ref return self short signed sizeof static struct super switch template this throw trait true try type typedef typename ' +
    'typeof undefined union unsigned use using var virtual void volatile where while yield').split(' ')),
  hash: new Set(('and as assert async await begin break case class continue def del do done echo elif else end esac except exit export False fi ' +
    'finally for from function global if import in is lambda local module None nonlocal not or pass raise require return self set then True try ' +
    'unless until while with yield true false null').split(' ')),
  sql: new Set(('select from where and or not null insert into values update set delete create table index view drop alter add column primary key ' +
    'foreign references join left right inner outer on group by order having limit offset as distinct union all case when then else end is in ' +
    'like between exists begin commit rollback default unique').split(' ')),
};

const TOKENS = {
  slash: /(\/\/[^\n]*|\/\*[\s\S]*?(?:\*\/|$))|("(?:\\.|[^"\\\n])*"?|'(?:\\.|[^'\\\n])*'|`(?:\\.|[^`\\])*`?)|\b(0[xX][0-9a-fA-F_]+|\d[\d_]*(?:\.\d+)?(?:[eE][+-]?\d+)?[a-zA-Z]*)\b|\b([A-Za-z_][A-Za-z0-9_]*)\b/g,
  rust: /(\/\/[^\n]*|\/\*[\s\S]*?(?:\*\/|$))|("(?:\\.|[^"\\])*"?)|\b(0[xX][0-9a-fA-F_]+|\d[\d_]*(?:\.\d+)?(?:[eE][+-]?\d+)?[a-zA-Z0-9]*)\b|\b([A-Za-z_][A-Za-z0-9_]*)\b/g,
  hash: /(#[^\n]*)|("""[\s\S]*?(?:"""|$)|'''[\s\S]*?(?:'''|$)|"(?:\\.|[^"\\\n])*"?|'(?:\\.|[^'\\\n])*')|\b(0[xX][0-9a-fA-F_]+|\d[\d_]*(?:\.\d+)?(?:[eE][+-]?\d+)?)\b|\b([A-Za-z_][A-Za-z0-9_]*)\b/g,
  sql: /(--[^\n]*|\/\*[\s\S]*?(?:\*\/|$))|('(?:''|[^'])*'?|"(?:[^"])*"?)|\b(\d+(?:\.\d+)?)\b|\b([A-Za-z_][A-Za-z0-9_]*)\b/g,
  markup: /(<!--[\s\S]*?(?:-->|$))|("[^"\n]*"|'[^'\n]*')|()(<\/?[A-Za-z][\w:-]*|\/?>)/g,
};

function highlight(code, lang) {
  const out = document.createDocumentFragment();
  const family = FAMILY[lang];
  if (!family || code.length > 200000) {
    out.append(code);
    return out;
  }
  if (family === 'diff') {
    for (const line of code.split('\n')) {
      const cls = line.startsWith('@@') ? 'tok-hunk' : line.startsWith('+') ? 'tok-add' : line.startsWith('-') ? 'tok-del' : '';
      out.append(cls ? h('span', { class: cls, text: line }) : line, '\n');
    }
    out.lastChild.remove();
    return out;
  }
  const re = new RegExp(((lang === 'rust' || lang === 'rs') ? TOKENS.rust : TOKENS[family]).source, 'g');
  const keywords = KEYWORDS[family];
  let last = 0, m;
  while ((m = re.exec(code))) {
    if (m[0] === '') { re.lastIndex++; continue; }
    let cls = '';
    if (m[1] !== undefined) cls = 'tok-c';
    else if (m[2] !== undefined) cls = 'tok-s';
    else if (m[3] !== undefined && m[3] !== '') cls = 'tok-n';
    else if (m[4] !== undefined) {
      if (family === 'markup') cls = 'tok-k';
      else if (keywords && keywords.has(family === 'sql' ? m[4].toLowerCase() : m[4])) cls = 'tok-k';
      else if (/^[A-Z][A-Za-z0-9]*[a-z][A-Za-z0-9]*$/.test(m[4])) cls = 'tok-t';
    }
    if (!cls) continue;
    if (m.index > last) out.append(code.slice(last, m.index));
    out.append(h('span', { class: cls, text: m[0] }));
    last = re.lastIndex;
  }
  if (last < code.length) out.append(code.slice(last));
  return out;
}

// ----------------------------------------------------------- conversation

const nodes = new Map();    // item id -> element
const groupOf = new Map();  // item id -> activity group
const mdCtx = new Map();    // item id -> { images } kept across re-renders
let group = null;           // the activity group at the end of the transcript, if any
let streamingId = 0;
const dirty = new Set();
let frame = 0;

const isActivity = (it) => it.kind === 'reasoning' || (it.kind === 'tool' && it.tool !== 'artifact');
const splitLines = (text) => {
  const lines = String(text || '').split('\n');
  while (lines.length && !lines[lines.length - 1].trim()) lines.pop();
  return lines;
};

function thumbs(images) {
  return h('div', { class: 'thumbs' }, images.map((image) => {
    const figure = h('figure', { class: 'thumb' },
      h('img', { src: image.url, alt: image.label || 'image', loading: 'lazy' }),
      image.label ? h('figcaption', { text: image.label }) : null);
    figure.addEventListener('click', () => openLightbox(image.url, image.label));
    return figure;
  }));
}

// Shows `limit` lines of the output (its end for commands, its start otherwise) and a way to the rest.
function outputBlock(lines, limit, tail, head) {
  const pre = h('pre', { class: 'tool-out' });
  const fill = (max) => {
    pre.textContent = '';
    if (head) pre.append(head);
    const hidden = Math.max(0, lines.length - max);
    const more = hidden ? h('button', { class: 'more', type: 'button', text: '… ' + plural(hidden, tail ? 'earlier line' : 'more line', tail ? 'earlier lines' : 'more lines') }) : null;
    if (more) more.addEventListener('click', () => fill(5000));
    const shown = tail ? lines.slice(hidden) : lines.slice(0, max);
    if (more && tail) pre.append(more, '\n');
    pre.append(shown.join('\n'));
    if (more && !tail) pre.append('\n', more);
  };
  fill(limit);
  return pre;
}

function diffNode(diff, limit) {
  const box = h('div', { class: 'diff' });
  const lines = splitLines(diff).filter((line) => !line.startsWith('--- ') && !line.startsWith('+++ '));
  const fill = (max) => {
    box.textContent = '';
    for (const line of lines.slice(0, max)) {
      const cls = line.startsWith('@@') ? 'hunk' : line.startsWith('+') ? 'add' : line.startsWith('-') ? 'del' : 'ctx';
      box.append(h('div', { class: cls, text: line || ' ' }));
    }
    if (lines.length > max) {
      const more = h('button', { class: 'more', type: 'button', text: '… ' + plural(lines.length - max, 'more diff line', 'more diff lines') });
      more.addEventListener('click', () => fill(20000));
      box.append(h('div', { class: 'ctx' }, more));
    }
  };
  fill(limit);
  return box;
}

const TODO_BOX = { completed: '☑', in_progress: '◐', cancelled: '☒', pending: '☐' };

function todoList(todos) {
  return h('ul', { class: 'todo-list' }, todos.map((t) =>
    h('li', { class: t.status }, h('span', { class: 'box', text: TODO_BOX[t.status] || '☐' }), h('span', { text: t.content }))));
}

function todosFromOutput(output) {
  const marks = { x: 'completed', '~': 'in_progress', '-': 'cancelled', ' ': 'pending' };
  return splitLines(output).filter((line) => line.length >= 4 && line[0] === '[').map((line) => ({ status: marks[line[1]] || 'pending', content: line.slice(4) }));
}

function toolNode(it) {
  const builtin = ICONS[it.tool] !== undefined;
  const name = builtin ? cap(it.tool) : it.tool;
  const title = String(it.title || '').replace(/\s*\n\s*/g, ' ');
  const full = UI.details === 2;
  const node = h('div', { class: 'tool ' + it.status });
  const head = (icon, cls) => h('div', { class: 'tool-head' }, h('span', { class: 'icon ' + (cls || ''), text: icon }),
    h('span', { class: 'name', text: name }), h('span', { class: 'title', text: title, title }));

  if (it.status === 'running') {
    node.append(head('', 'spinner'));
    return node;
  }
  if (it.status === 'failed') {
    node.append(head('✗'));
    const lines = splitLines(it.output);
    if (lines.length) node.append(outputBlock(lines, full ? 200 : 6, false));
    return node;
  }
  if (it.tool === 'bash' || it.tool === 'bash_output' || it.tool === 'bash_stop') {
    let lines = splitLines(it.output);
    if (lines.length === 1 && lines[0] === '(no output)') lines = [];
    node.append(outputBlock(lines, full ? 2000 : 10, true, h('div', { class: 'cmd', text: String(it.title || '') })));
    return node;
  }
  const row = head(ICONS[it.tool] || '⚙');
  node.append(row);
  if (it.tool === 'todowrite') {
    node.classList.add('strong');
    node.append(todoList(todosFromOutput(it.output)));
    return node;
  }
  if (it.diff) {
    node.classList.add('strong');
    node.append(diffNode(it.diff, full ? 5000 : 40));
    return node;
  }
  if (it.images && it.images.length) node.append(thumbs(it.images));
  // What the tool returned is one click away.
  const lines = splitLines(it.output);
  if (lines.length) {
    let shown = null;
    const toggle = () => {
      if (shown) { shown.remove(); shown = null; return; }
      shown = outputBlock(lines, 400, false);
      node.append(shown);
    };
    row.style.cursor = 'pointer';
    row.title = 'Show what the tool returned';
    row.addEventListener('click', toggle);
    if (full) toggle();
  }
  return node;
}

const artifactUrl = (id, version) => '/api/artifacts/' + id + '/' + version;

function artifactCard(it) {
  const title = String(it.title || 'artifact').replace(/\s*\n\s*/g, ' ');
  if (it.status === 'running') {
    return h('div', { class: 'card pending' }, h('div', { class: 'card-head' }, h('span', { class: 'spinner' }), h('span', { text: 'Preparing ' + title })));
  }
  const a = it.artifact;
  if (it.status === 'failed' || !a) return toolNode(it);
  const card = h('div', { class: 'card' });
  const head = h('button', { class: 'card-head', type: 'button', title: 'Open in the artifact panel' },
    h('span', { class: 'glyph', text: TYPE_ICONS[a.type] || '◫' }),
    h('span', { class: 'c-title', text: a.title }),
    h('span', { class: 'c-meta', text: a.type + (a.version > 1 ? ' · v' + a.version : '') }),
    h('span', { class: 'c-open', text: '↗' }));
  head.addEventListener('click', () => openArtifact(a.id, a.version));
  card.append(head);
  if (a.type === 'image' || a.type === 'svg') {
    const url = artifactUrl(a.id, a.version);
    const box = h('div', { class: 'card-img' }, h('img', { src: url, alt: a.title, loading: 'lazy' }));
    box.addEventListener('click', () => openLightbox(url, a.title));
    card.append(box);
  }
  return card;
}

function renderItem(it) {
  switch (it.kind) {
    case 'user': {
      const node = h('div', { class: 'msg user' }, it.text || '');
      node.style.setProperty('--tint', agentColor(it.agent));
      if (it.images && it.images.length) node.append(thumbs(it.images));
      return node;
    }
    case 'assistant': {
      if (!mdCtx.has(it.id)) mdCtx.set(it.id, { images: new Map() });
      return h('div', { class: 'msg assistant md' }, renderMarkdown(it.text, mdCtx.get(it.id)));
    }
    case 'reasoning': return h('div', { class: 'reasoning' }, document.createTextNode(String(it.text || '').trimStart()));
    case 'tool': return it.tool === 'artifact' ? artifactCard(it) : toolNode(it);
    case 'error': return h('div', { class: 'msg error' }, h('b', { text: 'Error: ' }), it.text || '');
    case 'footer': {
      const node = h('div', { class: 'footer' }, h('span', { class: 'mark', text: '▣ ' }), cap(it.agent) + ' · ' + (it.text || ''));
      node.style.setProperty('--tint', agentColor(it.agent));
      return node;
    }
    default: return h('div', { class: 'info', text: it.text || '' });
  }
}

function summarize(items) {
  let thought = false, todos = false, reads = 0, commands = 0, checks = 0, searches = 0, tasks = 0, other = 0, failed = 0, running = null;
  const edited = [];
  for (const it of items) {
    if (it.kind === 'reasoning') { thought = thought || !!String(it.text || '').trim(); continue; }
    if (it.status === 'running') { running = it; continue; }
    if (it.status === 'failed') { failed++; continue; }
    const t = it.tool;
    if (t === 'read') reads++;
    else if (t === 'edit' || t === 'write') {
      const name = String(it.title || '').split('/').pop();
      if (!edited.includes(name)) edited.push(name);
    } else if (t === 'bash') commands++;
    else if (t === 'bash_output' || t === 'bash_stop') checks++;
    else if (t === 'glob' || t === 'grep' || t === 'list') searches++;
    else if (t === 'todowrite' || t === 'todoread') todos = true;
    else if (t === 'task') tasks++;
    else other++;
  }
  const parts = [];
  if (thought) parts.push('thought');
  if (reads) parts.push('read ' + plural(reads, 'file', 'files'));
  if (searches) parts.push('searched ' + plural(searches, 'time', 'times'));
  if (edited.length) parts.push('edited ' + (edited.length <= 3 ? edited.join(', ') : plural(edited.length, 'file', 'files')));
  if (commands) parts.push('ran ' + plural(commands, 'command', 'commands'));
  if (checks) parts.push('checked background commands');
  if (tasks) parts.push('ran ' + plural(tasks, 'sub-agent', 'sub-agents'));
  if (other) parts.push('used ' + plural(other, 'other tool', 'other tools'));
  if (todos) parts.push('updated the todo list');
  return { text: parts.join(', '), running, failed };
}

function refreshGroup(g) {
  const sum = summarize(g.items);
  g.sum.textContent = '';
  if (sum.running) {
    const it = sum.running;
    g.caret.className = 'caret spinner';
    g.caret.textContent = SPINNER[0];
    g.sum.append(h('span', { class: 'now', text: (ICONS[it.tool] !== undefined ? cap(it.tool) : it.tool) + ' ' }),
      String(it.title || '').replace(/\s*\n\s*/g, ' ') + (sum.text ? '  · ' + sum.text : ''));
  } else {
    g.caret.className = 'caret';
    g.caret.textContent = '▸';
    g.sum.append(cap(sum.text));
  }
  g.fail.textContent = sum.failed ? (sum.text || sum.running ? '· ' : '') + plural(sum.failed, 'tool call failed', 'tool calls failed') : '';
  g.el.hidden = !sum.running && !sum.text && !sum.failed;
}

function makeGroup() {
  const g = { items: [] };
  g.caret = h('span', { class: 'caret', text: '▸' });
  g.sum = h('span', { class: 'sum-text' });
  g.fail = h('span', { class: 'fail' });
  g.body = h('div', { class: 'activity-body' });
  g.el = h('details', { class: 'activity', open: UI.details >= 1 }, h('summary', null, g.caret, g.sum, g.fail), g.body);
  return g;
}

function mount(it, fresh) {
  const node = renderItem(it);
  nodes.set(it.id, node);
  if (isActivity(it)) {
    if (!group) {
      group = makeGroup();
      if (fresh) group.el.classList.add('fresh');
      el.transcript.append(group.el);
    }
    group.items.push(it);
    groupOf.set(it.id, group);
    group.body.append(node);
    refreshGroup(group);
  } else {
    group = null;
    if (fresh) node.classList.add('fresh');
    el.transcript.append(node);
  }
}

function rebuildTranscript() {
  el.transcript.textContent = '';
  nodes.clear();
  groupOf.clear();
  mdCtx.clear();
  dirty.clear();
  group = null;
  streamingId = 0;
  for (const it of S.items) mount(it, false);
  el.home.hidden = S.items.length > 0;
}

function setStreaming(id) {
  if (streamingId === id) return;
  const old = nodes.get(streamingId);
  if (old) old.classList.remove('streaming');
  streamingId = id;
  const now = nodes.get(id);
  if (now) now.classList.add('streaming');
}

function schedule() {
  if (frame) return;
  frame = requestAnimationFrame(() => {
    frame = 0;
    for (const id of dirty) {
      const it = S.items.find((x) => x.id === id);
      const node = nodes.get(id);
      if (it && node) node.replaceChildren(renderMarkdown(it.text, mdCtx.get(id)));
    }
    dirty.clear();
    if (UI.stick) el.scroll.scrollTop = el.scroll.scrollHeight;
  });
}

function onItem(it) {
  S.items.push(it);
  el.home.hidden = true;
  setStreaming(0);
  mount(it, true);
  if (it.kind === 'assistant') setStreaming(it.id);
  if (it.kind === 'user') UI.stick = true;
  schedule();
}

function onDelta(id, text) {
  const it = S.items.find((x) => x.id === id);
  const node = nodes.get(id);
  if (!it || !node) return;
  const before = it.text || '';
  it.text = before + text;
  if (it.kind === 'assistant') {
    dirty.add(id);
    setStreaming(id);
  } else if (it.kind === 'reasoning') {
    if (!before.trim()) {
      node.firstChild.data = it.text.trimStart();
      const g = groupOf.get(id);
      if (g) refreshGroup(g);
    } else {
      node.firstChild.appendData(text);
    }
  }
  schedule();
}

function onUpdate(it) {
  const index = S.items.findIndex((x) => x.id === it.id);
  if (index < 0) return;
  S.items[index] = it;
  const old = nodes.get(it.id);
  const node = renderItem(it);
  nodes.set(it.id, node);
  if (old) old.replaceWith(node);
  const g = groupOf.get(it.id);
  if (g) {
    g.items[g.items.findIndex((x) => x.id === it.id)] = it;
    refreshGroup(g);
  }
  schedule();
}

// ------------------------------------------------------------------ chrome

function renderConfig() {
  const c = S.config;
  if (!c) return;
  $('project-path').textContent = '\u200e' + c.shortRoot + '\u200e';  // cut on the left (rtl): keep the slashes in place
  $('project-path').title = c.root;
  $('sidebar-foot').textContent = 'hermit ' + c.version + ' · ' + c.shortRoot;
  const badge = $('badge-sandbox');
  badge.hidden = !c.sandbox.enabled;
  badge.textContent = c.sandbox.network ? '⬡ sandbox+net' : '⬡ sandbox';
  badge.className = 'badge' + (c.sandbox.network ? ' net' : '');
  badge.title = 'Commands run in a container (' + c.sandbox.image + ', ' + c.sandbox.runtime + '), network ' + (c.sandbox.network ? 'on' : 'off');
  const warn = $('home-warn');
  const warnings = (c.warnings || []).slice();
  if (!c.providers) warnings.unshift('No endpoint configured. Type /connect to add an OpenAI-compatible API.');
  warn.hidden = !warnings.length;
  warn.textContent = warnings.join('\n');
  $('home-sub').textContent = 'remote control · ' + c.shortRoot;
  if (!UI.theme) applyTheme(c.theme);
}

function duration(ms) {
  const s = Math.max(0, Math.floor(ms / 1000));
  return s < 60 ? s + 's' : Math.floor(s / 60) + 'm ' + String(s % 60).padStart(2, '0') + 's';
}

function elapsed() {
  const st = S.state;
  if (!st || !st.busy || !st.startedMs) return '';
  return duration(Date.now() - S.skew - st.startedMs);
}

function renderRunStatus() {
  const st = S.state;
  const node = $('run-status');
  node.textContent = '';
  if (!st || !st.busy) {
    if (!S.connected) node.textContent = 'reconnecting…';
    return;
  }
  node.append(h('span', { class: 'spinner', text: SPINNER[0] }), ' ', h('span', { class: 'what', text: st.status || 'Working' }),
    ' ' + elapsed() + (Date.now() - UI.escAt < 3000 ? ' · esc again to interrupt' : ' · esc esc to interrupt'));
}

function renderState() {
  const st = S.state;
  if (!st) return;
  const tint = agentColor(st.agent);
  document.documentElement.style.setProperty('--tint', tint);
  $('session-title').textContent = st.session.title || 'New session';
  $('badge-incognito').hidden = !st.incognito;
  $('btn-agent').textContent = st.agent;
  const model = $('btn-model');
  model.textContent = st.model ? st.modelName : 'no model';
  model.title = st.model ? st.model + (st.modelFixedByAgent ? ' (set by the agent)' : '') + ' · /models' : 'Pick a model (/models)';
  $('btn-stop').hidden = !st.busy;
  $('btn-attach').hidden = !st.vision;
  $('btn-send').textContent = st.busy ? 'queue ↵' : 'send ↵';

  const usage = $('usage');
  usage.textContent = st.usage.total > 0
    ? formatTokens(st.usage.total) + ' tok' + (st.contextWindow > 0 ? ' · ' + Math.floor(st.usage.total * 100 / st.contextWindow) + '%' : '')
    : '';
  usage.title = st.usage.total > 0 ? 'Context: ' + st.usage.prompt + ' prompt + ' + st.usage.completion + ' completion tokens' : '';

  // queued prompts
  el.queue.hidden = !st.queue.length;
  el.queue.textContent = '';
  if (st.queue.length) {
    const clear = h('button', { type: 'button', text: 'clear' });
    clear.addEventListener('click', () => act(api.post('/api/queue/clear')));
    const label = h('span', { text: 'queued ' + st.queue.length + ':', title: 'The model gets this with its next step: after the tool call or response it is busy with' });
    // Not after the command the model is waiting for: that one moves to the background.
    const now = st.busy && !st.sendNow ? h('button', { type: 'button', class: 'q-now', text: 'send now',
      title: 'Do not wait for the command the model is running: it moves to the background and the model reads this at once (enter on the empty prompt, or ctrl+enter)' }) : null;
    if (now) now.addEventListener('click', sendQueuedNow);
    el.queue.append(label, h('span', { class: 'q-text', text: st.queue.map((q) => q.text.split('\n')[0]).join('  ·  ') }),
      st.sendNow ? h('span', { text: 'sending now…' }) : now, clear);
  }

  // todo list
  const todos = st.todos || [];
  el.todos.hidden = !todos.length;
  if (todos.length) {
    const done = todos.filter((t) => t.status === 'completed').length;
    const current = todos.find((t) => t.status === 'in_progress') || todos.find((t) => t.status === 'pending');
    el.todos.replaceChildren(
      h('summary', null, h('span', { text: '☰ ' + done + '/' + todos.length }), h('span', { class: 'cur', text: current ? current.content : 'all done' })),
      todoList(todos));
  }

  renderPermission();
  renderRunStatus();
  if (!st.busy) setStreaming(0);
  updateTitle();
}

function looksLikeDiff(text) {
  return /^(@@ |--- |\+\+\+ )/m.test(text) && /^[+-]/m.test(text);
}

function renderPermission() {
  const pending = S.state.permissions || [];
  const p = pending[0];
  el.permission.hidden = !p;
  el.composer.hidden = !!p;
  if (!p) {
    if (el.permission.dataset.id) el.input.focus();  // the prompt is back
    el.permission.dataset.id = '';
    return;
  }
  if (el.permission.dataset.id === String(p.id)) return;
  el.permission.dataset.id = String(p.id);
  const reply = (answer) => act(api.post('/api/permission', { id: p.id, reply: answer }));
  const button = (key, label, answer, cls) => {
    const b = h('button', { class: 'btn ' + cls, type: 'button' }, h('kbd', { text: key }), label);
    b.addEventListener('click', () => reply(answer));
    return b;
  };
  el.permission.replaceChildren(
    h('div', { class: 'p-head' }, h('span', { class: 'p-tag', text: p.permission }), h('span', { class: 'p-title', text: p.title }),
      pending.length > 1 ? h('span', { class: 'p-more', text: '+' + (pending.length - 1) + ' more' }) : null),
    p.detail ? (looksLikeDiff(p.detail) ? diffNode(p.detail, 400) : h('pre', { class: 'p-detail', text: p.detail })) : null,
    h('div', { class: 'p-actions' }, button('y', 'allow once', 'once', 'primary'), button('a', 'always allow', 'always', ''), button('n', 'reject', 'reject', 'danger')),
    p.always && p.always.length ? h('div', { class: 'p-always', text: '"always" allows for this session: ' + p.always.join('  ·  ') }) : null);
  if (UI.stick) el.scroll.scrollTop = el.scroll.scrollHeight;
}

function updateTitle() {
  const st = S.state;
  if (!st) return;
  let mark = '';
  if (st.permissions.length) mark = '● approval needed · ';
  else if (st.busy) mark = '… ';
  else if (UI.unseen) mark = UI.unseen;
  document.title = mark + (st.session.title || 'hermit') + (st.session.title ? ' · hermit' : '');
}

function setConnected(on) {
  S.connected = on;
  $('conn').hidden = on;
  renderRunStatus();
}

// --------------------------------------------------------------- sessions

async function loadSessions() {
  let data;
  try { data = await api.get('/api/sessions'); } catch { return; }
  el.sessions.textContent = '';
  if (!data.sessions.length) {
    el.sessions.append(h('div', { class: 'session-empty', text: 'No saved sessions for this directory yet.' }));
    return;
  }
  for (const s of data.sessions) {
    const del = h('span', { class: 's-del', title: 'Delete this session', text: '×', role: 'button' });
    const row = h('button', { class: 'session' + (s.current ? ' current' : ''), type: 'button', title: s.title },
      h('span', { class: 's-title', text: s.title }), h('span', { class: 's-time', text: ago(s.updated) }), s.current ? null : del);
    del.addEventListener('click', (e) => {
      e.stopPropagation();
      if (!del.classList.contains('armed')) {  // first click arms, second deletes
        del.classList.add('armed');
        del.textContent = 'delete?';
        setTimeout(() => { del.classList.remove('armed'); del.textContent = '×'; }, 2500);
        return;
      }
      act(api.post('/api/session/delete', { id: s.id }));
    });
    row.addEventListener('click', () => {
      if (s.current) return;
      act(api.post('/api/session/open', { id: s.id }).then(() => { if (!wide()) toggleSidebar(false); }));
    });
    el.sessions.append(row);
  }
}

// On a narrow screen the session list lies over the conversation and starts closed.
window.matchMedia('(min-width: 901px)').addEventListener('change', (e) => toggleSidebar(e.matches && store.get('sidebar', '1') === '1'));

function toggleSidebar(on) {
  const open = on === undefined ? !el.app.classList.contains('with-sidebar') : on;
  el.app.classList.toggle('with-sidebar', open);
  $('scrim').hidden = !open;
  if (wide() && on === undefined) store.set('sidebar', open ? '1' : '0');
  if (open) loadSessions();
}

// -------------------------------------------------------------- artifacts

const artifactText = new Map();  // "id/version" -> text
let artifactBodyKey = '';

function latest(a) { return a.versions[a.versions.length - 1]; }

function renderArtifactsButton() {
  const button = $('btn-artifacts');
  button.hidden = !S.artifacts.length;
  button.textContent = '◫ ' + plural(S.artifacts.length, 'artifact', 'artifacts');
}

function openArtifact(id, version) {
  const a = S.artifacts.find((x) => x.id === id);
  if (!a) return;
  // Asking for the newest version follows later versions too.
  UI.artifact = { id, version: version && version !== latest(a).version ? version : null, source: false };
  el.panel.hidden = false;
  el.app.classList.add('with-artifact');
  renderArtifactPanel();
}

function closeArtifact() {
  UI.artifact = null;
  artifactBodyKey = '';
  el.panel.hidden = true;
  el.body.textContent = '';
  el.app.classList.remove('with-artifact');
}

function codeView(text, lang) {
  const count = text.split('\n').length;
  let gutter = '';
  for (let n = 1; n <= count; n++) gutter += n + '\n';
  return h('div', { class: 'a-code' }, h('div', { class: 'gutter', text: gutter }), h('pre', null, highlight(text, lang)));
}

function renderArtifactPanel() {
  const sel = UI.artifact;
  if (!sel) return;
  const a = S.artifacts.find((x) => x.id === sel.id);
  if (!a) { closeArtifact(); return; }
  const v = (sel.version && a.versions.find((x) => x.version === sel.version)) || latest(a);
  const url = artifactUrl(a.id, v.version);

  el.tabs.replaceChildren(...S.artifacts.map((x) => {
    const tab = h('button', { class: 'a-tab' + (x.id === a.id ? ' sel' : ''), type: 'button', title: latest(x).title },
      h('span', { class: 't-icon', text: TYPE_ICONS[latest(x).type] || '◫' }), latest(x).title);
    tab.addEventListener('click', () => openArtifact(x.id));
    return tab;
  }));
  const selected = el.tabs.querySelector('.sel');
  if (selected) selected.scrollIntoView({ block: 'nearest', inline: 'nearest' });

  const bar = [];
  if (a.versions.length > 1) {
    const select = h('select', { title: 'Version' }, a.versions.map((x) => h('option', { value: String(x.version), selected: x.version === v.version, text: 'v' + x.version })));
    select.addEventListener('change', () => openArtifact(a.id, parseInt(select.value, 10)));
    bar.push(select);
  }
  bar.push(h('span', { class: 'a-meta', text: v.type + ' · ' + formatBytes(v.bytes) + (v.source ? ' · ' + v.source : '') + ' · ' + ago(v.created), title: v.source || v.title }));
  bar.push(h('span', { class: 'spacer' }));
  const textual = v.type !== 'image';
  if (v.type === 'html' || v.type === 'markdown' || v.type === 'svg') {
    const toggle = h('button', { class: 'seg' + (sel.source ? ' on' : ''), type: 'button', text: 'source', title: 'Show the source' });
    toggle.addEventListener('click', () => { sel.source = !sel.source; renderArtifactPanel(); });
    bar.push(toggle);
  }
  if (textual) {
    const copy = h('button', { class: 'seg', type: 'button', text: 'copy' });
    copy.addEventListener('click', () => act(loadArtifactText(a.id, v.version).then((text) => copyText(text, copy))));
    bar.push(copy);
  }
  bar.push(h('a', { class: 'seg', href: url + '?download=1', text: 'download', title: 'Save a copy' }));
  bar.push(h('a', { class: 'seg', href: url, target: '_blank', rel: 'noopener', text: 'open ↗', title: 'Open in a new tab' }));
  const close = h('button', { class: 'seg', type: 'button', text: '×', title: 'Close (esc)' });
  close.addEventListener('click', closeArtifact);
  bar.push(close);
  el.bar.replaceChildren(...bar);

  // Leave the body alone unless what it shows changed: a page would reload and lose its state.
  const key = a.id + '/' + v.version + '/' + (sel.source ? 's' : 'v');
  if (key === artifactBodyKey) return;
  artifactBodyKey = key;
  el.body.textContent = '';
  el.body.scrollTop = 0;
  const langOf = { html: 'html', svg: 'xml', markdown: 'markdown' };
  if (sel.source || v.type === 'code' || v.type === 'text') {
    showArtifactText(a.id, v.version, key, (text) => codeView(text, sel.source ? langOf[v.type] : (v.language || '').toLowerCase()));
  } else if (v.type === 'markdown') {
    showArtifactText(a.id, v.version, key, (text) => h('div', { class: 'a-doc md' }, renderMarkdown(text)));
  } else if (v.type === 'html') {
    // sandbox without allow-same-origin: the page gets an origin of its own and cannot reach hermit.
    el.body.append(h('iframe', { src: url, sandbox: 'allow-scripts', referrerpolicy: 'no-referrer', title: v.title }));
  } else {
    const box = h('div', { class: 'a-image' }, h('img', { src: url, alt: v.title }));
    box.addEventListener('click', () => box.classList.toggle('actual'));
    el.body.append(box);
  }
}

function loadArtifactText(id, version) {
  const key = id + '/' + version;
  if (artifactText.has(key)) return Promise.resolve(artifactText.get(key));
  return api.text(artifactUrl(id, version)).then((text) => { artifactText.set(key, text); return text; });
}

function showArtifactText(id, version, key, render) {
  el.body.append(h('div', { class: 'a-loading', text: 'loading…' }));
  loadArtifactText(id, version).then((text) => {
    if (artifactBodyKey === key) el.body.replaceChildren(render(text));
  }, (e) => {
    if (artifactBodyKey === key) el.body.replaceChildren(h('div', { class: 'a-empty', text: e.message }));
  });
}

function onArtifact(a, live) {
  const index = S.artifacts.findIndex((x) => x.id === a.id);
  if (index >= 0) S.artifacts[index] = a;
  else S.artifacts.push(a);
  renderArtifactsButton();
  const type = latest(a).type;
  if (UI.artifact) {
    if (UI.artifact.id === a.id) UI.artifact.version = null;  // show the new version
    else if (live) UI.artifact = { id: a.id, version: null, source: false };
    renderArtifactPanel();
  } else if (live && wide() && type !== 'image' && type !== 'svg') {
    openArtifact(a.id);  // pictures already show in the conversation
  }
}

// ---------------------------------------------------------------- overlays

function openLightbox(url, caption) {
  el.lightbox.replaceChildren(h('img', { src: url, alt: caption || '' }), h('div', { class: 'cap', text: (caption || '') + '  ·  click or esc to close' }));
  el.lightbox.hidden = false;
}
function closeLightbox() {
  el.lightbox.hidden = true;
  el.lightbox.textContent = '';
}
el.lightbox.addEventListener('click', closeLightbox);

let dialog = null;  // { close, onKey }

function closeDialog(cancelled) {
  if (!dialog) return;
  const d = dialog;
  dialog = null;
  el.dialogs.hidden = true;
  el.dialogs.textContent = '';
  if (cancelled && d.onCancel) d.onCancel();
  el.input.focus();
}

function fuzzy(needle, text) {
  let k = 0;
  const hay = text.toLowerCase();
  for (const ch of needle.toLowerCase()) {
    k = hay.indexOf(ch, k);
    if (k < 0) return false;
    k++;
  }
  return true;
}

// A filterable list. items: { label, hint, hintClass, group, value, fixed (not selectable), current }.
function openPicker({ title, items, onPick, onHighlight, onCancel, footer, selected }) {
  closeDialog(false);
  const filter = h('input', { type: 'text', placeholder: 'type to filter', spellcheck: 'false', autocomplete: 'off' });
  const list = h('div', { class: 'dialog-list' });
  let shown = [], sel = -1, all = items;
  const render = () => {
    list.textContent = '';
    const needle = filter.value.trim();
    shown = all.filter((item) => !needle || fuzzy(needle, item.label + ' ' + (item.hint || '') + ' ' + (item.group || '')));
    const pickable = shown.map((item, k) => (item.fixed ? -1 : k)).filter((k) => k >= 0);
    if (!pickable.includes(sel)) sel = pickable.length ? pickable[0] : -1;
    if (!shown.length) list.append(h('div', { class: 'empty', text: 'Nothing matches' }));
    let lastGroup;
    shown.forEach((item, k) => {
      if (item.group && item.group !== lastGroup) list.append(h('div', { class: 'group', text: item.group }));
      lastGroup = item.group;
      const row = h(item.fixed ? 'div' : 'button', { class: 'opt' + (item.fixed ? ' static' : '') + (k === sel ? ' sel' : '') + (item.current ? ' current' : ''), type: item.fixed ? null : 'button' },
        h('span', { class: 'o-name', text: item.label }), item.hint ? h('span', { class: 'o-hint ' + (item.hintClass || ''), text: item.hint }) : null);
      if (!item.fixed) row.addEventListener('click', () => pick(k));
      list.append(row);
    });
    const current = list.querySelector('.sel');
    if (current) current.scrollIntoView({ block: 'nearest' });
  };
  const pick = (k) => {
    const item = shown[k];
    if (!item || item.fixed) return;
    closeDialog(false);
    if (onPick) onPick(item);
  };
  const move = (delta) => {
    const pickable = shown.map((item, k) => (item.fixed ? -1 : k)).filter((k) => k >= 0);
    if (!pickable.length) { list.scrollTop += delta * 60; return; }
    const at = pickable.indexOf(sel);
    sel = pickable[(at + delta + pickable.length) % pickable.length];
    render();
    if (onHighlight) onHighlight(shown[sel]);
  };
  filter.addEventListener('input', () => {
    sel = -1;
    render();
    if (onHighlight && shown[sel]) onHighlight(shown[sel]);
  });
  const selectable = items.some((item) => !item.fixed);
  const foot = h('div', { class: 'dialog-foot', text: footer || (selectable ? '↑ ↓ select · enter choose · esc close' : 'esc close') });
  el.dialogs.replaceChildren(h('div', { class: 'dialog', role: 'dialog', 'aria-label': title },
    h('div', { class: 'dialog-head' }, h('span', { class: 'd-title', text: title }), h('span', { class: 'd-esc', text: 'esc' })),
    h('div', { class: 'dialog-filter' }, h('span', { class: 'glyph', text: '❯' }), filter), list, foot));
  el.dialogs.hidden = false;
  dialog = {
    onCancel,
    onKey(e) {
      if (e.key === 'ArrowDown' || (e.ctrlKey && e.key === 'n')) { move(1); e.preventDefault(); }
      else if (e.key === 'ArrowUp' || (e.ctrlKey && e.key === 'p')) { move(-1); e.preventDefault(); }
      else if (e.key === 'Enter') { pick(sel); e.preventDefault(); }
    },
    setItems(next, nextFooter) {
      all = next;
      if (nextFooter !== undefined) foot.textContent = nextFooter;
      render();
    },
  };
  if (selected !== undefined) sel = items.findIndex((item) => item.value === selected);
  render();
  filter.focus();
  return dialog;
}

el.dialogs.addEventListener('mousedown', (e) => { if (e.target === el.dialogs) closeDialog(true); });

function modelItems() {
  const st = S.state;
  return (S.config.models || []).map((m) => (m.error
    ? { label: m.error, group: m.provider, fixed: true }
    : { label: m.name, hint: (m.id === st.model ? 'current' : '') + (m.vision ? (m.id === st.model ? ' · ' : '') + 'vision' : ''), group: m.provider, value: m.id, current: m.id === st.model }));
}

let modelPicker = null;
function openModels() {
  if (!S.config.providers) {
    toast('No endpoint configured yet; add one first', 'warning');
    openConnect();
    return;
  }
  act(api.post('/api/models/refresh'));
  modelPicker = openPicker({
    title: 'Select model', items: modelItems(), selected: S.state.model,
    footer: S.config.fetchingModels ? 'Fetching models…' : undefined,
    onPick: (item) => act(api.post('/api/model', { model: item.value })),
  });
}

function openAgents() {
  openPicker({
    title: 'Select agent', selected: S.state.agent,
    items: S.config.agents.map((a) => ({ label: a.name, hint: a.description, value: a.name, current: a.name === S.state.agent })),
    onPick: (item) => act(api.post('/api/agent', { agent: item.value })),
  });
}

function openThemes() {
  const before = document.documentElement.dataset.theme;
  openPicker({
    title: 'Themes', selected: before,
    items: THEMES.map((t) => ({ label: t, value: t, current: t === before })),
    onHighlight: (item) => applyTheme(item.value),
    onCancel: () => applyTheme(before),
    onPick: (item) => { UI.theme = item.value; store.set('theme', item.value); applyTheme(item.value); },
  });
}

async function openPermissions() {
  let data;
  try { data = await api.get('/api/permissions'); } catch (e) { toast(e.message, 'error'); return; }
  const row = (group) => (r) => ({ label: r.permission + '  ' + r.pattern, hint: r.action, hintClass: r.action, group, fixed: true });
  openPicker({
    title: 'Permissions · ' + data.agent,
    items: data.configured.map(row('Configured (later rules win)')).concat(data.approved.map(row('Approved for this session'))),
    footer: 'Edit "permission" in hermit.json, then /reload',
  });
}

// ----------------------------------------------------------- notifications
//
// Tells you when a run is over or waits for your approval while you are looking
// at something else. Browsers only allow system notifications on https and on
// localhost; on a plain http LAN address (and wherever they are blocked) a short
// sound has to do.

let audio = null;

function canNotify() { return 'Notification' in window && window.isSecureContext; }
function notifyGranted() { return canNotify() && Notification.permission === 'granted'; }

// Browsers keep a page silent until the user has done something on it: get
// the audio output ready on that occasion.
function primeSound() {
  if (!UI.notify) return;
  try {
    const Ctx = window.AudioContext || window.webkitAudioContext;
    if (!audio && Ctx) audio = new Ctx();
    if (audio && audio.state === 'suspended') audio.resume();
  } catch { /* no sound then */ }
}

function chime(urgent) {
  if (!audio || audio.state !== 'running') return false;
  const tones = urgent ? [880, 660, 880] : [660, 880];
  tones.forEach((freq, k) => {
    const osc = audio.createOscillator(), gain = audio.createGain();
    const at = audio.currentTime + k * 0.16;
    osc.type = 'sine';
    osc.frequency.value = freq;
    gain.gain.setValueAtTime(0.0001, at);
    gain.gain.exponentialRampToValueAtTime(0.18, at + 0.02);
    gain.gain.exponentialRampToValueAtTime(0.0001, at + 0.15);
    osc.connect(gain).connect(audio.destination);
    osc.start(at);
    osc.stop(at + 0.16);
  });
  return true;
}

function notify(kind, title, body) {
  if (!UI.notify || !(document.hidden || !document.hasFocus())) return;
  if (notifyGranted()) {
    try {
      const n = new Notification(title, { body: String(body || '').slice(0, 240), tag: 'hermit-' + kind, icon: '/favicon.svg' });
      n.onclick = () => { window.focus(); n.close(); };
      return;
    } catch { /* e.g. Chrome on Android, which only notifies from a service worker */ }
  }
  chime(kind === 'approval');
}

// What a run that just ended came to, for the notification.
function runOutcome() {
  let from = S.items.length;
  while (from > 0 && S.items[from - 1].kind !== 'user') from--;
  const turn = S.items.slice(from);
  if (turn.some((it) => it.kind === 'info' && it.text === 'Interrupted')) return null;  // somebody stopped it: no news
  const error = turn.filter((it) => it.kind === 'error').pop();
  if (error) return { title: 'hermit: the run failed', body: error.text };
  const answer = turn.filter((it) => it.kind === 'assistant' && String(it.text || '').trim()).pop();
  return { title: 'hermit is done', body: answer ? answer.text.trim().replace(/\s+/g, ' ') : S.state.session.title };
}

function onStateChange(before, now) {
  if (!before) return;
  if (!before.permissions.length && now.permissions.length) {
    notify('approval', 'hermit needs your approval', now.permissions[0].title + (now.permissions[0].detail ? ': ' + now.permissions[0].detail.split('\n')[0] : ''));
  } else if (before.busy && !now.busy && !before.compacting && !now.queue.length) {
    const outcome = runOutcome();
    if (outcome) notify('done', outcome.title, outcome.body);
  }
}

async function toggleNotify() {
  UI.notify = !UI.notify;
  store.set('notify', UI.notify ? '1' : '0');
  if (!UI.notify) { toast('Notifications off'); return; }
  primeSound();
  const what = 'when a run ends or needs your approval while this page is in the background';
  if (!canNotify()) {
    toast('Notifications on: a sound ' + what + '. System notifications need https or localhost, and this page is ' + location.protocol + '//' + location.host +
      ' (an ssh tunnel to localhost works).', 'warning');
    return;
  }
  let permission = Notification.permission;
  if (permission === 'default') {
    try { permission = await Notification.requestPermission(); } catch { permission = 'denied'; }
  }
  if (permission === 'granted') toast('Notifications on: you are told ' + what, 'success');
  else toast('Notifications on: a sound ' + what + '. The browser blocks system notifications for this site; allow them in the site settings to get those.', 'warning');
}

// ------------------------------------------------------ background commands

function renderJobsButton() {
  const running = S.jobs.filter((j) => j.running).length;
  const button = $('btn-jobs');
  button.hidden = !running;
  button.textContent = '◌ ' + running + ' in background';
}

function openJobs() {
  if (!S.jobs.length) {
    toast('Nothing runs in the background. The model starts such commands (servers, long builds) by itself.');
    return;
  }
  const now = Date.now() - S.skew;
  const items = S.jobs.map((j) => ({
    label: j.id + '  ' + j.command.replace(/\s+/g, ' '),
    hint: j.running ? 'running ' + duration(now - j.startedMs) + ' · stop' : j.stopped ? 'stopped' : 'exit ' + j.exitCode,
    hintClass: j.running ? 'ask' : '',
    group: j.running ? 'running' : 'ended',
    fixed: !j.running,
    id: j.id,
  }));
  openPicker({
    title: 'Background commands', items, footer: '↑ ↓ select · enter stops the command · esc close',
    onPick: (item) => act(api.post('/api/job/stop', { id: item.id }).then(() => toast('Stopped ' + item.id + '; the model is told with its next step'))),
  });
}

function openMcp() {
  if (!S.mcp.length) {
    toast('No MCP servers configured. Add an "mcp" section to hermit.json');
    return;
  }
  const items = [];
  for (const s of S.mcp) {
    const groupName = s.id + (s.remote ? ' · remote · ' : ' · local · ') + s.state;
    if (s.detail) items.push({ label: s.detail, group: groupName, fixed: true });
    for (const tool of s.tools) items.push({ label: tool, hint: 'tool', group: groupName, fixed: true });
    if (!s.detail && !s.tools.length) items.push({ label: s.state, group: groupName, fixed: true });
  }
  openPicker({ title: 'MCP servers', items, footer: '/reload reconnects' });
}

function openConnect() {
  closeDialog(false);
  const url = h('input', { type: 'text', placeholder: 'http://localhost:11434/v1', spellcheck: 'false', autocomplete: 'off' });
  const key = h('input', { type: 'password', placeholder: 'no key', autocomplete: 'off' });
  const name = h('input', { type: 'text', placeholder: 'taken from the host name', spellcheck: 'false', autocomplete: 'off' });
  const submit = async (e) => {
    e.preventDefault();
    try {
      const done = await api.post('/api/connect', { baseUrl: url.value.trim() || 'http://localhost:11434/v1', apiKey: key.value, name: name.value.trim() });
      toast('Connected ' + done.id, 'success');
      closeDialog(false);
      setTimeout(openModels, 150);
    } catch (err) { toast(err.message, 'error'); }
  };
  const cancel = h('button', { class: 'btn', type: 'button', text: 'cancel' });
  cancel.addEventListener('click', () => closeDialog(true));
  const form = h('form', { class: 'form' },
    h('label', null, 'Base URL of an OpenAI-compatible API, including the version path', url),
    h('label', null, 'API key (optional; leave empty for local servers)', key),
    h('label', null, 'Name: a short id used in model names, e.g. local/llama3', name),
    h('div', { class: 'f-note', text: 'Stored on the machine that runs hermit, readable by its user only. Note: this page is plain HTTP, so the key crosses your network unencrypted.' }),
    h('div', { class: 'f-actions' }, cancel, h('button', { class: 'btn primary', type: 'submit', text: 'connect' })));
  form.addEventListener('submit', submit);
  el.dialogs.replaceChildren(h('div', { class: 'dialog', role: 'dialog' },
    h('div', { class: 'dialog-head' }, h('span', { class: 'd-title', text: 'Connect an endpoint' }), h('span', { class: 'd-esc', text: 'esc' })), form));
  el.dialogs.hidden = false;
  dialog = { onKey() {} };
  url.focus();
}

// ------------------------------------------------------------- incognito

// The session is either on the disk of the machine that runs hermit or it is
// not: switching incognito on takes away what was saved of it, off saves it all.
async function toggleIncognito() {
  let done;
  try { done = await api.post('/api/incognito', { on: !(S.state && S.state.incognito) }); } catch (e) { toast(e.message, 'error'); return; }
  if (!done.changed) return;
  if (!done.incognito) toast(done.hadMessages ? 'Incognito off: this session is saved again' : 'Incognito off: sessions are saved again');
  else toast(done.hadMessages ? 'Incognito on: this session was removed from the disk and is not saved until you turn it off with /incognito'
    : 'Incognito on: sessions and prompts are not saved until you turn it off with /incognito', 'warning');
}
$('badge-incognito').addEventListener('click', toggleIncognito);

// --------------------------------------------------------------- commands

const DETAIL_NAMES = ['Thinking and tool calls folded into summaries', 'Showing thinking and tool calls', 'Showing full tool output'];

const COMMANDS = [
  { name: 'new', aliases: ['clear'], desc: 'Start a new session', run: () => act(api.post('/api/session/new')) },
  { name: 'sessions', desc: 'Switch to another session', run: () => toggleSidebar(true) },
  { name: 'models', desc: 'Choose the model', run: openModels },
  { name: 'agents', desc: 'Choose the agent', run: openAgents },
  { name: 'connect', desc: 'Add an OpenAI-compatible endpoint', run: openConnect },
  { name: 'permissions', desc: 'Show the effective permission rules', run: openPermissions },
  { name: 'mcp', desc: 'Show MCP servers and their tools', run: openMcp },
  { name: 'jobs', desc: 'Show and stop commands running in the background', run: openJobs },
  { name: 'themes', desc: 'Change the color theme', run: openThemes },
  { name: 'artifacts', desc: 'Open the artifact panel', run: () => {
    if (!S.artifacts.length) toast('Nothing has been shown yet. Ask the model to show you an image, a page or a file.');
    else openArtifact(S.artifacts[S.artifacts.length - 1].id);
  } },
  { name: 'compact', desc: 'Summarise the session to free up context', run: () => act(api.post('/api/compact')) },
  { name: 'incognito', desc: 'Keep this session off the disk (again to save it after all)', run: toggleIncognito },
  { name: 'details', desc: 'Cycle activity view: summary / tool calls / full output', run: () => {
    UI.details = (UI.details + 1) % 3;
    store.set('details', UI.details);
    toast(DETAIL_NAMES[UI.details]);
    const top = el.scroll.scrollTop;
    rebuildTranscript();
    el.scroll.scrollTop = UI.stick ? el.scroll.scrollHeight : top;
  } },
  { name: 'notify', desc: 'Tell me when a run ends or needs approval while I am elsewhere (on / off)', run: toggleNotify },
  { name: 'thinking', desc: 'Show or hide reasoning when tool calls are shown', run: () => {
    UI.thinking = !UI.thinking;
    store.set('thinking', UI.thinking ? '1' : '0');
    document.body.classList.toggle('hide-thinking', !UI.thinking);
    toast(UI.thinking ? 'Reasoning shown' : 'Reasoning hidden');
  } },
  { name: 'export', desc: 'Download the transcript as markdown', run: () => {
    if (!S.items.length) toast('Nothing to export yet');
    else location.href = '/api/export';
  } },
  { name: 'init', desc: 'Create or update AGENTS.md for this project', run: () => sendPrompt(
    'Analyse this project and create or update AGENTS.md in the project root. Describe the build, test and lint commands, ' +
    'the layout of the code, and the conventions an agent must follow. Keep it concise.') },
  { name: 'reload', desc: 'Reload configuration files', run: () => act(api.post('/api/reload').then(() => toast('Configuration reloaded', 'success'))) },
  { name: 'help', desc: 'Show all commands and keys', run: openPalette },
  { name: 'logout', desc: 'Forget the access token in this browser', run: () => act(api.post('/api/logout').then(() => location.reload())) },
];

function openPalette() {
  const keys = [
    ['Send message', 'enter'], ['Send now, past a running command', 'ctrl+enter'], ['Insert newline', 'shift+enter'], ['Switch agent', 'tab'], ['Interrupt the agent', 'esc esc'],
    ['Mention a file', '@'], ['Previous prompts', '↑ · ↓'], ['Attach an image', 'paste · drop'], ['Sessions', 'ctrl+b'], ['This list', 'ctrl+k'],
  ];
  openPicker({
    title: 'Commands',
    items: COMMANDS.map((c) => ({ label: c.desc, hint: '/' + c.name, group: 'Commands', value: c.name }))
      .concat(keys.map(([label, hint]) => ({ label, hint, group: 'Keys', fixed: true }))),
    onPick: (item) => COMMANDS.find((c) => c.name === item.value).run(),
  });
}

// --------------------------------------------------------------- composer

function autosize() {
  el.input.style.height = 'auto';
  el.input.style.height = Math.min(el.input.scrollHeight, window.innerHeight * 0.4) + 'px';
}

function renderAttachments() {
  const box = $('attachments');
  box.hidden = !UI.attachments.length;
  box.replaceChildren(...UI.attachments.map((a, k) => {
    const remove = h('button', { type: 'button', title: 'Remove', text: '×' });
    remove.addEventListener('click', () => {
      URL.revokeObjectURL(a.url);
      UI.attachments.splice(k, 1);
      renderAttachments();
    });
    return h('div', { class: 'attachment', title: a.name }, h('img', { src: a.url, alt: a.name }), remove);
  }));
}

function attachFiles(files) {
  for (const file of files) {
    if (!/^image\/(png|jpeg|gif|webp)$/.test(file.type)) { toast(file.name + ': only PNG, JPEG, GIF and WebP images can be attached', 'warning'); continue; }
    if (S.state && !S.state.vision) { toast((S.state.modelName || 'This model') + ' is not configured for images ("vision": true in hermit.json)', 'warning'); return; }
    if (file.size > 20 * 1024 * 1024) { toast(file.name + ' is larger than 20 MB', 'warning'); continue; }
    if (UI.attachments.length >= 8) { toast('At most 8 images per message', 'warning'); return; }
    const reader = new FileReader();
    reader.onload = () => {
      const data = String(reader.result);
      UI.attachments.push({ name: file.name || 'pasted image', data: data.slice(data.indexOf(',') + 1), url: URL.createObjectURL(file) });
      renderAttachments();
    };
    reader.readAsDataURL(file);
  }
}

// What is queued goes to the model now: a command it is waiting for moves to the background.
function sendQueuedNow() {
  const st = S.state;
  if (!st || !st.busy || !st.queue.length || st.sendNow) return;
  act(api.post('/api/queue/send-now').then(() => toast('Sending now: a command the model is waiting for moves to the background')));
}

async function sendPrompt(text, now) {
  const images = UI.attachments.map((a) => ({ name: a.name, data: a.data }));
  try {
    await api.post('/api/prompt', { text, images, now: !!now });
  } catch (e) {
    toast(e.message, 'error');
    return false;
  }
  for (const a of UI.attachments) URL.revokeObjectURL(a.url);
  UI.attachments = [];
  renderAttachments();
  if (text && S.history[S.history.length - 1] !== text) S.history.push(text);
  UI.stick = true;
  return true;
}

function findCommand(name) {
  return COMMANDS.find((c) => c.name === name || (c.aliases || []).includes(name));
}

// `now`: ctrl+enter, for a message the model should read without waiting for its command.
async function submit(now) {
  const text = el.input.value.trim();
  if (!text && !UI.attachments.length) { sendQueuedNow(); return; }
  if (text.startsWith('/') && !text.includes('\n')) {
    const name = text.slice(1).split(' ')[0];
    const command = findCommand(name);
    // An unknown "/word" is a mistyped command; anything else with a slash in it
    // (a file path, say) goes to the model.
    if (!command && name && !name.includes('/') && !text.includes(' ')) {
      toast('Unknown command: ' + text + ' (type / to list commands)', 'warning');
      return;
    }
    if (command) {
      el.input.value = '';
      autosize();
      hidePopup();
      command.run();
      return;
    }
  }
  el.input.value = '';
  UI.historyIndex = -1;
  autosize();
  hidePopup();
  if (!(await sendPrompt(text, now)) && !el.input.value) {
    el.input.value = text;  // keep what could not be sent
    autosize();
  }
}

// completion popup: "/" commands and "@" files
function hidePopup() {
  UI.popup = null;
  el.popup.hidden = true;
}

function renderPopup() {
  const p = UI.popup;
  if (!p || !p.options.length) { el.popup.hidden = true; return; }
  el.popup.replaceChildren(...p.options.map((o, k) => {
    const row = h('button', { class: 'opt' + (k === p.sel ? ' sel' : ''), type: 'button' },
      h('span', { class: 'o-name', text: o.label }), o.desc ? h('span', { class: 'o-desc', text: o.desc }) : null);
    row.addEventListener('mousedown', (e) => { e.preventDefault(); p.sel = k; acceptPopup(); });
    return row;
  }));
  el.popup.hidden = false;
  const current = el.popup.querySelector('.sel');
  if (current) current.scrollIntoView({ block: 'nearest' });
}

let fileQuery = 0;
function updatePopup() {
  const value = el.input.value;
  const caret = el.input.selectionStart;
  if (value.startsWith('/') && !/\s/.test(value)) {
    const needle = value.slice(1).toLowerCase();
    const scored = [];
    for (const c of COMMANDS) {
      const names = [c.name].concat(c.aliases || []);
      const score = names.some((n) => n.startsWith(needle)) ? 2 : names.some((n) => fuzzy(needle, n)) ? 1 : 0;
      if (score) scored.push([score, c]);
    }
    scored.sort((a, b) => b[0] - a[0]);
    UI.popup = { kind: 'command', sel: 0, options: scored.map(([, c]) => ({ label: '/' + c.name, desc: c.desc, value: c.name })) };
    renderPopup();
    return;
  }
  let start = caret;
  while (start > 0 && !/\s/.test(value[start - 1])) start--;
  if (value[start] !== '@') { hidePopup(); return; }
  const needle = value.slice(start + 1, caret);
  const query = ++fileQuery;
  api.get('/api/files?q=' + encodeURIComponent(needle)).then((data) => {
    if (query !== fileQuery || document.activeElement !== el.input) return;
    UI.popup = { kind: 'file', sel: 0, tokenStart: start, options: data.files.map((f) => ({ label: f, value: f })) };
    renderPopup();
  }, () => {});
}

function acceptPopup() {
  const p = UI.popup;
  if (!p || !p.options.length) return;
  const option = p.options[Math.min(p.sel, p.options.length - 1)];
  hidePopup();
  if (p.kind === 'command') {
    el.input.value = '';
    autosize();
    findCommand(option.value).run();
  } else {
    const caret = el.input.selectionStart;
    const insert = '@' + option.value + ' ';
    el.input.setRangeText(insert, p.tokenStart, caret, 'end');
    autosize();
  }
  if (!dialog) el.input.focus();  // a command may have opened a dialog, which has the focus now
}

function cycleAgent(delta) {
  const agents = S.config.agents;
  if (agents.length < 2) return;
  const at = agents.findIndex((a) => a.name === S.state.agent);
  act(api.post('/api/agent', { agent: agents[(at + delta + agents.length) % agents.length].name }));
}

function interrupt() {
  UI.escAt = 0;
  act(api.post('/api/interrupt'));
}

el.input.addEventListener('input', () => { autosize(); updatePopup(); UI.historyIndex = -1; });
el.input.addEventListener('blur', () => setTimeout(hidePopup, 120));
el.input.addEventListener('keydown', (e) => {
  if (e.isComposing || dialog) return;
  const p = UI.popup && UI.popup.options.length ? UI.popup : null;
  if (p) {
    if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
      p.sel = (p.sel + (e.key === 'ArrowDown' ? 1 : -1) + p.options.length) % p.options.length;
      renderPopup();
      e.preventDefault();
      return;
    }
    if (e.key === 'Tab') { acceptPopup(); e.preventDefault(); return; }
    if (e.key === 'Enter' && !e.shiftKey) {
      // A mention that is already complete should not swallow the Enter.
      const token = p.kind === 'file' ? el.input.value.slice(p.tokenStart, el.input.selectionStart) : '';
      if (p.kind === 'file' && p.options.some((o) => '@' + o.value === token)) hidePopup();
      else { acceptPopup(); e.preventDefault(); return; }
    }
    if (e.key === 'Escape') { hidePopup(); e.preventDefault(); e.stopPropagation(); return; }
  }
  if (e.key === 'Enter' && !e.shiftKey && !e.altKey && !e.metaKey) {
    e.preventDefault();
    submit(e.ctrlKey);
    return;
  }
  if (e.key === 'Tab' && !e.ctrlKey && !e.altKey && !e.metaKey) {
    e.preventDefault();
    cycleAgent(e.shiftKey ? -1 : 1);
    return;
  }
  if ((e.key === 'ArrowUp' || e.key === 'ArrowDown') && !e.shiftKey && !e.ctrlKey && !e.altKey && !e.metaKey && S.history.length) {
    // Prompt history, when the caret is on the first (up) or last (down) line.
    const value = el.input.value;
    const up = e.key === 'ArrowUp';
    const atEdge = up ? !value.slice(0, el.input.selectionStart).includes('\n') : !value.slice(el.input.selectionEnd).includes('\n');
    if (!atEdge) return;
    if (UI.historyIndex < 0) {
      if (!up) return;
      UI.draft = value;
      UI.historyIndex = S.history.length;
    }
    e.preventDefault();
    const next = UI.historyIndex + (up ? -1 : 1);
    if (next < 0) return;
    if (next >= S.history.length) {
      UI.historyIndex = -1;
      el.input.value = UI.draft;
    } else {
      UI.historyIndex = next;
      el.input.value = S.history[next];
    }
    autosize();
    const end = el.input.value.length;
    el.input.setSelectionRange(end, end);
  }
});

el.input.addEventListener('paste', (e) => {
  const files = Array.from((e.clipboardData && e.clipboardData.files) || []).filter((f) => f.type.startsWith('image/'));
  if (!files.length) return;
  e.preventDefault();
  attachFiles(files);
});

let dragDepth = 0;
const hasFiles = (e) => e.dataTransfer && Array.from(e.dataTransfer.types || []).includes('Files');
window.addEventListener('dragenter', (e) => { if (hasFiles(e)) { dragDepth++; $('drop-hint').hidden = false; e.preventDefault(); } });
window.addEventListener('dragover', (e) => { if (hasFiles(e)) e.preventDefault(); });
window.addEventListener('dragleave', (e) => { if (hasFiles(e) && --dragDepth <= 0) { dragDepth = 0; $('drop-hint').hidden = true; } });
window.addEventListener('drop', (e) => {
  if (!hasFiles(e)) return;
  e.preventDefault();
  dragDepth = 0;
  $('drop-hint').hidden = true;
  attachFiles(Array.from(e.dataTransfer.files));
  el.input.focus();
});

$('btn-send').addEventListener('click', () => { submit(); el.input.focus(); });
$('btn-stop').addEventListener('click', interrupt);
$('btn-attach').addEventListener('click', () => $('file-input').click());
$('file-input').addEventListener('change', (e) => { attachFiles(Array.from(e.target.files)); e.target.value = ''; });
$('btn-agent').addEventListener('click', openAgents);
$('btn-model').addEventListener('click', openModels);
$('btn-sidebar').addEventListener('click', () => toggleSidebar());
$('scrim').addEventListener('click', () => toggleSidebar(false));
$('btn-new').addEventListener('click', () => { findCommand('new').run(); if (!wide()) toggleSidebar(false); });
$('btn-jobs').addEventListener('click', openJobs);
$('btn-artifacts').addEventListener('click', () => (UI.artifact ? closeArtifact() : findCommand('artifacts').run()));

// The view follows the end of the conversation until the reader scrolls up. Only a move
// upwards counts as that: the page's own jumps to the end also arrive here, late, when
// more text may already have been added below.
let lastTop = 0;
el.scroll.addEventListener('scroll', () => {
  const top = el.scroll.scrollTop;
  const atEnd = el.scroll.scrollHeight - top - el.scroll.clientHeight < 80;
  if (atEnd) UI.stick = true;
  else if (top < lastTop - 1) UI.stick = false;
  lastTop = top;
  el.jump.hidden = UI.stick;
});
el.jump.addEventListener('click', () => { UI.stick = true; el.scroll.scrollTop = el.scroll.scrollHeight; });
// Keep the view glued to the end while pictures load and panels open.
const follow = new ResizeObserver(() => { if (UI.stick) el.scroll.scrollTop = el.scroll.scrollHeight; });
follow.observe(el.transcript);
follow.observe(el.scroll);  // the prompt grew, or a panel opened

// resizing the artifact panel
$('resizer').addEventListener('mousedown', (e) => {
  e.preventDefault();
  el.app.classList.add('resizing');
  const move = (ev) => {
    const width = Math.min(Math.max(window.innerWidth - ev.clientX, 320), window.innerWidth - 380);
    document.documentElement.style.setProperty('--artifact', width + 'px');
  };
  const up = () => {
    el.app.classList.remove('resizing');
    window.removeEventListener('mousemove', move);
    window.removeEventListener('mouseup', up);
    store.set('artifactWidth', getComputedStyle(document.documentElement).getPropertyValue('--artifact').trim());
  };
  window.addEventListener('mousemove', move);
  window.addEventListener('mouseup', up);
});

// ------------------------------------------------------------ global keys

document.addEventListener('keydown', (e) => {
  if (e.defaultPrevented) return;  // the prompt already acted on it (and may just have opened a dialog)
  if (e.key === 'Escape') {
    if (!el.lightbox.hidden) { closeLightbox(); return; }
    if (dialog) { closeDialog(true); return; }
    if (S.state && S.state.permissions.length) return;  // answer it, do not dismiss it
    if (S.state && S.state.busy) {
      if (Date.now() - UI.escAt < 3000) interrupt();
      else { UI.escAt = Date.now(); renderRunStatus(); }
      return;
    }
    if (UI.artifact && !wide()) closeArtifact();
    return;
  }
  if (dialog) { dialog.onKey(e); return; }
  if ((e.ctrlKey || e.metaKey) && (e.key === 'k' || e.key === 'p')) { e.preventDefault(); openPalette(); return; }
  if ((e.ctrlKey || e.metaKey) && e.key === 'b') { e.preventDefault(); toggleSidebar(); return; }
  if (e.ctrlKey || e.metaKey || e.altKey) return;
  const pending = S.state && S.state.permissions[0];
  if (pending) {
    // As in the terminal: the prompt is hidden while a request waits for its answer.
    const answer = { y: 'once', o: 'once', a: 'always', n: 'reject', r: 'reject' }[e.key];
    if (answer && e.target.tagName !== 'INPUT') {
      e.preventDefault();
      act(api.post('/api/permission', { id: pending.id, reply: answer }));
    }
    return;
  }
  // Typing anywhere goes to the prompt.
  const tag = e.target.tagName;
  if (e.key.length === 1 && tag !== 'INPUT' && tag !== 'TEXTAREA' && tag !== 'SELECT' && !window.getSelection().toString()) el.input.focus();
});

document.addEventListener('visibilitychange', () => {
  if (!document.hidden) { UI.unseen = ''; updateTitle(); }
});

setInterval(() => {
  const frameText = SPINNER[Math.floor(Date.now() / 80) % SPINNER.length];
  for (const node of document.querySelectorAll('.spinner')) node.textContent = frameText;
}, 80);
setInterval(() => { if (S.state && S.state.busy) renderRunStatus(); }, 1000);

// ------------------------------------------------------------------ events

function onSnapshot(snap) {
  S.config = snap.config;
  S.items = snap.items;
  S.artifacts = snap.artifacts;
  S.history = snap.history || [];
  S.mcp = snap.mcp || [];
  S.jobs = snap.jobs || [];
  const sameSession = S.state && S.state.session.id === snap.state.session.id;
  S.state = snap.state;
  S.skew = Date.now() - snap.state.nowMs;
  artifactText.clear();
  renderConfig();
  rebuildTranscript();
  renderState();
  renderArtifactsButton();
  renderJobsButton();
  if (UI.artifact && (!sameSession || !S.artifacts.some((a) => a.id === UI.artifact.id))) closeArtifact();
  else if (UI.artifact) { artifactBodyKey = ''; renderArtifactPanel(); }
  UI.stick = true;
  requestAnimationFrame(() => { el.scroll.scrollTop = el.scroll.scrollHeight; });
  loadSessions();
}

function handle(event) {
  switch (event.type) {
    case 'snapshot': onSnapshot(event); break;
    case 'config':
      S.config = event.config;
      renderConfig();
      if (dialog && dialog === modelPicker) modelPicker.setItems(modelItems(), S.config.fetchingModels ? 'Fetching models…' : '↑ ↓ select · enter choose · esc close');
      break;
    case 'state': {
      const wasBusy = S.state && S.state.busy;
      const hadPermission = S.state && S.state.permissions.length;
      const before = S.state;
      S.state = event.state;
      S.skew = Date.now() - event.state.nowMs;
      onStateChange(before, event.state);
      if (document.hidden) {
        if (wasBusy && !event.state.busy) UI.unseen = '✓ done · ';
        if (!hadPermission && event.state.permissions.length) UI.unseen = '';
      }
      renderState();
      break;
    }
    case 'status':
      if (S.state) { S.state.status = event.status; renderRunStatus(); }
      break;
    case 'item': onItem(event.item); break;
    case 'delta': onDelta(event.id, event.text); break;
    case 'update': onUpdate(event.item); break;
    case 'artifact': onArtifact(event.artifact, true); break;
    case 'mcp': {
      const failedBefore = new Set(S.mcp.filter((s) => s.state === 'failed').map((s) => s.id));
      S.mcp = event.mcp;
      const fresh = S.mcp.filter((s) => s.state === 'failed' && !failedBefore.has(s.id)).map((s) => s.id);
      if (fresh.length) toast((fresh.length === 1 ? 'MCP server' : 'MCP servers') + ' failed to connect: ' + fresh.join(', ') + '. See /mcp', 'warning');
      break;
    }
    case 'jobs':
      S.jobs = event.jobs;
      renderJobsButton();
      break;
    case 'toast': toast(event.text, event.level); break;
    case 'sessions': if (el.app.classList.contains('with-sidebar')) loadSessions(); break;
    default: break;
  }
}

function connect() {
  const source = new EventSource('/api/events');
  source.onopen = () => setConnected(true);
  source.onmessage = (e) => {
    let event;
    try { event = JSON.parse(e.data); } catch { return; }
    try { handle(event); } catch (err) { console.error(err); }
  };
  source.onerror = () => {
    setConnected(false);
    if (source.readyState !== EventSource.CLOSED) return;  // the browser retries by itself
    source.close();
    // Refused for good: either hermit is gone or the token is no longer accepted.
    setTimeout(() => {
      fetch('/api/state', { cache: 'no-store' }).then((r) => {
        if (r.status === 401) location.reload();
        else connect();
      }, connect);
    }, 2000);
  };
}

// --------------------------------------------------------------------- go

applyTheme(UI.theme || 'hermit');
document.body.classList.toggle('hide-thinking', !UI.thinking);
const savedWidth = store.get('artifactWidth', '');
if (/^\d+px$/.test(savedWidth)) document.documentElement.style.setProperty('--artifact', savedWidth);
if (wide() && store.get('sidebar', '1') === '1') el.app.classList.add('with-sidebar');
autosize();
el.input.focus();
for (const type of ['pointerdown', 'keydown']) document.addEventListener(type, primeSound, { capture: true, passive: true });
connect();

})();
