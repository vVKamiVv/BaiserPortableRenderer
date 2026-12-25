/* Short effects over the page, for any Baiser site. Everything is made of the one marker, the four-point star.
   The canvas is drawn only while something is on it. Positions are in the window, in pixels.
   `keepOut`, if given, returns rectangles that are always left clear: here, the demo footage. */
function starlight(canvas, keepOut) {
  const g = canvas.getContext("2d");
  const pick = (list) => list[Math.floor(Math.random() * list.length)];
  const between = (a, b) => a + Math.random() * (b - a);
  let w = 0, h = 0, bits = [], last = 0, busy = false;

  const size = () => {
    const d = Math.min(2, devicePixelRatio || 1);
    w = canvas.clientWidth || innerWidth; h = innerHeight; // without the scrollbar
    canvas.width = w * d; canvas.height = h * d;
    g.setTransform(d, 0, 0, d, 0, 0);
  };
  const shape = (x, y, r, turn = 0, thin = 0.26) => {
    g.beginPath();
    for (let i = 0; i < 8; i += 1) {
      const a = turn + (i * Math.PI) / 4, d = i % 2 ? r * thin : r;
      g.lineTo(x + Math.sin(a) * d, y - Math.cos(a) * d);
    }
    g.closePath();
  };
  const line = (x0, y0, x1, y1, width) => { g.lineWidth = width; g.beginPath(); g.moveTo(x0, y0); g.lineTo(x1, y1); g.stroke(); };

  function tick(now) {
    const dt = Math.min(0.05, Math.max(0, (now - last) / 1000)), left = [], ends = [];
    last = now;
    g.clearRect(0, 0, w, h);
    g.lineCap = "round";
    bits.forEach((b) => {
      if (b.wait > 0) { b.wait -= dt; left.push(b); return; }
      b.t += dt / b.life;
      if (b.t >= 1) { if (b.end) ends.push(b.end); return; }
      b.draw(b, dt);
      left.push(b);
    });
    g.globalAlpha = 1;
    if (keepOut) keepOut().forEach((r) => g.clearRect(r.left, r.top, r.width, r.height));
    bits = left;
    ends.forEach((end) => end());
    busy = bits.length > 0;
    if (busy) requestAnimationFrame(tick);
  }
  const add = (life, wait, draw, more) => {
    if (bits.length > 900) return;
    bits.push({ t: 0, life, wait, draw, ...more });
    if (busy) return;
    busy = true;
    last = performance.now();
    requestAnimationFrame(tick);
  };

  /* Sparks from a point: streaks and small stars, pulled down as they fade */
  function burst(x, y, { n = 16, colours, speed = 260, gravity = 420, wait = 0, up = false, r = 6 }) {
    for (let i = 0; i < n; i += 1) {
      const a = up ? between(-Math.PI * 0.92, -Math.PI * 0.08) : ((i + Math.random()) / n) * Math.PI * 2, v = speed * between(0.35, 1.1);
      add(between(0.4, 0.85), wait, (b, dt) => {
        b.vy += gravity * dt; b.vx *= 1 - 2.2 * dt; b.vy *= 1 - 1.4 * dt;
        b.x += b.vx * dt; b.y += b.vy * dt; b.turn += b.spin * dt;
        g.globalAlpha = 1 - b.t * b.t; g.fillStyle = g.strokeStyle = b.c;
        if (b.star) { shape(b.x, b.y, b.r * (1.1 - b.t * 0.7), b.turn); g.fill(); } else line(b.x, b.y, b.x - b.vx * 0.055, b.y - b.vy * 0.055, 1.7 * (1 - b.t) + 0.3);
      }, { x, y, vx: Math.cos(a) * v, vy: Math.sin(a) * v, c: pick(colours), star: i % 3 === 0, r: between(0.6, 1.2) * r, turn: Math.random() * 3, spin: between(-5, 5) });
    }
  }
  /* The outline of a star that opens and thins out */
  function ring(x, y, { colour, r = 60, life = 0.55, wait = 0, turn = 0 }) {
    add(life, wait, (b) => {
      const k = 1 - (1 - b.t) ** 3;
      g.globalAlpha = (1 - b.t) ** 1.4; g.strokeStyle = colour; g.lineWidth = 2.6 * (1 - b.t) + 0.4;
      shape(x, y, r * k, turn + k * 0.5, 0.3); g.stroke();
    });
  }
  /* A star that flies from one place to another in an arc */
  function comet(x0, y0, x1, y1, { colour, life = 0.62, bend = 0.22, wait = 0, r = 11, end }) {
    const cx = (x0 + x1) / 2 - (y1 - y0) * bend, cy = (y0 + y1) / 2 + (x1 - x0) * bend;
    const at = (t) => { const u = 1 - t; return [u * u * x0 + 2 * u * t * cx + t * t * x1, u * u * y0 + 2 * u * t * cy + t * t * y1]; };
    add(life, wait, (b) => {
      const ease = (t) => t * t * (1.6 - 0.6 * t);
      g.fillStyle = g.strokeStyle = colour;
      for (let i = 14; i > 0; i -= 1) {
        const [ax, ay] = at(ease(Math.max(0, b.t - i * 0.016))), [bx, by] = at(ease(Math.max(0, b.t - (i - 1) * 0.016)));
        g.globalAlpha = (1 - i / 15) * 0.75;
        line(ax, ay, bx, by, r * 0.55 * (1 - i / 15) + 0.5);
      }
      g.globalAlpha = 1;
      const [x, y] = at(ease(b.t));
      shape(x, y, r, b.t * 5); g.fill();
    }, { end });
  }
  /* A star let go: it drops from where it was and leaves a tail */
  function drop(x, y, { colour, wait = 0, r = 7 }) {
    add(between(0.7, 1.1), wait, (b, dt) => {
      b.v += 1500 * dt; b.y += b.v * dt; b.x -= b.v * 0.1 * dt;
      g.globalAlpha = 1 - b.t; g.fillStyle = g.strokeStyle = colour;
      line(b.x, b.y, b.x + b.v * 0.012, b.y - b.v * 0.12, 1.8);
      shape(b.x, b.y, r, b.t * 4); g.fill();
    }, { x, y, v: -120 });
  }
  /* The sky comes down: large stars that break on the lower edge of the window */
  function rain(n, colours, spark = "#ffffff") {
    for (let i = 0; i < n; i += 1) {
      const c = pick(colours), v = between(1100, 1900), x = between(0.02, 1.2) * w, r = between(7, 20), life = (h + 120) / v;
      add(life, (i / n) * 1.7 + Math.random() * 0.12, (b, dt) => {
        b.y += v * dt; b.x -= v * 0.2 * dt;
        g.fillStyle = g.strokeStyle = c;
        g.globalAlpha = 0.28; line(b.x, b.y, b.x + v * 0.045, b.y - v * 0.225, r * 0.42);
        g.globalAlpha = 0.6; line(b.x, b.y, b.x + v * 0.022, b.y - v * 0.11, r * 0.2);
        g.globalAlpha = 1; shape(b.x, b.y, r, b.t * 6 + i); g.fill();
      }, { x, y: -60, end: () => { const at = x - (h + 120) * 0.2; burst(at, h - 2, { n: 9, colours: [c, spark], speed: 420, gravity: 900, up: true, r: 5 }); ring(at, h - 2, { colour: c, r: r * 5 }); } });
    }
  }
  /* Stars rushing past, out of a point or back into it */
  function warp(x, y, { colours, n = 90, life = 0.5, back = false }) {
    const far = Math.hypot(w, h) * 0.75;
    for (let i = 0; i < n; i += 1) {
      const a = Math.random() * Math.PI * 2, r0 = between(12, 160), wait = Math.random() * 0.14, cos = Math.cos(a), sin = Math.sin(a), c = pick(colours), thick = between(0.7, 2.4);
      add(life, wait, (b) => {
        const t = back ? 1 - b.t : b.t, r = r0 + far * t * t * t, tail = 8 + far * 0.3 * t * t;
        g.globalAlpha = Math.min(1, b.t * 5) * (1 - b.t * 0.5); g.strokeStyle = c;
        line(x + cos * r, y + sin * r, x + cos * (r + tail), y + sin * (r + tail), thick);
      });
    }
  }
  /* One bright cut across the page */
  function slash(x0, y0, x1, y1, { colour, width = 9, life = 0.42, wait = 0 }) {
    const d = Math.hypot(x1 - x0, y1 - y0) || 1, nx = -(y1 - y0) / d, ny = (x1 - x0) / d;
    add(life, wait, (b) => {
      const head = Math.min(1, b.t / 0.35), k = 1 - (1 - head) ** 2, thick = width * (1 - Math.max(0, b.t - 0.25) / 0.75);
      const ex = x0 + (x1 - x0) * k, ey = y0 + (y1 - y0) * k, mx = (x0 + ex) / 2, my = (y0 + ey) / 2;
      g.globalAlpha = 1; g.fillStyle = colour;
      g.beginPath(); g.moveTo(x0, y0); g.lineTo(mx + (nx * thick) / 2, my + (ny * thick) / 2); g.lineTo(ex, ey); g.lineTo(mx - (nx * thick) / 2, my - (ny * thick) / 2); g.closePath(); g.fill();
    });
  }
  const clear = () => { bits = []; g.clearRect(0, 0, w, h); };
  size();
  addEventListener("resize", size);
  return { burst, ring, comet, drop, rain, warp, slash, clear };
}

/* From one card to another: the new one is cut in along a slant over the old one. `go` changes the page.
   `dim` darkens the old one behind it: not where there is footage, which keeps its colours. */
const SLANT_IN = ["polygon(62% 0, 62% 0, 38% 100%, 38% 100%)", "polygon(-26% 0, 150% 0, 126% 100%, -50% 100%)"];
function cutTo(go, landed, dim = true) {
  const timing = { duration: 460, easing: "cubic-bezier(.7,0,.15,1)", fill: "both" };
  if (!document.startViewTransition || document.hidden) {
    go();
    landed.animate({ clipPath: SLANT_IN }, { ...timing, fill: "none" });
    return Promise.resolve();
  }
  const change = document.startViewTransition(go);
  change.ready.then(() => {
    const page = document.documentElement;
    page.animate({ clipPath: SLANT_IN }, { ...timing, pseudoElement: "::view-transition-new(root)" });
    if (dim) page.animate({ filter: ["none", "brightness(.35)"], transform: ["none", "scale(1.05)"] }, { ...timing, pseudoElement: "::view-transition-old(root)" });
  }).catch(() => { /* the browser skipped the cut, the page has changed all the same */ });
  return change.finished.catch(() => {});
}
