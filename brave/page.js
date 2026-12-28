// Runs inside the page's isolated world. Must be self-contained.
function danPage(cmd) {
  const g = globalThis;
  const seen = g.__danSecret || (g.__danSecret = new WeakSet());
  const SECRET = /pass|pwd|passcode|passphrase|\bpin\b|otp|one.?time|2fa|mfa|cvv|cvc|csc|card.?(num|no|code|holder|exp)|credit.?card|debit.?card|cc.?(num|exp|csc|cvc|name)|security.?code|expir|iban|routing|account.?(num|no)|sort.?code|ssn|social.?security|secret|api.?key|token|verification.?code/i;

  function luhn(d) {
    let s = 0;
    for (let i = 0; i < d.length; i++) {
      let n = +d[d.length - 1 - i];
      if (i % 2 && (n *= 2) > 9) n -= 9;
      s += n;
    }
    return s % 10 === 0;
  }
  const scrub = (s) => String(s || '').replace(/\d(?:[ -]?\d){12,18}/g, (m) => (luhn(m.replace(/\D/g, '')) ? '[hidden]' : m));
  const clean = (s, n = 80) => scrub(String(s || '').replace(/\s+/g, ' ').trim()).slice(0, n);
  const attr = (el, a) => el.getAttribute(a) || '';

  function visible(el) {
    const r = el.getBoundingClientRect();
    if (r.width < 2 || r.height < 2) return false;
    const st = getComputedStyle(el);
    return st.visibility !== 'hidden' && st.display !== 'none' && +st.opacity > 0.05;
  }

  function secret(el) {
    if (seen.has(el)) return true;
    const type = (el.type || '').toLowerCase(), ac = attr(el, 'autocomplete').toLowerCase();
    const st = getComputedStyle(el);
    const names = [attr(el, 'name'), el.id, attr(el, 'placeholder'), attr(el, 'aria-label'), attr(el, 'data-testid'),
      el.labels ? Array.from(el.labels, (l) => l.textContent).join(' ') : ''].join(' ');
    const hit = type === 'password' || /password|one-time-code|cc-/.test(ac) || SECRET.test(names) ||
      (st.webkitTextSecurity && st.webkitTextSecurity !== 'none');
    if (hit) seen.add(el);
    return !!hit;
  }

  function kind(el) {
    const tag = el.tagName, role = attr(el, 'role'), type = (el.type || '').toLowerCase();
    if (tag === 'A') return el.hasAttribute('href') || role === 'button' ? 'link' : '';
    if (tag === 'BUTTON' || tag === 'SUMMARY') return 'button';
    if (tag === 'SELECT') return 'select';
    if (tag === 'TEXTAREA') return 'input';
    if (tag === 'INPUT') {
      if (type === 'hidden' || type === 'file') return '';
      if (['button', 'submit', 'reset', 'image'].includes(type)) return 'button';
      if (type === 'checkbox' || type === 'radio') return 'check';
      return 'input';
    }
    if (['button', 'tab', 'menuitem', 'option'].includes(role)) return 'button';
    if (role === 'link') return 'link';
    if (['checkbox', 'radio', 'switch'].includes(role)) return 'check';
    if (role === 'textbox' || role === 'searchbox' || role === 'combobox' || el.isContentEditable && !el.parentElement?.isContentEditable) return 'input';
    return '';
  }

  function label(el, k) {
    let s = attr(el, 'aria-label');
    if (!s && attr(el, 'aria-labelledby'))
      s = attr(el, 'aria-labelledby').split(/\s+/).map((id) => document.getElementById(id)?.textContent || '').join(' ');
    if (!s && el.labels && el.labels.length) s = Array.from(el.labels, (l) => l.textContent).join(' ');
    if (!s && (k === 'button' || k === 'link' || k === 'check') && el.tagName !== 'INPUT') s = el.innerText;
    if (!s && el.tagName === 'INPUT' && k === 'button') s = el.value || attr(el, 'alt');
    if (!s) s = attr(el, 'placeholder') || attr(el, 'title') || el.querySelector?.('img[alt]')?.alt || attr(el, 'name') || el.id;
    return clean(s);
  }

  const safeUrl = (u) => {
    try {
      const x = new URL(u, location.href);
      return /^https?:$/.test(x.protocol) ? scrub(x.origin + x.pathname).slice(0, 160) : '';
    } catch { return ''; }
  };

  function value(el, k) {
    if (k === 'check') return (el.checked ?? attr(el, 'aria-checked') === 'true') ? 'checked' : 'unchecked';
    if (k === 'select') return clean(el.options[el.selectedIndex]?.text || '', 60);
    if (k !== 'input') return '';
    return clean('value' in el ? el.value : el.innerText, 80);
  }

  function pageText() {
    const out = [];
    let n = 0;
    const w = document.createTreeWalker(document.body || document.documentElement, NodeFilter.SHOW_TEXT);
    for (let t; (t = w.nextNode()) && n < 4000;) {
      const p = t.parentElement;
      if (!p || p.closest('script,style,noscript,template,textarea,select,option,[contenteditable],[aria-hidden=true]')) continue;
      const s = t.nodeValue.replace(/\s+/g, ' ').trim();
      if (!s || !p.getClientRects().length) continue;
      const st = getComputedStyle(p);
      if (st.visibility === 'hidden' || st.display === 'none' || (st.webkitTextSecurity && st.webkitTextSecurity !== 'none')) continue;
      out.push(s);
      n += s.length + 1;
    }
    return scrub(out.join(' ')).slice(0, 4000);
  }

  if (cmd.op === 'read') {
    document.querySelectorAll('input[type=password]').forEach((e) => seen.add(e));
    const all = [];
    const sel = 'a,button,summary,input,select,textarea,[role],[contenteditable]';
    for (const el of document.querySelectorAll(sel)) {
      const k = kind(el);
      if (!k || !visible(el)) continue;
      const r = el.getBoundingClientRect();
      all.push({el, k, off: r.bottom < 0 || r.top > innerHeight ? 1 : 0, i: all.length});
      if (all.length > 600) break;
    }
    const pick = all.slice().sort((a, b) => a.off - b.off || a.i - b.i).slice(0, 80).sort((a, b) => a.i - b.i);
    const snap = Array.from(crypto.getRandomValues(new Uint8Array(8)), (x) => x.toString(16).padStart(2, '0')).join('');
    const items = pick.map(({el, k}, i) => {
      const hid = (k === 'input' || k === 'select') && secret(el);
      const it = {id: i + 1, kind: k, label: label(el, k)};
      if (hid) it.secret = true;
      else {
        const v = value(el, k);
        if (v) it.value = v;
        if (k === 'select') it.options = Array.from(el.options).slice(0, 12).map((o) => clean(o.text, 40));
      }
      if (k === 'link' && el.href) it.href = safeUrl(el.href);
      if (el.disabled || attr(el, 'aria-disabled') === 'true') it.disabled = true;
      return it;
    });
    g.__dan = {snap, url: location.href, els: pick.map((p) => p.el), items};
    return {snap, title: clean(document.title, 120), url: safeUrl(location.href), items, text: pageText()};
  }

  const d = g.__dan;
  if (!d || d.snap !== cmd.snap || d.url !== location.href) return {error: 'The page changed, so nothing was done. Read the page again.'};
  if (cmd.op === 'check') return {done: true};
  if (cmd.op === 'scroll') {
    const h = innerHeight * 0.8, v = String(cmd.value || 'down').toLowerCase();
    if (v === 'top') scrollTo(0, 0);
    else if (v === 'bottom') scrollTo(0, document.documentElement.scrollHeight);
    else scrollBy(0, v === 'up' ? -h : h);
    return {done: true};
  }
  const i = (cmd.target | 0) - 1, el = d.els[i], it = d.items[i];
  if (!el || !el.isConnected || !visible(el)) return {error: 'That element is gone from the page.'};
  const k = kind(el);
  if (k !== it.kind || label(el, k) !== it.label) return {error: 'That element changed, so nothing was done.'};
  if (el.disabled || attr(el, 'aria-disabled') === 'true') return {error: 'That element is disabled.'};
  if ((k === 'input' || k === 'select') && (it.secret || secret(el))) return {error: 'DAN does not use password or payment fields.'};
  el.scrollIntoView({block: 'center'});
  const fire = (t) => el.dispatchEvent(new Event(t, {bubbles: true}));
  if (cmd.op === 'click') {
    if (k === 'link' && el.href && !safeUrl(el.href) && !el.href.startsWith('javascript:')) return {error: 'DAN only follows web links.'};
    el.focus();
    el.click();
    return {done: true};
  }
  if (cmd.op === 'type') {
    if (k !== 'input') return {error: 'That element is not a text field.'};
    const v = String(cmd.value || '');
    el.focus();
    if ('value' in el) {
      const proto = el.tagName === 'TEXTAREA' ? HTMLTextAreaElement.prototype : HTMLInputElement.prototype;
      Object.getOwnPropertyDescriptor(proto, 'value').set.call(el, v);
    } else el.textContent = v;
    fire('input');
    fire('change');
    return {done: true};
  }
  if (cmd.op === 'enter') {
    el.focus();
    const o = {key: 'Enter', code: 'Enter', keyCode: 13, which: 13, bubbles: true, cancelable: true};
    const go = el.dispatchEvent(new KeyboardEvent('keydown', o));
    el.dispatchEvent(new KeyboardEvent('keypress', o));
    el.dispatchEvent(new KeyboardEvent('keyup', o));
    if (go && el.form && el.tagName === 'INPUT') el.form.requestSubmit();
    return {done: true};
  }
  if (cmd.op === 'select') {
    if (k !== 'select') return {error: 'That element is not a dropdown.'};
    const v = String(cmd.value || '').toLowerCase().trim();
    const opts = Array.from(el.options);
    const o = opts.find((o) => o.text.toLowerCase().trim() === v || o.value.toLowerCase() === v) ||
      opts.find((o) => v && o.text.toLowerCase().includes(v));
    if (!o) return {error: 'That dropdown has no such option.'};
    el.value = o.value;
    fire('input');
    fire('change');
    return {done: true};
  }
  return {error: 'Unknown page action.'};
}
