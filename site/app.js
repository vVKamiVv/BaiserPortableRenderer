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
    menuBtn.addEventListener('click', () => {
      const open = navLinks.classList.toggle('open');
      menuBtn.setAttribute('aria-expanded', String(open));
    });
    navLinks.querySelectorAll('a').forEach((a) => {
      a.addEventListener('click', () => {
        navLinks.classList.remove('open');
        menuBtn.setAttribute('aria-expanded', 'false');
      });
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

  document.querySelectorAll('video[data-media]').forEach((vid) => {
    const poster = vid.getAttribute('data-poster');
    const src = vid.getAttribute('data-media');
    if (poster) vid.poster = mediaUrl(poster);
    if (src) {
      vid.src = mediaUrl(src);
      vid.load();
      if (!reduceMotion) vid.play().catch(() => {});
      if (offscreenObs) offscreenObs.observe(vid);
    }
  });

  function bindVideoControls(ctrlEl, getVideo, getFsTarget) {
    if (!ctrlEl) return;
    const playBtn = ctrlEl.querySelector('[data-act="play"]');
    const fsBtn = ctrlEl.querySelector('[data-act="fs"]');

    const syncPlayLabel = () => {
      const v = getVideo();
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
      tracks: [{ label: 'Field → Hall', src: 'reverb.mp3' }],
      zones: [
        { start: 0, end: 12, name: 'Open field · 12 m · 97% open · 0.12 s', radius: 0.92, open: 0.97 },
        { start: 12, end: 26, name: 'Closed hall · 14 m · closed · 2.0 s', radius: 0.52, open: 0 },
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
        { label: 'Reverb off', src: 'gow-reverb-off.mp3' },
        { label: 'Reverb on', src: 'gow-reverb-on.mp3' },
      ],
      zones: [
        { start: 0, end: 10.25, name: 'Fields · 41 m · 77% open · 0.95 s', radius: 0.95, open: 0.77 },
        { start: 10.25, end: 20.75, name: 'Throne room · 17 m · 12% open · 1.6 s', radius: 0.64, open: 0.12 },
        { start: 20.75, end: 32, name: 'Foyer hallway · 10 m · 2% open · 1.3 s', radius: 0.42, open: 0.02 },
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
    () => stageEl
  );

  function fmtTime(sec) {
    if (!Number.isFinite(sec) || sec < 0) return '0:00';
    const m = Math.floor(sec / 60);
    const s = Math.floor(sec % 60);
    return `${m}:${String(s).padStart(2, '0')}`;
  }

  function mountSlider(demo) {
    stageEl.style.aspectRatio = '';
    stageEl.style.setProperty('--p', '50%');
    stageEl.innerHTML = `
      <canvas class="cmpc" role="img" width="1920" height="1088" aria-label="${demo.alt}"></canvas>
      <div class="stage-loading" role="status">Loading the comparison…</div>
      <span class="cl l" aria-hidden="true">${demo.left}</span>
      <span class="cl r" aria-hidden="true">${demo.right}</span>
      <div class="cline" aria-hidden="true">
        <div class="chandle"><span class="chandle-inner">◂▸</span></div>
      </div>
      <input class="cr" type="range" min="0" max="1000" step="10" value="500"
             aria-label="Comparison split between ${demo.left} and ${demo.right}"
             aria-valuetext="50% ${demo.left}, 50% ${demo.right}">
    `;

    dctlEl.style.display = 'flex';

    const canvas = stageEl.querySelector('.cmpc');
    const ctx = canvas.getContext('2d');
    const range = stageEl.querySelector('.cr');
    const loading = stageEl.querySelector('.stage-loading');

    const vid = document.createElement('video');
    vid.muted = true;
    vid.loop = true;
    vid.playsInline = true;
    vid.autoplay = !reduceMotion;
    vid.crossOrigin = 'anonymous';
    vid.preload = 'auto';
    vid.src = mediaUrl(demo.src);
    activeVideo = vid;

    let pct = 0.5;
    let dirty = true;
    let rafId = 0;
    let destroyed = false;
    let layout = 'sbs'; // auto-detected on loadedmetadata

    const updateSplit = (val) => {
      pct = Math.max(0, Math.min(1, val / 1000));
      dirty = true;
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
    });

    vid.addEventListener('error', () => {
      if (loading) loading.textContent = 'The comparison didn’t load.';
    });
    vid.addEventListener('seeked', () => { dirty = true; });

    vid.addEventListener('loadeddata', () => {
      dirty = true;
      if (loading) loading.classList.add('hidden');
      if (!reduceMotion) vid.play().catch(() => {});
      if (syncDemoCtl) syncDemoCtl();
    });

    vid.addEventListener('play', () => syncDemoCtl && syncDemoCtl());
    vid.addEventListener('pause', () => syncDemoCtl && syncDemoCtl());

    function drawFrame() {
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
      rafId = requestAnimationFrame(drawFrame);
    }

    vid.load();
    if (!reduceMotion) vid.play().catch(() => {});
    rafId = requestAnimationFrame(drawFrame);

    return () => {
      destroyed = true;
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
    stageEl.innerHTML = `
      <video class="vid" muted loop playsinline preload="metadata" poster="${mediaUrl(demo.poster)}" aria-label="${demo.alt}"></video>
      <span class="stage-badge">3840 × 2176 (8x) · 4x MSAA</span>
    `;
    dctlEl.style.display = 'flex';
    const vid = stageEl.querySelector('video');
    vid.src = mediaUrl(demo.src);
    activeVideo = vid;
    vid.addEventListener('play', () => syncDemoCtl && syncDemoCtl());
    vid.addEventListener('pause', () => syncDemoCtl && syncDemoCtl());
    vid.load();
    if (!reduceMotion) vid.play().catch(() => {});
    if (syncDemoCtl) syncDemoCtl();

    return () => {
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
    stageEl.innerHTML = `
      <div class="aud">
        <div class="wave" role="slider" tabindex="0" aria-label="Audio playback position" aria-valuemin="0" aria-valuemax="100" aria-valuenow="0">
          <canvas width="1255" height="520"></canvas>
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
      </div>
    `;

    const waveEl = stageEl.querySelector('.wave');
    const canvas = waveEl.querySelector('canvas');
    const ctx = canvas.getContext('2d');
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

    // Deterministic synthetic waveform envelope so visualization looks razor-sharp even before decode
    const barCount = 96;
    const bars = Array.from({ length: barCount }, (_, i) => {
      const x = i / barCount;
      const seed = Math.sin(i * 12.9898 + (hasAB ? 4.2 : 1.7)) * 43758.5453;
      const n = seed - Math.floor(seed);
      if (!hasAB) {
        // Periodic pings with longer tail in the hall (second half)
        const inHall = x > 0.46;
        const pulse = Math.pow(Math.abs(Math.sin(i * 1.15)), inHall ? 1.4 : 4.2);
        return Math.min(1, 0.14 + pulse * (inHall ? 0.78 : 0.62) + n * 0.12);
      }
      return Math.min(1, 0.22 + n * 0.62 + 0.16 * Math.sin(x * Math.PI * 6));
    });

    const getCur = () => audios[activeTrack];

    const syncButtons = () => {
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
      }
    });

    function drawAudioViz(now) {
      if (destroyed) return;
      const a = getCur();
      const dur = Number.isFinite(a.duration) && a.duration > 0 ? a.duration : demo.zones[demo.zones.length - 1].end;
      const cur = a.currentTime || 0;
      const prog = dur > 0 ? Math.min(1, cur / dur) : 0;

      timeEl.textContent = `${fmtTime(cur)} / ${fmtTime(dur)}`;
      waveEl.setAttribute('aria-valuenow', String(Math.round(prog * 100)));
      waveEl.setAttribute('aria-valuetext', `${fmtTime(cur)} of ${fmtTime(dur)}`);

      const zone =
        demo.zones.find((z) => cur >= z.start && cur < z.end) || demo.zones[demo.zones.length - 1];

      const W = canvas.width;
      const H = canvas.height;

      ctx.clearRect(0, 0, W, H);

      // Left Panel: 128-Ray Night Spider's Web Room Geometry Radar
      const cx = 240;
      const cy = H * 0.5;
      const maxR = 175;
      const tAnim = reduceMotion ? 0 : now * 0.0012;
      const reverbOn = !hasAB || activeTrack === 1;

      // Concentric web rings
      ctx.save();
      for (let ring = 1; ring <= 4; ring++) {
        ctx.beginPath();
        const r = (maxR * ring) / 4;
        ctx.arc(cx, cy, r, 0, Math.PI * 2);
        ctx.strokeStyle = 'rgba(182,138,255,0.16)';
        ctx.lineWidth = 1;
        ctx.stroke();
      }

      // 64 visual rays representing the 128 camera rays hitting walls vs sky
      const rayN = 64;
      const wallPts = [];
      for (let i = 0; i < rayN; i++) {
        const ang = (i / rayN) * Math.PI * 2 + (isPlaying ? tAnim * 0.14 : 0);
        const wobble = Math.sin(i * 3.1 + tAnim * (isPlaying ? 1.8 : 0.4)) * 0.14;
        const isSkyRay = ((i * 19) % 100) / 100 < zone.open;
        const dist = isSkyRay ? maxR * 0.98 : maxR * Math.max(0.28, zone.radius + wobble);
        const px = cx + Math.cos(ang) * dist;
        const py = cy + Math.sin(ang) * dist;
        wallPts.push({ x: px, y: py, sky: isSkyRay });

        ctx.beginPath();
        ctx.moveTo(cx, cy);
        ctx.lineTo(px, py);
        if (isSkyRay) {
          ctx.strokeStyle = 'rgba(182,138,255,0.14)';
        } else {
          ctx.strokeStyle = reverbOn
            ? 'rgba(140,77,255,0.58)'
            : 'rgba(144,130,170,0.22)';
        }
        ctx.lineWidth = isSkyRay ? 1 : 1.3;
        ctx.stroke();
      }

      // Connect hit points into Night Spider's Web polygon
      ctx.beginPath();
      wallPts.forEach((pt, idx) => {
        if (idx === 0) ctx.moveTo(pt.x, pt.y);
        else ctx.lineTo(pt.x, pt.y);
      });
      ctx.closePath();
      ctx.strokeStyle = reverbOn
        ? 'rgba(245,200,76,0.85)'
        : 'rgba(144,130,170,0.4)';
      ctx.lineWidth = 1.6;
      ctx.stroke();

      // The camera, where the rays start
      ctx.fillStyle = '#f5c84c';
      ctx.beginPath();
      ctx.arc(cx, cy, 6, 0, Math.PI * 2);
      ctx.fill();
      ctx.restore();

      // Right Panel: Waveform Timeline + Room Zone Markers
      const wx = 465;
      const ww = W - wx - 36;
      const wy = H * 0.54;
      const maxBarH = 148;

      // Zone header label
      ctx.font = '600 18px "JetBrains Mono", monospace';
      ctx.fillStyle = '#ffe58f';
      ctx.fillText(zone.name, wx, 58);

      ctx.font = '500 14px "Archivo", sans-serif';
      ctx.fillStyle = '#9c8db8';
      ctx.fillText(
        hasAB
          ? `128 camera rays · ${reverbOn ? 'Reverb active' : 'Dry game audio (Reverb off)'}`
          : '128 camera rays measuring room distance & sky openness',
        wx,
        86
      );

      // Zone divider lines on timeline
      demo.zones.forEach((z, idx) => {
        if (idx === 0) return;
        const zx = wx + (z.start / dur) * ww;
        ctx.beginPath();
        ctx.moveTo(zx, 125);
        ctx.lineTo(zx, H - 55);
        ctx.strokeStyle = 'rgba(245,200,76,0.35)';
        ctx.setLineDash([5, 5]);
        ctx.stroke();
        ctx.setLineDash([]);
      });

      // Waveform bars
      const step = ww / barCount;
      for (let i = 0; i < barCount; i++) {
        const bx = wx + i * step;
        const barProg = i / barCount;
        const livePulse = isPlaying && !reduceMotion ? 0.88 + 0.24 * Math.sin(tAnim * 7 + i * 0.55) : 1;
        const bh = bars[i] * maxBarH * livePulse;
        const played = barProg <= prog;

        if (played) {
          ctx.fillStyle = reverbOn
            ? '#b68aff'
            : '#7c6f96';
        } else {
          ctx.fillStyle = 'rgba(182,138,255,0.22)';
        }
        ctx.fillRect(bx, wy - bh, Math.max(3, step - 3), bh * 2);
      }

      // Playhead beam
      const px = wx + prog * ww;
      ctx.beginPath();
      ctx.moveTo(px, 120);
      ctx.lineTo(px, H - 52);
      ctx.strokeStyle = '#f5c84c';
      ctx.lineWidth = 2.5;
      ctx.stroke();

      // Zone labels at bottom
      ctx.font = '600 13px "JetBrains Mono", monospace';
      ctx.fillStyle = '#cbc0df';
      demo.zones.forEach((z) => {
        const zx = wx + (z.start / dur) * ww + 6;
        ctx.fillText(z.name.split(' · ')[0], zx, H - 24);
      });

      rafId = requestAnimationFrame(drawAudioViz);
    }

    rafId = requestAnimationFrame(drawAudioViz);

    return () => {
      destroyed = true;
      cancelAnimationFrame(rafId);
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
    });

    if (panelEl) panelEl.setAttribute('aria-labelledby', `tab-${demo.id}`);
    if (dtitleEl) dtitleEl.textContent = demo.title;
    if (ddescEl) ddescEl.textContent = demo.desc;
    if (dposEl) dposEl.textContent = `${safeIdx + 1} of ${DEMOS.length}`;
    if (ddlEl) {
      ddlEl.innerHTML = demo.dl
        .map(([k, v]) => `<div class="ddl-row"><dt>${k}</dt><dd>${v}</dd></div>`)
        .join('');
    }

    if (demo.kind === 'slider') activeCleanup = mountSlider(demo);
    else if (demo.kind === 'video') activeCleanup = mountVideo(demo);
    else if (demo.kind === 'audio') activeCleanup = mountAudio(demo);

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
      const text = codeEl.textContent || '';
      try {
        await navigator.clipboard.writeText(text);
      } catch (_) {
        const ta = document.createElement('textarea');
        ta.value = text;
        ta.style.position = 'fixed';
        ta.style.opacity = '0';
        document.body.appendChild(ta);
        ta.select();
        document.execCommand('copy');
        ta.remove();
      }
      copyBtn.textContent = 'Copied';
      copyBtn.classList.add('copied');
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
