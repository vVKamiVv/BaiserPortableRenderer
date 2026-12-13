/* Motion and detail on top of app.js, loaded after it.
   With prefers-reduced-motion everything lands in its final state at once. */
(() => {
  'use strict';

  // Hidden-until-seen states in b.css apply only when this script runs
  document.documentElement.classList.add('js');

  const reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches;

  // Run fn once, the first time el is a fifth into view
  function onSeen(el, fn) {
    if (!el) return;
    if (reduce || !('IntersectionObserver' in window)) { fn(el); return; }
    const seenObs = new IntersectionObserver((entries) => {
      entries.forEach((e) => {
        if (!e.isIntersecting) return;
        seenObs.disconnect();
        fn(el);
      });
    }, { threshold: 0.2 });
    seenObs.observe(el);
  }

  const mark = (el) => el.classList.add('seen');
  document.querySelectorAll('.pn, h2').forEach((el) => onSeen(el, mark));

  /* Hero numbers count up: 8x, 2–8, 16x */
  document.querySelectorAll('.num-val').forEach((el) => {
    const final = el.textContent;
    const nums = final.match(/\d+/g);
    if (!nums || reduce) return;
    onSeen(el, () => {
      const t0 = performance.now();
      const dur = 900;
      const step = (now) => {
        const k = Math.min(1, (now - t0) / dur);
        const ease = 1 - (1 - k) ** 3;
        let i = 0;
        el.textContent = final.replace(/\d+/g, () => String(Math.max(1, Math.round(Number(nums[i++]) * ease))));
        if (k < 1) requestAnimationFrame(step);
        else el.textContent = final;
      };
      requestAnimationFrame(step);
    });
  });

  /* Log lines type out like terminal output: the exact readout and the check log.
     The full line stays in the page for screen readers and search; only a copy types. */
  document.querySelectorAll('.readout, .say-log').forEach((el) => {
    const text = el.textContent;
    if (reduce) return;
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
        n = Math.min(text.length, n + 2);
        shown.textContent = text.slice(0, n);
        if (n < text.length) setTimeout(tick, 18);
        else shown.classList.add('done');
      };
      tick();
    });
  });

  /* Games: stamp the Matched pills, then light the six summary stars one by one */
  const glist = document.querySelector('.glist');
  const stars = Array.from(document.querySelectorAll('.sum-stars svg'));
  onSeen(glist, () => {
    glist.classList.add('seen');
    stars.forEach((s, i) => {
      if (reduce) s.classList.add('lit');
      else setTimeout(() => s.classList.add('lit'), 250 + i * 150);
    });
  });

  /* Comparison slider: one slow sweep the first time it is seen, so visitors see
     the divider moves. Any touch, click or key stops it for good. */
  const stage = document.getElementById('dstage');
  let hintDone = reduce;
  const stopHint = () => { hintDone = true; };
  ['pointerdown', 'keydown', 'wheel'].forEach((t) => stage && stage.addEventListener(t, stopHint, { passive: true }));
  onSeen(stage, () => {
    const range = stage.querySelector('.cr');
    if (hintDone || !range) return;
    const t0 = performance.now();
    const dur = 2200;
    const step = (now) => {
      if (hintDone) return;
      const k = Math.min(1, (now - t0) / dur);
      range.value = String(Math.round(500 + 260 * Math.sin(k * Math.PI * 2)));
      range.dispatchEvent(new Event('input'));
      if (k < 1) requestAnimationFrame(step);
      else hintDone = true;
    };
    setTimeout(() => requestAnimationFrame(step), 400);
  });

  /* Closing band: manga focus lines, thin wedges aimed at the headline */
  const band = document.querySelector('.closing-band');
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
  }
})();
