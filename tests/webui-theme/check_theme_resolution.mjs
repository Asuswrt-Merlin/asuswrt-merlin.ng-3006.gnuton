#!/usr/bin/env node
/*
 * Behavioural matrix for the state.js theme block.
 *
 * Extracts the marker-delimited block from state.js and runs it in a fresh
 * node:vm context with mocked document/parent/isSupport.
 * No dependencies.
 */

import { readFileSync } from 'node:fs';
import { dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

const here = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(here, '../..');
const statePath = resolve(repoRoot, 'release/src/router/www/state.js');

const START = '/* WEBUI_THEME_START */';
const END = '/* WEBUI_THEME_END */';
const MODERN_HREFS = [
  '/css/color-table.css',
  '/css/webui-modern/webui-modern.css',
  '/css/webui-modern/webui-modern-icons.css',
  '/css/webui-modern/webui-modern-pages.css',
];
const GATES = ['rog', 'tuf', 'TS_UI', 'UI4', 'business', 'proart', 'webWrapper', 'gundam', 'kimetsu', 'eva'];

function fail(message) {
  console.log(`FAIL matrix: ${message}`);
}

function arraysEqual(left, right) {
  return left.length === right.length && left.every((value, index) => value === right[index]);
}

function createDocument(readyState) {
  const written = [];
  const appended = [];
  const attributes = [];
  const head = {
    appendChild(element) {
      appended.push(element);
      return element;
    },
  };
  const document = {
    readyState,
    head,
    documentElement: {
      setAttribute(name, value) {
        attributes.push([name, value]);
      },
    },
    write(...chunks) {
      written.push(chunks.join(''));
    },
    writeln(...chunks) {
      written.push(`${chunks.join('')}\n`);
    },
    createElement(tag) {
      return {
        tagName: String(tag).toUpperCase(),
        setAttribute(name, value) {
          this[name] = value;
        },
      };
    },
    getElementsByTagName(name) {
      return String(name).toLowerCase() === 'head' ? [head] : [];
    },
  };
  return { document, written, appended, attributes };
}

function makeCase(gate, requested, readyState) {
  const config = {
    gate,
    requested,
    readyState,
    supported: gate === null,
    flags: [],
    webWrapper: false,
    gundam: false,
    kimetsu: false,
    eva: false,
  };
  if (gate === 'webWrapper') {
    config.webWrapper = true;
  } else if (gate === 'gundam' || gate === 'kimetsu' || gate === 'eva') {
    config[gate] = true;
  } else if (gate !== null) {
    config.flags.push(gate);
  }
  return config;
}

function runBlock(block, config) {
  const { document, written, appended, attributes } = createDocument(config.readyState);
  const sandbox = {
    _webuiThemeRequestedModern: config.requested === 'modern',
    isSupport(name) {
      return config.flags.includes(name) ? 1 : 0;
    },
    isGundam: config.gundam,
    isKimetsu: config.kimetsu,
    isEva: config.eva,
    parent: config.webWrapper ? { webWrapper: {} } : {},
    document,
    console,
    CoBrand: '',
    based_modelid: 'RT-BE82U',
    support_site_modelid: 'RT-BE82U',
    productid: 'RT-BE82U',
    location: {
      pathname: '/index.asp',
      search: '',
      href: 'http://router.asus.com/index.asp',
    },
  };
  sandbox.window = sandbox;
  const context = vm.createContext(sandbox);
  vm.runInContext(block, context, { filename: 'state.js (WEBUI_THEME block)' });
  return {
    theme: sandbox.window.webuiTheme,
    written,
    appended,
    attributes,
  };
}

function hrefsFromWrites(written) {
  const hrefs = [];
  for (const chunk of written) {
    for (const match of chunk.matchAll(/\bhref\s*=\s*["']([^"']+)["']/gi)) {
      hrefs.push(match[1]);
    }
  }
  return hrefs;
}

function hrefsFromAppends(appended) {
  return appended.map((element) => element.href).filter((href) => typeof href === 'string');
}

function requestedMatches(value, requested) {
  return typeof value === 'boolean' && value === (requested === 'modern');
}

function checkCase(block, config) {
  const label =
    `${config.supported ? 'supported' : `unsupported(${config.gate})`} ` +
    `requested=${JSON.stringify(config.requested)} readyState=${config.readyState}`;
  const expectedMode = config.supported && config.requested === 'modern' ? 'modern' : 'legacy';
  const problems = [];

  let result;
  try {
    result = runBlock(block, config);
  } catch (error) {
    fail(`${label}: block threw ${error && error.stack ? error.stack.split('\n')[0] : error}`);
    return false;
  }

  const theme = result.theme;
  if (!theme || typeof theme !== 'object') {
    problems.push('window.webuiTheme is not an object');
  } else {
    for (const key of ['mode', 'supported', 'requested']) {
      if (!(key in theme)) {
        problems.push(`window.webuiTheme.${key} is missing`);
      }
    }
    if (theme.mode !== expectedMode) {
      problems.push(`window.webuiTheme.mode=${JSON.stringify(theme.mode)}, expected ${JSON.stringify(expectedMode)}`);
    }
    if (theme.supported !== config.supported) {
      problems.push(`window.webuiTheme.supported=${JSON.stringify(theme.supported)}, expected ${config.supported}`);
    }
    if (!requestedMatches(theme.requested, config.requested)) {
      problems.push(
        `window.webuiTheme.requested=${JSON.stringify(theme.requested)} must be the boolean ` +
          `${config.requested === 'modern'} (the _webuiThemeRequestedModern value), ` +
          'not a string or the effective mode',
      );
    }
  }

  const themeAttributes = result.attributes
    .filter(([name]) => name === 'data-webui-theme')
    .map(([, value]) => value);
  if (themeAttributes.length === 0) {
    problems.push('data-webui-theme was not set on document.documentElement');
  } else if (themeAttributes.some((value) => value !== expectedMode)) {
    problems.push(`data-webui-theme=${JSON.stringify(themeAttributes)}, expected ${JSON.stringify(expectedMode)}`);
  }

  const writtenHrefs = hrefsFromWrites(result.written);
  const appendedHrefs = hrefsFromAppends(result.appended);

  if (expectedMode === 'modern') {
    const primary = config.readyState === 'loading' ? writtenHrefs : appendedHrefs;
    const secondary = config.readyState === 'loading' ? appendedHrefs : writtenHrefs;
    const primaryName = config.readyState === 'loading' ? 'document.write' : 'head.appendChild';
    const secondaryName = config.readyState === 'loading' ? 'head.appendChild' : 'document.write';
    if (secondary.length > 0) {
      problems.push(`${secondaryName} was used while ${primaryName} was expected`);
    }
    if (!arraysEqual(primary, MODERN_HREFS)) {
      problems.push(
        `${primaryName} hrefs ${JSON.stringify(primary)} != expected ${JSON.stringify(MODERN_HREFS)}`,
      );
    }
    for (const href of primary) {
      if (href.includes('?v=')) {
        problems.push(`cache-busted href ${JSON.stringify(href)} (no ?v= allowed)`);
      }
    }
  } else if (writtenHrefs.length > 0 || appendedHrefs.length > 0) {
    problems.push(
      `legacy mode injected links: ${JSON.stringify([...writtenHrefs, ...appendedHrefs])}`,
    );
  }

  for (const problem of problems) {
    fail(`${label}: ${problem}`);
  }
  return problems.length === 0;
}

function main() {
  const source = readFileSync(statePath, 'utf8');
  const start = source.indexOf(START);
  const end = source.indexOf(END);
  if (start < 0 || end < 0 || end < start) {
    fail(`missing ${START} / ${END} block in ${statePath} (expected before T4)`);
    process.exit(1);
  }
  const block = source.slice(start + START.length, end);

  try {
    new vm.Script(block, { filename: 'state.js (WEBUI_THEME block)' });
  } catch (error) {
    fail(`theme block has a syntax error: ${error.message}`);
    process.exit(1);
  }

  const cases = [];

  // Supported (non-branded) builds: every request value, both injection paths.
  cases.push(makeCase(null, 'legacy', 'loading'));
  cases.push(makeCase(null, 'legacy', 'complete'));
  cases.push(makeCase(null, 'modern', 'loading'));
  cases.push(makeCase(null, 'modern', 'complete'));
  cases.push(makeCase(null, '', 'loading'));
  cases.push(makeCase(null, 'MODERN', 'loading'));
  cases.push(makeCase(null, 'bogus', 'complete'));

  // Branded / wrapper builds must always fall back to legacy, whatever is stored.
  for (const gate of GATES) {
    for (const requested of ['legacy', 'modern', '', 'MODERN', 'bogus']) {
      cases.push(makeCase(gate, requested, 'loading'));
    }
  }
  cases.push(makeCase('rog', 'modern', 'complete'));

  let passed = 0;
  for (const testCase of cases) {
    if (checkCase(block, testCase)) {
      passed += 1;
    }
  }

  if (passed !== cases.length) {
    fail(`${cases.length - passed} of ${cases.length} cases failed`);
    process.exit(1);
  }
  console.log(
    `PASS matrix: ${cases.length} cases (gating, legacy/modern/invalid requests, ` +
      'boolean requested, document.write + head.appendChild paths, link order, no ?v=)',
  );
}

main();
