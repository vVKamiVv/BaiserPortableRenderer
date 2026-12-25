(() => {
  'use strict';

  const MEDIA_BASE = 'media/';

  const mediaUrl = (file) => MEDIA_BASE + file;

  /* ========================================================================
     1. Mobile Nav
     ======================================================================== */
  const reduceMotion = window.matchMedia('(prefers-reduced-motion: reduce)').matches;

  const menuBtn = document.getElementById('menu-toggle');
  const navLinks = document.getElementById('nav-links');
  if (menuBtn && navLinks) {
    const setMenu = (open) => {
      navLinks.classList.toggle('open', open);
      menuBtn.setAttribute('aria-expanded', String(open));
      if (open) navLinks.querySelector('a').focus(); // the links come before the button in the page
    };
    menuBtn.addEventListener('click', () => setMenu(!navLinks.classList.contains('open')));
    navLinks.querySelectorAll('a').forEach((a) => a.addEventListener('click', () => setMenu(false)));
    window.addEventListener('keydown', (e) => {
      if (e.key !== 'Escape' || !navLinks.classList.contains('open')) return;
      setMenu(false);
      menuBtn.focus();
    });
  }

  /* ========================================================================
     2. Static Video Hydration (#hero-vid, #exact-vid) + Media Controls
     ======================================================================== */
  // Videos playing on their own pause off screen and pick up again when seen
  const autoPaused = new WeakSet();
  const offscreenObs = 'IntersectionObserver' in window
    ? new IntersectionObserver((entries) => entries.forEach((e) => {
        const v = e.target;
        if (!e.isIntersecting) {
          if (!v.paused) { v.pause(); autoPaused.add(v); }
        } else if (autoPaused.has(v)) {
          autoPaused.delete(v);
          v.play().catch(() => {});
        }
      }))
    : null;

  // a clip may have a second version for narrow screens, with its panels one above another
  const narrow = window.matchMedia('(max-width: 760px)');
  const hydrate = (vid) => {
    const pick = (name) => (narrow.matches && vid.getAttribute(`${name}-tall`)) || vid.getAttribute(name);
    const poster = pick('data-poster');
    const src = pick('data-media');
    if (poster) vid.poster = mediaUrl(poster);
    if (src) {
      vid.src = mediaUrl(src);
      vid.load();
      // it starts, and loads, when it is first seen
      if (offscreenObs) {
        if (!reduceMotion) autoPaused.add(vid);
        offscreenObs.unobserve(vid);
        offscreenObs.observe(vid);
      } else if (!reduceMotion) {
        vid.play().catch(() => {});
      }
    }
  };
  document.querySelectorAll('video[data-media]').forEach(hydrate);
  narrow.addEventListener?.('change', () => document.querySelectorAll('video[data-media-tall]').forEach(hydrate));

  const canFill = Boolean(document.fullscreenEnabled || document.webkitFullscreenEnabled);
  function bindVideoControls(ctrlEl, getVideo, getFsTarget) {
    if (!ctrlEl) return;
    const playBtn = ctrlEl.querySelector('[data-act="play"]');
    const fsBtn = ctrlEl.querySelector('[data-act="fs"]');

    const syncPlayLabel = () => {
      const v = getVideo();
      // an iPhone shows only a video of the page in full screen, and only in its own player
      if (fsBtn) fsBtn.hidden = !canFill && !(v && v.isConnected && v.webkitEnterFullscreen);
      if (!playBtn || !v) return;
      playBtn.textContent = v.paused ? 'Play' : 'Pause';
    };

    if (playBtn) {
      playBtn.addEventListener('click', () => {
        const v = getVideo();
        if (!v) return;
        if (v.paused) {
          v.play().catch(() => {});
        } else {
          v.pause();
        }
        syncPlayLabel();
      });
    }

    if (fsBtn) {
      fsBtn.addEventListener('click', () => {
        const target = getFsTarget ? getFsTarget() : getVideo();
        if (!target) return;
        if (document.fullscreenElement) {
          document.exitFullscreen().catch(() => {});
        } else if (target.requestFullscreen) {
          target.requestFullscreen().catch(() => {});
        } else if (target.webkitRequestFullscreen) {
          target.webkitRequestFullscreen();
        } else if (getVideo().webkitEnterFullscreen) {
          getVideo().webkitEnterFullscreen();
        }
      });
    }

    const initialVid = getVideo();
    if (initialVid) {
      initialVid.addEventListener('play', syncPlayLabel);
      initialVid.addEventListener('pause', syncPlayLabel);
      syncPlayLabel();
    }

    return syncPlayLabel;
  }

  document.querySelectorAll('.mctl[data-for]').forEach((ctrl) => {
    const vid = document.getElementById(ctrl.getAttribute('data-for'));
    bindVideoControls(ctrl, () => vid, () => vid);
  });

  /* ========================================================================
     3. Interactive 10-Demo Reel (#demo)
     ======================================================================== */
  const DEMOS = [
    {
      id: 'resolution',
      kind: 'slider',
      title: 'PSP vs 4x',
      desc: 'Drag the divider. On the left the PSP’s own 480 × 272, magnified four times; on the right the same frames drawn at 4x with 4x MSAA.',
      src: 'cmp-resolution.mp4',
      left: '480 × 272',
      right: '4x, 4x MSAA',
      alt: 'The PSP’s 480 by 272 magnified four times beside the same frames at 4x with 4x MSAA, split by a divider',
      dl: [
        ['Left', '480 × 272, as the PSP draws'],
        ['Right', '1920 × 1088 (4x), 4x MSAA'],
        ['Scales', '1 to 8, or 0 to fit the display'],
      ],
    },
    {
      id: 'msaa',
      kind: 'slider',
      title: 'MSAA',
      desc: 'Both sides at 4x. Without MSAA every edge steps one pixel at a time; with 4 samples a pixel the edges are smooth.',
      src: 'cmp-msaa.mp4',
      left: 'No MSAA',
      right: '4x MSAA',
      alt: 'The scene at 4x without MSAA beside the same frames with 4x MSAA, split by a divider',
      dl: [
        ['Picture', '1920 × 1088 (4x)'],
        ['Left', 'No MSAA'],
        ['Right', '4 samples'],
        ['Option', '<code>bpr_backend_options(4, 4, 0)</code>'],
      ],
    },
    {
      id: 'aniso',
      kind: 'slider',
      title: 'Anisotropic filtering',
      desc: 'The floor toward the horizon. With mip levels alone it blurs into a smear; with 16x anisotropic filtering its tiles stay sharp into the distance.',
      src: 'cmp-aniso.mp4',
      left: 'Mip levels only',
      right: '16x anisotropic',
      alt: 'The floor at 4x with 4x MSAA, without and with 16x anisotropic filtering, split by a divider',
      dl: [
        ['Picture', '4x, 4x MSAA'],
        ['Left', 'Mip levels, as the PSP filters'],
        ['Right', '16 samples'],
        ['Option', '<code>bpr_backend_anisotropy(16)</code>'],
      ],
    },
    {
      id: 'texture-pack',
      kind: 'slider',
      title: 'Texture packs',
      desc: 'The scene’s own textures against a replacement pack in PPSSPP’s format, at 8 times their width and height. The pack is the demo’s own, made by tools/demo_pack.py.',
      src: 'cmp-pack.mp4',
      left: 'The scene’s textures',
      right: 'A texture pack',
      alt: 'The scene’s own textures beside a texture pack in PPSSPP’s format, split by a divider',
      dl: [
        ['Format', 'PPSSPP’s, unchanged'],
        ['Images', 'PNG, DDS, KTX2, ZIM'],
        ['Budget', '<code>BPR_PACK_MB</code>, 512 by default'],
      ],
    },
    {
      id: 'upscale',
      kind: 'slider',
      title: 'Texture upscaling',
      desc: 'No pack: the scene’s own textures filtered to 4 times their width and height. Diagonal edges and the glow come out smooth, straight lines stay sharp. The lower middle of the picture, magnified twice.',
      src: 'cmp-upscale.mp4',
      left: 'The scene’s textures',
      right: 'Upscaled 4x',
      alt: 'A cube’s panel at 4x with 4x MSAA, with the scene’s own textures and with them upscaled four times, split by a divider',
      dl: [
        ['Picture', '4x, 4x MSAA'],
        ['Right', 'Textures 4 times larger each way'],
        ['Option', '<code>bpr_backend_upscale(4)</code>'],
      ],
    },
    {
      id: 'widescreen',
      kind: 'slider',
      title: 'Widescreen',
      desc: 'Both at 4x with 4x MSAA. On the left the PSP’s own field of view; on the right the same frames at 21:9, with more of the scene at each side.',
      src: 'cmp-wide.mp4',
      left: 'The PSP’s shape',
      right: '21:9',
      alt: 'The scene at the PSP’s aspect beside the same frames at 21:9, which show more at each side, split by a divider',
      dl: [
        ['Left', 'The PSP’s aspect, about 16:9'],
        ['Right', '2.37:1 (21:9)'],
        ['Option', '<code>bpr_backend_widescreen(2.37f)</code>'],
      ],
    },
    {
      id: 'crt',
      kind: 'slider',
      title: 'CRT look',
      desc: 'The PSP’s 480 × 272 in a 1920 × 1080 window, its middle magnified twice. The CRT look draws a scanline for each PSP line and an aperture grille, in the window only.',
      src: 'cmp-crt.mp4',
      left: 'No pass',
      right: 'CRT look',
      alt: 'The middle of a 1920 by 1080 window showing the PSP’s picture, plain and with the CRT look, split by a divider',
      dl: [
        ['Window', '1920 × 1080'],
        ['Right', 'CRT look; F3 cycles none, CRT, LCD'],
        ['Option', '<code>bpr_window_post(0, 0, BPR_LOOK_CRT)</code>'],
      ],
    },
    {
      id: '4k',
      kind: 'video',
      title: '4K',
      desc: 'The scene drawn at 8 times the PSP’s resolution with 4x MSAA, then zoomed from the whole frame down to its own pixels.',
      src: '4k.mp4',
      poster: '4k.jpg',
      alt: 'The demo zoomed from the whole frame down to single pixels at 3840 by 2176',
      dl: [
        ['Picture', '3840 × 2176 (8x)'],
        ['MSAA', '4 samples'],
        ['Option', '<code>bpr_backend_options(8, 4, 0)</code>'],
      ],
    },
    {
      id: 'reverb',
      kind: 'audio',
      title: 'Room reverb',
      desc: 'A ping every half second, heard through the reverb. For 12 seconds the scene stands in an open field; then a hall 40 m across closes round it, and the 128 rays from the camera find the walls: the tail grows from 0.1 s to 2 s.',
      tracks: [{ label: 'Field → Hall', src: 'reverb.mp3', level: '82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 83 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 82 0 85 23 96 35 99 36 98 36 99 36 99 36 99 36 99 36 99 36 99 36 99 35 98 36 99 36 99 37 99 37 99 37 100 38 100 38 100 38 100 38 100 38 99 37 99 37 99 37' }],
      scale: 20,
      zones: [
        { start: 0, end: 12, name: 'Open field', metres: 12, open: 0.97, tail: 0.12 },
        { start: 12, end: 24, name: 'Closed hall', metres: 14, open: 0, tail: 2.0 },
      ],
      dl: [
        ['Field (measured)', '12 m, 97% open, 0.12 s'],
        ['Hall (measured)', '14 m, closed, 2.0 s'],
        ['Option', '<code>bpr_backend_room(units_per_metre)</code>'],
      ],
    },
    {
      id: 'reverb-gow',
      kind: 'audio',
      title: 'Reverb in God of War',
      desc: 'God of War: Chains of Olympus, whose recomp draws with a runtime of its own and takes only the room from this library. Ten seconds each in the fields, the throne room and the foyer hallway, the game’s own sound through the reverb; switch between off and on at any point. The rays find the fields wide and mostly open, the throne room large and mostly closed, the hallway small and closed.',
      tracks: [
        { label: 'Reverb off', src: 'gow-reverb-off.mp3', level: '22 26 31 27 7 2 5 12 25 23 22 17 15 13 9 6 6 6 4 32 24 17 38 41 21 18 19 19 15 44 100 0 15 25 25 33 19 2 2 4 6 13 13 12 12 14 17 11 14 20 18 24 31 21 28 44 28 30 14 18 14 15 15 12 0 21 26 30 28 8 3 3 5 9 14 13 12 13 17 12 13 18 18 17 18 20 18 28 41 31 20 14 14 15 14 15' },
        { label: 'Reverb on', src: 'gow-reverb-on.mp3', level: '22 26 31 27 7 2 5 12 25 23 22 17 15 13 9 6 6 6 4 32 24 17 38 41 21 18 19 20 16 44 100 0 15 25 25 33 19 2 2 4 6 14 13 12 12 14 17 11 14 20 17 24 31 21 28 44 28 30 14 17 14 16 15 11 0 21 26 30 28 8 3 3 5 9 14 13 12 13 17 12 13 18 18 17 18 20 18 28 41 31 20 14 14 16 13 14' },
      ],
      scale: 48,
      zones: [
        { start: 0, end: 10.25, name: 'Fields', metres: 41, open: 0.77, tail: 0.95 },
        { start: 10.25, end: 20.75, name: 'Throne room', metres: 17, open: 0.12, tail: 1.6 },
        { start: 20.75, end: 31, name: 'Foyer hallway', metres: 10, open: 0.02, tail: 1.3 },
      ],
      dl: [
        ['Fields', '41 m, 77% open, 0.95 s'],
        ['Throne room', '17 m, 12% open, 1.6 s'],
        ['Foyer hallway', '10 m, 2% open, 1.3 s'],
      ],
    },
  ];

  const tabsEl = document.getElementById('dtabs');
  const panelEl = document.getElementById('dpanel');
  const stageEl = document.getElementById('dstage');
  const dctlEl = document.getElementById('dctl');
  const dtitleEl = document.getElementById('dtitle');
  const ddescEl = document.getElementById('ddesc');
  const ddlEl = document.getElementById('ddl');
  const dposEl = document.getElementById('dpos');
  const tabBtns = Array.from(tabsEl ? tabsEl.querySelectorAll('.tab') : []);

  let activeIdx = 0;
  let activeCleanup = null;
  let activeVideo = null;

  const syncDemoCtl = bindVideoControls(
    dctlEl,
    () => activeVideo,
    () => stageEl.parentElement // the frame: the stage keeps its shape inside it
  );

  // What the picture shows, under it: the text for both sides of a comparison, or one line
  const stripEl = document.getElementById('dstrip');
  const caption = (...texts) => stripEl.replaceChildren(...texts.map((text) => {
    const el = document.createElement('span');
    el.textContent = text;
    return el;
  }));

  // The clips are big: the first one is fetched when the visitor comes near, not with the page
  const near = new Promise((come) => {
    if (!stageEl || !('IntersectionObserver' in window)) { come(); return; }
    new IntersectionObserver((entries, eye) => {
      if (!entries.some((e) => e.isIntersecting)) return;
      eye.disconnect();
      come();
    }, { rootMargin: '700px 0px' }).observe(stageEl);
  });

  // The demo rests while it is out of view. Sound goes on: people listen to it while they read.
  let stageSeen = true;
  let onStage = null; // set by the demo that is up
  if (stageEl && 'IntersectionObserver' in window) {
    new IntersectionObserver((entries) => {
      stageSeen = entries[entries.length - 1].isIntersecting;
      if (onStage) onStage();
    }).observe(stageEl);
  }
  // Plays a video only while the stage is in view. Returns what starts it.
  function playInView(vid, refused = () => {}) {
    let waiting = false;
    const start = () => {
      waiting = !stageSeen;
      if (stageSeen) vid.play().catch(refused);
    };
    const follow = () => {
      if (stageSeen) { if (waiting) start(); }
      else if (!vid.paused) { vid.pause(); waiting = true; }
    };
    return { start, follow };
  }

  function fmtTime(sec) {
    if (!Number.isFinite(sec) || sec < 0) return '0:00';
    const m = Math.floor(sec / 60);
    const s = Math.floor(sec % 60);
    return `${m}:${String(s).padStart(2, '0')}`;
  }

  function mountSlider(demo) {
    stageEl.style.aspectRatio = '';
    stageEl.parentElement.style.removeProperty('--ar');
    stageEl.style.setProperty('--p', '50%');
    stageEl.innerHTML = `
      <canvas class="cmpc" role="img" width="1920" height="1088" aria-label="${demo.alt}"></canvas>
      <div class="stage-loading" role="status">Loading the comparison…</div>
      <div class="cline" aria-hidden="true">
        <div class="chandle"><span class="chandle-inner">◂▸</span></div>
      </div>
      <input class="cr" type="range" min="0" max="1000" step="10" value="500"
             aria-label="Comparison split between ${demo.left} and ${demo.right}"
             aria-valuetext="50% ${demo.left}, 50% ${demo.right}">
    `;
    caption(`◂ ${demo.left}`, `${demo.right} ▸`);

    dctlEl.style.display = 'flex';

    const canvas = stageEl.querySelector('.cmpc');
    const ctx = canvas.getContext('2d');
    const range = stageEl.querySelector('.cr');
    const loading = stageEl.querySelector('.stage-loading');

    const vid = document.createElement('video');
    vid.muted = true;
    vid.loop = true;
    vid.playsInline = true;
    vid.crossOrigin = 'anonymous';
    vid.preload = 'auto';
    activeVideo = vid;
    if (syncDemoCtl) syncDemoCtl();

    let pct = 0.5;
    let dirty = true;
    let rafId = 0;
    let destroyed = false;
    let layout = 'sbs'; // auto-detected on loadedmetadata

    const show = playInView(vid, (err) => {
      // AbortError: paused out of view while still loading, not refused
      if (err.name !== 'AbortError' && vid.readyState < 2) loading.textContent = 'Press Play to load the comparison.';
    });
    // one drawing loop, and only while there is something new to draw
    const draw = () => {
      if (!rafId && stageSeen && !destroyed) rafId = requestAnimationFrame(drawFrame);
    };
    onStage = () => { show.follow(); draw(); };

    const updateSplit = (val) => {
      pct = Math.max(0, Math.min(1, val / 1000));
      dirty = true;
      draw();
      const pNum = Math.round(pct * 100);
      stageEl.style.setProperty('--p', `${pNum}%`);
      range.setAttribute('aria-valuetext', `${pNum}% ${demo.left}, ${100 - pNum}% ${demo.right}`);
    };

    range.addEventListener('input', () => updateSplit(Number(range.value)));
    const stopDrag = () => {
      stageEl.classList.remove('dragging');
      document.body.classList.remove('dragging-slider');
    };
    range.addEventListener('pointerdown', () => {
      stageEl.classList.add('dragging');
      document.body.classList.add('dragging-slider');
    });
    window.addEventListener('pointerup', stopDrag, { passive: true });
    window.addEventListener('pointercancel', stopDrag, { passive: true });

    vid.addEventListener('loadedmetadata', () => {
      const vw = vid.videoWidth || 1920;
      const vh = vid.videoHeight || 1088;
      const ratio = vw / vh;

      if (ratio > 2.65) {
        layout = 'sbs';
        canvas.width = Math.round(vw / 2);
        canvas.height = vh;
      } else if (ratio < 1.35) {
        layout = 'tb';
        canvas.width = vw;
        canvas.height = Math.round(vh / 2);
      } else {
        layout = 'single';
        canvas.width = vw;
        canvas.height = vh;
      }
      stageEl.style.aspectRatio = `${canvas.width} / ${canvas.height}`;
      stageEl.parentElement.style.setProperty('--ar', canvas.width / canvas.height); // for the caption too
      if (vid.paused) vid.currentTime = 0.01; // some phones fetch a first picture only when asked for one
    });

    vid.addEventListener('error', () => {
      if (loading) loading.textContent = 'The comparison didn’t load.';
    });
    vid.addEventListener('seeked', () => { dirty = true; draw(); });

    vid.addEventListener('loadeddata', () => {
      dirty = true;
      draw();
      if (loading) loading.classList.add('hidden');
      if (syncDemoCtl) syncDemoCtl();
    });

    vid.addEventListener('play', () => { draw(); if (syncDemoCtl) syncDemoCtl(); });
    vid.addEventListener('pause', () => syncDemoCtl && syncDemoCtl());

    function drawFrame() {
      rafId = 0;
      if (destroyed) return;
      if (vid.readyState >= 2 && (dirty || !vid.paused)) {
        dirty = false;
        const vw = vid.videoWidth;
        const vh = vid.videoHeight;
        const cw = canvas.width;
        const ch = canvas.height;
        const splitX = Math.round(cw * pct);

        if (layout === 'sbs') {
          const hw = vw / 2;
          const srcSplit = hw * pct;
          if (splitX > 0) {
            ctx.drawImage(vid, 0, 0, srcSplit, vh, 0, 0, splitX, ch);
          }
          if (splitX < cw) {
            ctx.drawImage(vid, hw + srcSplit, 0, hw - srcSplit, vh, splitX, 0, cw - splitX, ch);
          }
        } else if (layout === 'tb') {
          const hh = vh / 2;
          const srcSplit = vw * pct;
          if (splitX > 0) {
            ctx.drawImage(vid, 0, 0, srcSplit, hh, 0, 0, splitX, ch);
          }
          if (splitX < cw) {
            ctx.drawImage(vid, srcSplit, hh, vw - srcSplit, hh, splitX, 0, cw - splitX, ch);
          }
        } else {
          ctx.drawImage(vid, 0, 0, vw, vh, 0, 0, cw, ch);
        }
      }
      if (!vid.paused) draw();
    }

    near.then(() => {
      if (destroyed) return;
      vid.src = mediaUrl(demo.src);
      vid.load();
      if (!reduceMotion) show.start();
    });

    return () => {
      destroyed = true;
      onStage = null;
      cancelAnimationFrame(rafId);
      window.removeEventListener('pointerup', stopDrag);
      window.removeEventListener('pointercancel', stopDrag);
      stopDrag();
      vid.pause();
      vid.removeAttribute('src');
      vid.load();
      activeVideo = null;
    };
  }

  function mountVideo(demo) {
    stageEl.style.aspectRatio = '1920 / 1088';
    stageEl.parentElement.style.setProperty('--ar', 1920 / 1088);
    stageEl.innerHTML = `
      <video class="vid" muted loop playsinline preload="metadata" poster="${mediaUrl(demo.poster)}" aria-label="${demo.alt}"></video>
    `;
    caption('bpr_demo · 3840 × 2176 (8x), 4x MSAA');
    dctlEl.style.display = 'flex';
    const vid = stageEl.querySelector('video');
    vid.src = mediaUrl(demo.src);
    activeVideo = vid;
    vid.addEventListener('play', () => syncDemoCtl && syncDemoCtl());
    vid.addEventListener('pause', () => syncDemoCtl && syncDemoCtl());
    vid.load();
    const show = playInView(vid);
    onStage = show.follow;
    if (!reduceMotion) show.start();
    if (syncDemoCtl) syncDemoCtl();

    return () => {
      onStage = null;
      vid.pause();
      vid.removeAttribute('src');
      vid.load();
      activeVideo = null;
    };
  }

  function mountAudio(demo) {
    stageEl.style.aspectRatio = 'auto';
    dctlEl.style.display = 'none';
    activeVideo = null;

    const hasAB = demo.tracks.length > 1;
    const length = demo.zones[demo.zones.length - 1].end;
    caption();
    stageEl.innerHTML = `
      <div class="aud">
        <div class="aud-room">
          <canvas class="rays" aria-hidden="true"></canvas>
          <div class="aud-side">
            <p class="aud-now"></p>
            <div class="wave" role="slider" tabindex="0" aria-label="Audio playback position" aria-valuemin="0" aria-valuemax="100" aria-valuenow="0">
              <canvas></canvas>
            </div>
            <ol class="aud-zones">${demo.zones.map((z) => `<li style="--share: ${z.end - z.start}">${z.name}</li>`).join('')}</ol>
          </div>
        </div>
        <div class="aud-bar">
          <div class="aud-left">
            <button type="button" class="play" aria-label="Play audio">▶</button>
            <span class="time">0:00 / 0:00</span>
          </div>
          ${
            hasAB
              ? `<div class="ab" role="group" aria-label="Toggle reverb">
                  <button type="button" data-i="0" aria-pressed="true">${demo.tracks[0].label}</button>
                  <button type="button" data-i="1" aria-pressed="false">${demo.tracks[1].label}</button>
                </div>`
              : ''
          }
        </div>
        <p class="aud-how">The bars are this clip’s own loudness. The rays are a drawing of the measured distance and openness, not a recording of each ray.</p>
      </div>
    `;

    const waveEl = stageEl.querySelector('.wave');
    const waveCanvas = waveEl.querySelector('canvas');
    const raysCanvas = stageEl.querySelector('.rays');
    const nowEl = stageEl.querySelector('.aud-now');
    const zoneEls = Array.from(stageEl.querySelectorAll('.aud-zones li'));
    const playBtn = stageEl.querySelector('.play');
    const timeEl = stageEl.querySelector('.time');
    const abBtns = Array.from(stageEl.querySelectorAll('.ab button'));

    const audios = demo.tracks.map((t) => {
      const a = new Audio(mediaUrl(t.src));
      a.preload = 'metadata';
      a.crossOrigin = 'anonymous';
      return a;
    });

    let activeTrack = 0;
    let isPlaying = false; // follows the current clip's play and pause events
    let rafId = 0;
    let destroyed = false;

    const levels = demo.tracks.map((track) => track.level.split(' ').map(Number)); // 96 steps, 0 to 100

    const getCur = () => audios[activeTrack];

    // it moves while a clip plays and the stage is in view; otherwise it is drawn once, when something changed
    const draw = () => {
      if (!rafId && stageSeen && !destroyed) rafId = requestAnimationFrame(drawAudioViz);
    };
    onStage = draw;

    const syncButtons = () => {
      draw();
      playBtn.textContent = isPlaying ? '❚❚' : '▶';
      playBtn.setAttribute('aria-label', isPlaying ? 'Pause audio' : 'Play audio');
    };

    const togglePlay = () => {
      const a = getCur();
      if (!a.paused) a.pause();
      else a.play().catch(() => { isPlaying = false; syncButtons(); });
    };

    playBtn.addEventListener('click', togglePlay);

    audios.forEach((a) => {
      a.addEventListener('play', () => {
        if (a === getCur()) { isPlaying = true; syncButtons(); }
      });
      a.addEventListener('pause', () => {
        if (a === getCur()) { isPlaying = false; syncButtons(); }
      });
      ['loadedmetadata', 'seeked', 'timeupdate'].forEach((t) => a.addEventListener(t, draw));
      a.addEventListener('ended', () => {
        a.currentTime = 0;
      });
    });

    abBtns.forEach((btn) => {
      btn.addEventListener('click', () => {
        const nextIdx = Number(btn.getAttribute('data-i'));
        if (nextIdx === activeTrack) return;
        const prev = getCur();
        const t = prev.currentTime;
        const wasPlaying = !prev.paused;
        prev.pause();
        activeTrack = nextIdx;
        const cur = getCur();
        cur.currentTime = Number.isFinite(t) ? t : 0;
        isPlaying = false;
        if (wasPlaying) cur.play().catch(() => { isPlaying = false; syncButtons(); });
        abBtns.forEach((b, idx) => b.setAttribute('aria-pressed', String(idx === activeTrack)));
        syncButtons();
      });
    });

    const seekToRatio = (r) => {
      const clamped = Math.max(0, Math.min(1, r));
      const a = getCur();
      if (Number.isFinite(a.duration) && a.duration > 0) {
        a.currentTime = clamped * a.duration;
      }
    };

    waveEl.addEventListener('click', (e) => {
      const rect = waveEl.getBoundingClientRect();
      seekToRatio((e.clientX - rect.left) / rect.width);
    });

    waveEl.addEventListener('keydown', (e) => {
      const a = getCur();
      if (e.key === ' ') {
        e.preventDefault();
        togglePlay();
        return;
      }
      if (!Number.isFinite(a.duration) || a.duration <= 0) return;
      if (e.key === 'ArrowRight' || e.key === 'ArrowUp') {
        e.preventDefault();
        a.currentTime = Math.min(a.duration, a.currentTime + 2);
      } else if (e.key === 'ArrowLeft' || e.key === 'ArrowDown') {
        e.preventDefault();
        a.currentTime = Math.max(0, a.currentTime - 2);
      } else if (e.key === 'Home' || e.key === 'End') {
        e.preventDefault();
        a.currentTime = e.key === 'Home' ? 0 : Math.max(0, a.duration - 0.1);
      }
    });

    // a canvas as sharp as the screen, drawn in CSS pixels
    const sheet = (canvas) => {
      const w = canvas.clientWidth;
      const h = canvas.clientHeight;
      const k = Math.min(2, window.devicePixelRatio || 1);
      if (canvas.width !== Math.round(w * k) || canvas.height !== Math.round(h * k)) {
        canvas.width = Math.round(w * k);
        canvas.height = Math.round(h * k);
      }
      const ctx = canvas.getContext('2d');
      ctx.setTransform(k, 0, 0, k, 0, 0);
      ctx.clearRect(0, 0, w, h);
      return [ctx, w, h];
    };

    // The room round the camera, to scale. While the clip plays, a sound leaves the camera twice a second
    // and lights each wall it reaches.
    const RAYS = 64;
    function drawRays(zone, wet, cur) {
      const [ctx, w] = sheet(raysCanvas);
      const c = w / 2;
      const edge = c - 1;
      const perMetre = edge / demo.scale;
      const front = isPlaying && !reduceMotion ? (cur % 0.5) / 0.5 * edge * 1.15 : -1;

      ctx.font = '500 11px "JetBrains Mono", monospace';
      ctx.lineWidth = 1;
      [demo.scale / 2, demo.scale].forEach((m) => {
        ctx.beginPath();
        ctx.arc(c, c, m * perMetre, 0, Math.PI * 2);
        ctx.strokeStyle = 'rgba(201,209,230,0.16)';
        ctx.stroke();
        ctx.fillStyle = '#8f9abb';
        ctx.textAlign = 'center';
        ctx.fillText(`${m} m`, c, c - m * perMetre + 14);
      });

      for (let i = 0; i < RAYS; i++) {
        const a = ((i + 0.5) / RAYS) * Math.PI * 2;
        const sky = ((i * 19) % RAYS) / RAYS < zone.open;
        const r = sky ? edge : Math.min(edge, zone.metres * perMetre * (1 + 0.13 * Math.sin(i * 3.1)));
        const x = c + Math.cos(a) * r;
        const y = c + Math.sin(a) * r;
        ctx.beginPath();
        ctx.moveTo(c, c);
        ctx.lineTo(x, y);
        ctx.strokeStyle = sky ? 'rgba(201,209,230,0.13)' : wet ? 'rgba(217,43,107,0.5)' : 'rgba(143,154,187,0.25)';
        ctx.stroke();
        if (sky) continue;
        const struck = wet && front >= r ? Math.max(0, 1 - (front - r) / (edge * 0.5)) : 0;
        ctx.beginPath();
        ctx.arc(x, y, 2 + struck * 2.5, 0, Math.PI * 2);
        ctx.fillStyle = wet ? (struck ? '#f7e0ab' : '#e5c07b') : '#6b7596';
        ctx.fill();
      }

      if (front > 0 && front < edge) {
        ctx.beginPath();
        ctx.arc(c, c, front, 0, Math.PI * 2);
        ctx.strokeStyle = `rgba(244,241,234,${0.4 * (1 - front / edge)})`;
        ctx.stroke();
      }
      ctx.beginPath(); // the camera, where the rays start
      ctx.arc(c, c, 4, 0, Math.PI * 2);
      ctx.fillStyle = '#f4f1ea';
      ctx.fill();
    }

    function drawWave(prog, wet) {
      const [ctx, w, h] = sheet(waveCanvas);
      const bars = levels[activeTrack];
      const step = w / bars.length;
      bars.forEach((level, i) => {
        const bh = Math.max(2, (level / 100) * (h - 4));
        ctx.fillStyle = i / bars.length > prog ? 'rgba(201,209,230,0.26)' : wet ? '#f2619a' : '#8f9abb';
        ctx.fillRect(i * step, (h - bh) / 2, Math.max(1, step - Math.min(3, step * 0.35)), bh);
      });
      ctx.fillStyle = '#e5c07b';
      ctx.fillRect(Math.min(w - 2, prog * w), 0, 2, h);
    }

    let told = '';
    function drawAudioViz() {
      rafId = 0;
      if (destroyed) return;
      const a = getCur();
      const dur = Number.isFinite(a.duration) && a.duration > 0 ? a.duration : length;
      const cur = a.currentTime || 0;
      const prog = Math.min(1, cur / dur);
      const wet = !hasAB || activeTrack === 1;

      timeEl.textContent = `${fmtTime(cur)} / ${fmtTime(dur)}`;
      waveEl.setAttribute('aria-valuenow', String(Math.round(prog * 100)));
      waveEl.setAttribute('aria-valuetext', `${fmtTime(cur)} of ${fmtTime(dur)}`);

      const found = demo.zones.findIndex((zone) => cur < zone.end);
      const z = found < 0 ? demo.zones.length - 1 : found; // at the very end: still the last room
      const zone = demo.zones[z];
      if (told !== `${z} ${wet}`) {
        told = `${z} ${wet}`;
        const open = zone.open ? `${Math.round(zone.open * 100)}% open` : 'closed';
        const parts = [`${zone.metres} m to the walls`, open, wet ? `${zone.tail} s tail` : 'reverb off'];
        const name = document.createElement('strong');
        name.textContent = zone.name;
        nowEl.replaceChildren(name, ...parts.map((text) => Object.assign(document.createElement('span'), { textContent: text })));
        zoneEls.forEach((el, i) => el.classList.toggle('now', i === z));
      }

      drawRays(zone, wet, cur);
      drawWave(prog, wet);
      if (isPlaying && !reduceMotion) draw();
    }
    window.addEventListener('resize', draw);

    draw();
    document.fonts.ready.then(draw);

    return () => {
      destroyed = true;
      onStage = null;
      cancelAnimationFrame(rafId);
      window.removeEventListener('resize', draw);
      audios.forEach((a) => {
        a.pause();
        a.removeAttribute('src');
        a.load();
      });
    };
  }

  function selectDemo(idx, pushHash = false) {
    const safeIdx = (idx + DEMOS.length) % DEMOS.length;
    activeIdx = safeIdx;
    const demo = DEMOS[safeIdx];

    if (activeCleanup) {
      activeCleanup();
      activeCleanup = null;
    }

    tabBtns.forEach((btn, i) => {
      const selected = i === safeIdx;
      btn.setAttribute('aria-selected', String(selected));
      btn.setAttribute('tabindex', selected ? '0' : '-1');
      // on a phone the demos are one line: bring the chosen one to its middle
      if (selected) tabsEl.scrollLeft = btn.offsetLeft - tabsEl.offsetLeft - (tabsEl.clientWidth - btn.offsetWidth) / 2;
    });

    if (panelEl) panelEl.setAttribute('aria-labelledby', `tab-${demo.id}`);
    if (dtitleEl) dtitleEl.textContent = demo.title;
    if (ddescEl) ddescEl.textContent = demo.desc;
    if (dposEl) {
      const name = document.createElement('span');
      name.className = 'sr-only';
      name.textContent = `: ${demo.title}`;
      dposEl.replaceChildren(`${safeIdx + 1} of ${DEMOS.length}`, name);
    }
    if (ddlEl) {
      ddlEl.innerHTML = demo.dl
        .map(([k, v]) => `<div class="ddl-row"><dt>${k}</dt><dd>${v}</dd></div>`)
        .join('');
    }

    if (demo.kind === 'slider') activeCleanup = mountSlider(demo);
    else if (demo.kind === 'video') activeCleanup = mountVideo(demo);
    else if (demo.kind === 'audio') activeCleanup = mountAudio(demo);
    document.dispatchEvent(new CustomEvent('demo', { detail: safeIdx })); // b.js answers it

    if (pushHash) {
      history.replaceState(null, '', `#demo-${demo.id}`);
    }
  }

  tabBtns.forEach((btn, i) => {
    btn.addEventListener('click', () => { if (i !== activeIdx) selectDemo(i, true); });
    btn.addEventListener('keydown', (e) => {
      if (e.key === 'Home' || e.key === 'End') {
        e.preventDefault();
        const j = e.key === 'Home' ? 0 : tabBtns.length - 1;
        tabBtns[j].focus();
        if (j !== activeIdx) selectDemo(j, true);
      } else if (e.key === 'ArrowDown' || e.key === 'ArrowRight') {
        e.preventDefault();
        const next = (i + 1) % tabBtns.length;
        tabBtns[next].focus();
        selectDemo(next, true);
      } else if (e.key === 'ArrowUp' || e.key === 'ArrowLeft') {
        e.preventDefault();
        const prev = (i - 1 + tabBtns.length) % tabBtns.length;
        tabBtns[prev].focus();
        selectDemo(prev, true);
      }
    });
  });

  document.querySelectorAll('.dnav [data-step]').forEach((btn) => {
    btn.addEventListener('click', () => {
      const step = Number(btn.getAttribute('data-step'));
      selectDemo(activeIdx + step, true);
    });
  });

  // A link to #demo-<id> opens that demo and scrolls to the reel
  const fromHash = () => {
    const m = location.hash.match(/^#demo-(.+)$/);
    const i = m ? DEMOS.findIndex((d) => d.id === m[1]) : -1;
    if (i < 0) return false;
    if (i !== activeIdx || !activeCleanup) selectDemo(i, false);
    document.getElementById('demo').scrollIntoView();
    return true;
  };
  if (!fromHash()) selectDemo(0, false);
  window.addEventListener('hashchange', fromHash);

  // A link to a section lands before the fonts have arrived, and the page grows a little when they do. Land again
  // then, unless the visitor has already moved.
  let moved = false;
  for (const type of ['wheel', 'touchstart', 'keydown', 'pointerdown']) {
    window.addEventListener(type, () => { moved = true; }, { once: true, passive: true });
  }
  window.addEventListener('load', () => document.fonts.ready.then(() => requestAnimationFrame(() => {
    const target = location.hash && document.getElementById(decodeURIComponent(location.hash.slice(1)));
    if (target && !moved) target.scrollIntoView({ behavior: 'instant' });
  })));

  /* ========================================================================
     4. Status Feature Filter (All / Done / Opt-in)
     ======================================================================== */
  const filterBtns = Array.from(document.querySelectorAll('.status-filter .fbtn'));
  const statusGroups = Array.from(document.querySelectorAll('.sgroup'));

  filterBtns.forEach((btn) => {
    btn.addEventListener('click', () => {
      const filter = btn.getAttribute('data-filter');
      filterBtns.forEach((b) => {
        b.classList.toggle('active', b === btn);
        b.setAttribute('aria-pressed', String(b === btn));
      });

      statusGroups.forEach((group) => {
        let visibleCount = 0;
        group.querySelectorAll('.srow').forEach((row) => {
          const match = filter === 'all' || row.getAttribute('data-status') === filter;
          row.classList.toggle('hidden', !match);
          if (match) visibleCount++;
        });
        group.style.display = visibleCount > 0 ? '' : 'none';
      });
    });
  });

  /* ========================================================================
     5. Copy Code Snippet (#cp)
     ======================================================================== */
  const copyBtn = document.getElementById('cp');
  const codeEl = document.getElementById('code');

  if (copyBtn && codeEl) {
    let copyTimer = 0;
    copyBtn.addEventListener('click', async () => {
      let copied = true;
      try {
        await navigator.clipboard.writeText(codeEl.textContent);
      } catch (_) {
        // the older way; if that is refused too, the code is left selected for the visitor to copy
        getSelection().selectAllChildren(codeEl);
        copied = document.execCommand('copy');
        if (copied) getSelection().removeAllRanges();
      }
      copyBtn.textContent = copied ? 'Copied' : 'Press Ctrl+C';
      copyBtn.classList.toggle('copied', copied);
      clearTimeout(copyTimer);
      copyTimer = setTimeout(() => {
        copyBtn.textContent = 'Copy';
        copyBtn.classList.remove('copied');
      }, 2000);
    });
  }

  /* ========================================================================
     6. Sticky Nav Scrollspy
     ======================================================================== */
  const spyLinks = Array.from(document.querySelectorAll('.nav-links a[href^="#"]'));
  const spySections = spyLinks
    .map((a) => document.querySelector(a.getAttribute('href')))
    .filter(Boolean);

  if ('IntersectionObserver' in window && spySections.length) {
    const clearSpy = () => spyLinks.forEach((a) => a.removeAttribute('aria-current'));
    const spyObs = new IntersectionObserver(
      (entries) => {
        if (window.scrollY < 180) {
          clearSpy();
          return;
        }
        entries.forEach((entry) => {
          if (!entry.isIntersecting) return;
          const id = entry.target.id;
          spyLinks.forEach((a) => {
            const active = a.getAttribute('href') === `#${id}`;
            if (active) a.setAttribute('aria-current', 'true');
            else a.removeAttribute('aria-current');
          });
        });
      },
      { rootMargin: '-28% 0px -60% 0px', threshold: 0.01 }
    );
    spySections.forEach((s) => spyObs.observe(s));
    window.addEventListener(
      'scroll',
      () => {
        if (window.scrollY < 180) clearSpy();
      },
      { passive: true }
    );
  }
})();
