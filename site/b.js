/* Motion and detail on top of app.js, loaded after it and after effects.js, which draws the sparks.
   With prefers-reduced-motion everything stands in its final state at once. */
(() => {
  'use strict';

  const root = document.documentElement;
  const $ = (sel, from = document) => from.querySelector(sel);
  const all = (sel, from = document) => Array.from(from.querySelectorAll(sel));
  const reduced = window.matchMedia('(prefers-reduced-motion: reduce)');
  const moves = root.classList.contains('motion') && 'IntersectionObserver' in window;
  const on = () => moves && !reduced.matches && !document.hidden;
  if (moves) root.classList.add('fx');

  const GOLD = '#e5c07b';
  const PINK = '#f2619a';
  const PAPER = '#f4f1ea';
  const COLOURS = [GOLD, GOLD, PAPER, PINK];

  /* ---------- Sparks ----------
     The footage is what people come for: whatever flies past it is cut out of the drawing there. */
  const footage = all('.art');
  let light = null;
  if (moves && typeof starlight === 'function') {
    const canvas = document.createElement('canvas');
    canvas.className = 'fx-layer';
    canvas.setAttribute('aria-hidden', 'true');
    document.body.append(canvas);
    light = starlight(canvas, () => footage.map((el) => el.getBoundingClientRect()));
  }
  const spark = (name, ...args) => { if (light && on()) light[name](...args); };
  const at = (el, x = 0.5, y = 0.5) => {
    const r = el.getBoundingClientRect();
    return [r.left + r.width * x, r.top + r.height * y];
  };
  const hit = ([x, y], { n = 14, r = 44, speed = 220, colour = GOLD } = {}) => {
    spark('burst', x, y, { n, colours: [colour, PAPER, colour], speed });
    spark('ring', x, y, { colour, r });
  };

  /* ---------- Reached for the first time ---------- */
  const mark = (el) => el.classList.add('seen');
  function onSeen(el, fn, threshold = 0.2) {
    if (!el) return;
    if (!moves) { fn(el); return; }
    const eye = new IntersectionObserver((entries) => {
      if (!entries.some((e) => e.isIntersecting)) return;
      eye.disconnect();
      fn(el);
    }, { threshold });
    eye.observe(el);
  }
  function replay(el, name, ms) {
    if (!on()) return;
    el.classList.remove(name);
    void el.offsetWidth;
    el.classList.add(name);
    setTimeout(() => el.classList.remove(name), ms);
  }
  all('.pn, h2, .code-card').forEach((el) => onSeen(el, mark));

  const exact = $('#exact h2');
  if (exact && moves) {
    exact.classList.add('pixels');
    exact.addEventListener('animationend', () => exact.classList.add('whole'));
  }

  /* ---------- The opening ----------
     A star leaves the logo and strikes the name as its two plates meet. */
  if (root.classList.contains('dawn')) {
    const name = $('.wordmark-main');
    const go = () => {
      if (window.scrollY > 200) return;
      const from = at($('.nav .logo-star'));
      const to = at(name, 0.97, 0.3);
      const strike = () => {
        hit(to, { n: 26, r: 90, speed: 420 });
        const a = at(name, -0.04, 0.86);
        const b = at(name, 1.06, 0.2);
        spark('slash', ...b, ...a, { colour: GOLD, width: 10, life: 0.5 });
      };
      spark('comet', ...from, ...to, { colour: GOLD, life: 0.55, bend: -0.3, r: 12, end: strike });
    };
    setTimeout(go, 260);
    setTimeout(() => root.classList.remove('dawn'), 2400);
  }

  /* ---------- Far jumps are cut, near ones scroll ---------- */
  let leaps = 0;
  document.addEventListener('click', (e) => {
    const link = e.target.closest && e.target.closest('a[href^="#"]');
    if (!link || e.defaultPrevented || e.button || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
    if (!on() || typeof cutTo !== 'function' || link.classList.contains('skip')) return;
    const target = $(link.getAttribute('href'));
    if (!target) return;
    const top = target.id === 'top' ? 0 : target.getBoundingClientRect().top + window.scrollY - 64;
    const goal = Math.max(0, Math.min(top, root.scrollHeight - innerHeight));
    if (Math.abs(goal - window.scrollY) < innerHeight * 0.8) return;
    e.preventDefault();
    const mine = (leaps += 1);
    root.classList.add('leap');
    spark('slash', innerWidth * 0.62, 0, innerWidth * 0.38, innerHeight, { colour: GOLD, width: 12, life: 0.5 });
    cutTo(() => {
      if (location.hash !== link.hash) history.pushState(null, '', link.hash);
      window.scrollTo({ top: goal, behavior: 'instant' });
      target.setAttribute('tabindex', '-1');
      target.focus({ preventScroll: true });
    }, target, false).then(() => { if (mine === leaps) root.classList.remove('leap'); });
  });

  /* ---------- Hero numbers count up: 8x, 2–8, 16x ---------- */
  all('.num-val:not([data-still])').forEach((el, i) => {
    const final = el.textContent;
    const nums = final.match(/\d+/g);
    if (!nums || !moves) return;
    onSeen(el, () => {
      const t0 = performance.now() + i * 140 + (root.classList.contains('dawn') ? 900 : 0);
      const step = (now) => {
        const k = on() ? Math.min(1, Math.max(0, (now - t0) / 900)) : 1;
        const ease = 1 - (1 - k) ** 3;
        let j = 0;
        el.textContent = k === 1 ? final : final.replace(/\d+/g, () => String(Math.max(1, Math.round(Number(nums[j++]) * ease))));
        if (k < 1) requestAnimationFrame(step);
        else {
          const r = el.getBoundingClientRect();
          hit([r.left + parseFloat(getComputedStyle(el).fontSize) * 0.6, r.top + r.height / 2], { n: 10, r: 36, speed: 180 });
        }
      };
      requestAnimationFrame(step);
    });
  });

  /* ---------- Log lines are typed ----------
     The full line stays in the page for screen readers and search; only a copy types. */
  all('.readout, .say-log').forEach((el) => {
    if (!moves) return;
    const text = el.textContent;
    const real = document.createElement('span');
    real.className = 'sr-only';
    real.textContent = text;
    const shown = document.createElement('span');
    shown.className = 'b-typed';
    shown.setAttribute('aria-hidden', 'true');
    el.replaceChildren(real, shown);
    onSeen(el, () => {
      let n = 0;
      const tick = () => {
        n = on() ? Math.min(text.length, n + 2) : text.length;
        shown.textContent = text.slice(0, n);
        if (n < text.length) setTimeout(tick, 18);
        else {
          shown.classList.add('done');
          const r = shown.getBoundingClientRect();
          hit([r.right + 8, r.bottom - 9], { n: 9, r: 26, speed: 150 });
        }
      };
      tick();
    });
  });

  /* ---------- Status rows ---------- */
  all('.slist').forEach((list) => {
    all('.srow', list).forEach((row, i) => row.style.setProperty('--n', i));
    onSeen(list, mark, 0.1);
  });
  all('.status-filter .fbtn').forEach((btn) => btn.addEventListener('click', () => {
    all('.slist').forEach(mark);
    if (!on()) return;
    all('.srow:not(.hidden)').forEach((row, i) => row.animate(
      [{ opacity: 0, transform: 'translateX(-26px)', clipPath: 'polygon(0 0, 0 0, -4% 100%, -4% 100%)' }, { clipPath: 'polygon(0 0, 104% 0, 100% 100%, -4% 100%)' }],
      { duration: 450, delay: Math.min(i, 8) * 55, easing: 'cubic-bezier(.2, .8, .2, 1)', fill: 'backwards' },
    ));
  }));

  /* ---------- Games: six stamps, six stars ---------- */
  const stars = all('.sum-stars svg');
  const count = $('.sum-num');
  const rows = all('.glist .grow');
  let tally = null; // what is counted up; a screen reader gets the real number
  if (moves && count) {
    const real = document.createElement('span');
    real.className = 'sr-only';
    real.textContent = count.textContent;
    tally = document.createElement('span');
    tally.setAttribute('aria-hidden', 'true');
    tally.textContent = `0 of ${rows.length}`;
    count.replaceChildren(real, tally);
  }
  rows.forEach((row, i) => {
    if (!moves) return;
    onSeen(row, () => setTimeout(() => {
      row.classList.add('hit');
      const pill = at($('.pill', row), 0.16);
      const star = stars[i];
      const land = () => {
        star.classList.add('lit');
        const lit = stars.filter((s) => s.classList.contains('lit')).length;
        tally.textContent = `${lit} of ${rows.length}`;
        hit(at(star), { n: 7, r: 22, speed: 120 });
        if (lit < rows.length) return;
        stars.forEach((s, j) => setTimeout(() => hit(at(s), { n: 10, r: 60, speed: 260 }), 180 + j * 45));
      };
      hit(pill, { n: 16, r: 40 });
      if (light && on()) light.comet(...pill, ...at(star), { colour: GOLD, life: 0.7, bend: 0.12, r: 8, end: land });
      else land();
    }, 120 + (innerWidth > 600 ? i * 190 : 0)), 0.6);
  });

  /* ---------- Demos ---------- */
  const stage = $('#dstage');
  const frame = stage && stage.closest('.pn');
  const range = () => $('.cr', stage);
  document.addEventListener('demo', (e) => {
    const tab = all('#dtabs .tab')[e.detail];
    replay($('.dmeta'), 'swap', 800);
    if (!on() || !tab) return;
    const land = () => {
      frame.classList.add('lock');
      requestAnimationFrame(() => requestAnimationFrame(() => frame.classList.remove('lock')));
      hit(at(frame, 0, 0), { n: 12, r: 40 });
      hit(at(frame, 1, 1), { n: 12, r: 40 });
    };
    const from = at(tab, 0.98);
    const to = at(frame, 0, 0);
    if (Math.abs(from[1] - to[1]) < innerHeight * 1.5) spark('comet', ...from, ...to, { colour: GOLD, life: 0.34, bend: 0.15, r: 9, end: land });
  });

  /* The divider throws sparks where it leaves the frame, above and below the picture */
  let last = 0;
  if (stage) stage.addEventListener('input', () => {
    const now = performance.now();
    if (!on() || now - last < 34 || !range()) return;
    last = now;
    const r = stage.getBoundingClientRect();
    const x = r.left + (r.width * range().value) / 1000;
    [r.top - 4, r.bottom + 4].forEach((y, i) => {
      if (y > 60 && y < innerHeight) spark('burst', x, y, { n: 3, colours: COLOURS, speed: 150, gravity: i ? 500 : 260, up: !i, r: 4 });
    });
  });

  /* One slow sweep the first time it is seen, so visitors see the divider moves.
     Any touch, click or key stops it for good. */
  let hintDone = !moves;
  const stopHint = () => { hintDone = true; };
  if (stage) ['pointerdown', 'keydown', 'wheel'].forEach((t) => stage.addEventListener(t, stopHint, { passive: true }));
  onSeen(stage, () => {
    if (hintDone || !range()) return;
    const mine = range();
    const t0 = performance.now() + 400;
    const step = (now) => {
      if (hintDone || range() !== mine) return;
      if (on() && now < t0) { requestAnimationFrame(step); return; }
      const k = on() ? Math.min(1, Math.max(0, (now - t0) / 2200)) : 1;
      mine.value = String(Math.round(500 + 260 * Math.sin(k * Math.PI * 2)));
      mine.dispatchEvent(new Event('input', { bubbles: true }));
      if (k < 1) requestAnimationFrame(step);
      else hintDone = true;
    };
    requestAnimationFrame(step);
  });

  /* ---------- Copy ---------- */
  const copy = $('#cp');
  if (copy) copy.addEventListener('click', () => hit(at(copy), { n: 18, r: 50 }));

  /* ---------- F3, as in the renderer's window ---------- */
  const LOOKS = ['none', 'crt', 'lcd'];
  const NAMES = { none: 'look: none', crt: 'look: CRT', lcd: 'look: LCD' };
  const line = document.createElement('p');
  line.className = 'look-line';
  line.setAttribute('role', 'status');
  $('.nav-actions').prepend(line);
  let look = 0;
  let lineTimer = 0;
  const cycle = () => {
    look = (look + 1) % LOOKS.length;
    if (look) root.dataset.look = LOOKS[look];
    else delete root.dataset.look;
    line.textContent = NAMES[LOOKS[look]];
    clearTimeout(lineTimer);
    lineTimer = setTimeout(() => { line.textContent = ''; }, 1800);
  };
  window.addEventListener('keydown', (e) => {
    if (e.key !== 'F3' || e.ctrlKey || e.metaKey || e.altKey || e.shiftKey) return;
    e.preventDefault();
    if (!e.repeat) cycle();
  });
  const key = $('#look');
  if (key) key.addEventListener('click', cycle);

  /* ---------- Releases: a star runs along the rail, row by row ---------- */
  function wake(rail) {
    const lines = new Map();
    all('.rel-card', rail).forEach((card) => lines.set(card.offsetTop, [...(lines.get(card.offsetTop) || []), card]));
    lines.forEach((row) => onSeen(row[0], () => {
      const y = () => row[0].getBoundingClientRect().top - 20;
      const x0 = rail.getBoundingClientRect().left;
      const x1 = rail.getBoundingClientRect().right;
      const life = row.length > 1 ? 1.1 : 0.7;
      spark('comet', x0, y(), x1, y(), { colour: GOLD, life, bend: 0, r: 9 });
      row.forEach((card) => {
        const x = card.getBoundingClientRect().left + 24;
        // the comet starts slowly: the inverse of its easing, near enough
        const when = Math.sqrt((x - x0) / Math.max(1, x1 - x0)) * life * 780;
        setTimeout(() => {
          card.classList.add('woke');
          hit([x, y()], { n: 8, r: 26, speed: 130, colour: card.classList.contains('latest') ? GOLD : PINK });
        }, when);
      });
    }, 0.15));
  }
  if (moves) {
    wake($('.rel-grid'));
    const older = $('.rel-old'); // its rows have no place until it is opened
    if (older) older.addEventListener('toggle', () => wake($('.rel-grid', older)), { once: true });
  }

  /* ---------- The end: thin wedges aimed at the headline ---------- */
  const band = $('.closing-band');
  if (band) {
    const svgNS = 'http://www.w3.org/2000/svg';
    const svg = document.createElementNS(svgNS, 'svg');
    svg.setAttribute('class', 'b-focus');
    svg.setAttribute('viewBox', '0 0 1000 500');
    svg.setAttribute('preserveAspectRatio', 'none');
    svg.setAttribute('aria-hidden', 'true');
    const cx = 330;
    const cy = 250;
    let d = '';
    for (let i = 0; i < 90; i++) {
      // fixed pseudo-random spread so the pattern is the same on every visit
      const r = Math.sin(i * 91.7) * 43758.5453;
      const jitter = r - Math.floor(r);
      const a = (i / 90) * Math.PI * 2 + jitter * 0.05;
      const inner = 230 + jitter * 120;
      const w = 0.004 + jitter * 0.01;
      const p = (ang, rad) => `${(cx + Math.cos(ang) * rad).toFixed(1)} ${(cy + Math.sin(ang) * rad).toFixed(1)}`;
      d += `M${p(a, inner)} L${p(a - w, 1200)} L${p(a + w, 1200)} Z `;
    }
    const path = document.createElementNS(svgNS, 'path');
    path.setAttribute('d', d);
    path.setAttribute('fill', 'currentColor');
    svg.appendChild(path);
    band.prepend(svg);
    onSeen(band, () => {
      const [x, y] = at(band, 0.33, 0.5);
      spark('warp', x, y, { colours: [GOLD, PINK, PAPER], n: 120, life: 0.8 });
    }, 0.45);
  }
})();
