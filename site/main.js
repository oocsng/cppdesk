// The page is complete without this file. The "live" class (set in index.html) turns on what it drives.
// Primary download follows the visitor's OS. macOS has no download, so it points at the honest note.
(() => {
  const btn = document.querySelector("[data-primary]");
  const label = document.querySelector("[data-primary-label]");
  const ua = navigator.userAgent;
  if (!btn || !label) return;
  if (/Android|iPhone|iPad/.test(ua)) return;
  if (/Linux|X11/.test(ua)) {
    btn.href = "https://github.com/oocsng/cppdesk/releases/latest/download/CppDesk-x86_64.AppImage";
    label.textContent = "Download for Linux";
  } else if (/Mac/.test(ua)) {
    btn.href = "#macos";
    label.textContent = "macOS: see status";
  }
})();

// The film opens out of its link and goes back into it. Nothing of it is loaded before the click; without this file the link opens the video itself.
document.querySelector("[data-film]")?.addEventListener("click", (e) => {
  const link = e.currentTarget;
  if (e.ctrlKey || e.metaKey || e.shiftKey || !window.HTMLDialogElement) return;
  e.preventDefault();
  const box = document.createElement("dialog"), at = link.getBoundingClientRect();
  box.className = "cinema"; box.setAttribute("aria-label", "The CppDesk film");
  box.innerHTML = '<video controls autoplay playsinline></video><button type="button" aria-label="Close">×</button>';
  const film = box.firstChild; film.src = link.href;
  document.body.append(box); box.showModal(); film.focus();
  const grow = box.animate([{ transform: `translate(${at.x + at.width / 2 - innerWidth / 2}px, ${at.y + at.height / 2 - innerHeight / 2}px) scale(.08)`, opacity: 0, borderRadius: "28px" }, { opacity: 1, offset: .3 }, { transform: "none", borderRadius: 0 }],
    { duration: matchMedia("(prefers-reduced-motion: reduce)").matches ? 0 : 560, easing: "cubic-bezier(.32, .72, 0, 1)" });
  const shut = (e) => { e.preventDefault(); film.pause(); grow.onfinish = () => box.close(); if (grow.playbackRate > 0) grow.reverse(); };
  box.addEventListener("cancel", shut);
  box.addEventListener("close", () => { film.removeAttribute("src"); film.load(); box.remove(); link.focus({ preventScroll: true }); });
  box.lastChild.addEventListener("click", shut);
  box.addEventListener("wheel", (e) => e.preventDefault(), { passive: false });
});

(() => {
  const root = document.documentElement, $ = (s, e = document) => e.querySelector(s), $$ = (s, e = document) => [...e.querySelectorAll(s)];
  const seg = (p, a, b) => { const t = Math.min(1, Math.max(0, (p - a) / (b - a))); return t * t * (3 - 2 * t); };
  const mix = (a, b, t) => a + (b - a) * t;
  const put = (el, x, y, scale, opacity) => {
    el.style.transform = `translate3d(${x.toFixed(2)}px, ${y.toFixed(2)}px, 0) scale(${scale.toFixed(4)})`;
    if (opacity !== undefined) el.style.opacity = opacity.toFixed(3);
  };
  let W, H;   // the stage

  // Two habits keep the first draw of a thing from stalling a frame: nothing waits at opacity 0 (but at .002),
  // and no picture comes to rest at exactly its own size.
  // Every scene measures once per resize and draws itself for a progress from 0 to 1.
  const scenes = {
    hero(el) {
      const copy = $(".copy", el), win = $(".window", el); let from, small;
      copy.addEventListener("focusin", (e) => { if (scrollY > H * .1 && e.target.matches(":focus-visible")) scrollTo({ top: 0, behavior: "instant" }); });
      return {
        measure() { from = copy.offsetTop + copy.offsetHeight + Math.min(56, H * .05) - win.offsetTop; small = Math.min(1, W * .8 / win.offsetWidth); },
        draw(p) {
          put(copy, 0, -H * .22 * seg(p, 0, .5), 1, .999 - .999 * seg(p, .03, .27));   // never quite 1, so the fade needs no new layer
          copy.style.pointerEvents = p > .2 ? "none" : "";
          const t = seg(p, 0, .85); put(win, 0, mix(from, 0, t), mix(small, 1, t));
        },
      };
    },
    absent(el) {
      const lines = $$("span", el);
      return { measure() {}, draw(p) { lines.forEach((line, i) => { const t = seg(p, .06 + i * .27, .26 + i * .27); put(line, 0, 0, 1, mix(.16, 1, t)); }); } };
    },
    connect(el) {
      const stage = $(".stage", el), head = $(".head", el), steps = $$(".step", el), cord = $(".cord", el), line = $("i", cord), end = $("b", cord), digits = $$(".dg", el), secret = $(".secret span", el);
      const [office, studio, session] = $$(".machine", el); let fw, fh, gap, alone, a, b, full, tall;
      const place = (m, at, opacity) => put(m, at.x - fw * at.s / 2, at.y - fh * at.s / 2, at.s, opacity);
      const between = (p, q, t) => ({ x: mix(p.x, q.x, t), y: mix(p.y, q.y, t), s: mix(p.s, q.s, t) });
      return {
        measure() {
          const cap = head.offsetTop + head.offsetHeight + 16; stage.style.setProperty("--cap", cap + "px");
          const top = cap + Math.max(...steps.map((s) => s.offsetHeight)) + 24, room = H - top - 28, edge = W * .045;
          fw = office.offsetWidth; fh = office.offsetHeight; tall = W < H;
          gap = tall ? 36 : Math.max(64, W * .07);
          alone = { x: W / 2, y: top + room / 2, s: Math.min(1, room / fh, tall ? 1 : W * .62 / fw) };
          if (tall) {
            alone.y = Math.min(alone.y, top + fh / 2);
            const s = Math.min(1, (room - gap) / 2 / fh), d = (fh * s + gap) / 2, mid = top + room / 2;
            a = { x: W / 2, y: mid - d, s }; b = { x: W / 2, y: mid + d, s };
          } else {
            const s = Math.min((W - 2 * edge - gap) / 2 / fw, room / fh), d = (fw * s + gap) / 2;
            a = { x: W / 2 - d, y: alone.y, s }; b = { x: W / 2 + d, y: alone.y, s };
          }
          full = tall ? { x: W * .04 + fw * .85, y: (H + 60) / 2, s: 1.7 } : { x: W / 2, y: (H + 56) / 2, s: .9995 };
          cord.style.setProperty("--cord", gap + 12 + "px");
          cord.style.setProperty("--turn", tall ? "90deg" : "0deg");
          cord.style.left = (tall ? W / 2 - 6 : W / 2 - gap / 2 - 6) + "px"; cord.style.top = (tall ? top + room / 2 - gap / 2 - 6 : alone.y - 6) + "px";
        },
        draw(p) {
          const aside = seg(p, .1, .27), grow = seg(p, .7, .92), away = seg(p, .7, .82);
          const o = between(alone, a, aside); o.x -= (a.x + fw * a.s / 2 + 60) * away; place(office, o);
          const from = { ...b }; if (tall) from.y += H * .2; else from.x += W * .2;
          const s = between(between(from, b, seg(p, .14, .3)), full, grow), open = seg(p, .62, .69);
          place(session, s, open ? 1 : p > .3 ? .002 : 0); place(studio, s, seg(p, .14, .26) * (1 - open));   // the session is drawn beforehand, unseen, and Studio PC fades away over it
          digits.forEach((d, i) => { d.style.opacity = p > .31 + i * .016 ? 1 : 0; });
          secret.style.opacity = seg(p, .47, .51);
          const reach = seg(p, .53, .61); line.style.transform = `scaleX(${reach.toFixed(4)})`; end.style.transform = `translateX(${(gap * reach).toFixed(2)}px)`;
          cord.style.opacity = (p > .53 ? 1 - seg(p, .7, .74) : p > .3 ? .002 : 0).toFixed(3);
          const show = [1 - seg(p, .13, .17), seg(p, .18, .23) * (1 - seg(p, .59, .62)), seg(p, .63, .67) * (1 - seg(p, .71, .76))];
          steps.forEach((el, i) => put(el, 0, 0, 1, show[i]));
          head.style.opacity = (1 - seg(p, .71, .76)).toFixed(3);
        },
      };
    },
    deskpal(el) {
      const win = $(".window", el), img = $("img", win); let close, whole, answer;
      // Puts a point of the picture at a point of the window, but never lets the picture's edge in.
      const view = (s, fx, fy, x, y) => {
        const w = win.offsetWidth, h = win.offsetHeight, iw = img.offsetWidth * s, ih = img.offsetHeight * s;
        return { s, x: Math.min(0, Math.max(w - iw, x * w - fx * iw)), y: Math.min(0, Math.max(h - ih, y * h - fy * ih)) };
      };
      return {
        measure() {
          const tall = W < H;
          close = view(tall ? 1.7 : 2.4, .19, .4, .45, .4); whole = view(1.0005, .5, .5, .5, .5);
          answer = tall && view(Math.min(1.4, win.offsetWidth / (.3 * img.offsetWidth)), 1, .05, 1, 0);   // the panel is the right 30 % of the picture
        },
        draw(p) {
          const t = seg(p, .05, answer ? .42 : .8), u = answer ? seg(p, .56, .88) : 0, to = answer || whole;
          const at = (k) => mix(mix(close[k], whole[k], t), to[k], u);
          put(img, at("x"), at("y"), at("s"));
        },
      };
    },
  };
  const all = $$("[data-scene]").map((el) => ({ el, now: 0, seen: false, ...scenes[el.dataset.scene](el) }));
  const bar = $(".bar"), night = $("#security"); let dusk, dawn;

  // One loop, asleep while nothing moves. Scrolling is the browser's own; the scenes follow it a little softened.
  let frame = 0, last = 0;
  const step = (time) => {
    const dt = last ? Math.min(100, time - last) : 16.7, soft = 1 - .88 ** (dt / 16.7), y = scrollY; let moving = false; last = time;
    for (const s of all) {
      const seen = y + H > s.top && y < s.top + s.height, goal = Math.min(1, Math.max(0, (y - s.top) / (s.height - H)));
      const next = !seen || !s.seen || Math.abs(goal - s.now) < .0004 ? goal : s.now + (goal - s.now) * soft;
      if (next !== goal) moving = true;
      if (next !== s.drawn) s.draw(s.drawn = next);
      s.now = next; s.seen = seen;
    }
    bar.classList.toggle("float", y > all[0].height - H * 1.1);
    bar.classList.toggle("dark", y + 36 > dusk && y + 36 < dawn);   // 36px: the middle of the floating bar
    frame = moving ? requestAnimationFrame(step) : 0; if (!frame) last = 0;
  };
  const wake = () => { if (!frame && root.classList.contains("live")) frame = requestAnimationFrame(step); };
  const measure = () => {
    if (!root.classList.contains("live")) return;
    const stage = $(".stage"); W = root.clientWidth; H = stage.offsetHeight;
    for (const s of all) { s.top = s.el.getBoundingClientRect().top + scrollY; s.height = s.el.offsetHeight; s.measure(); s.seen = false; s.drawn = undefined; }
    dusk = night.getBoundingClientRect().top + scrollY; dawn = dusk + night.offsetHeight;
    cancelAnimationFrame(frame); frame = 0; last = 0; step(performance.now()); root.classList.add("drawn");
  };

  // Pictures are fetched and decoded before their scene starts.
  const early = new IntersectionObserver((list) => list.forEach((e) => {
    if (!e.isIntersecting) return;
    early.unobserve(e.target);
    for (const i of $$("img", e.target)) { i.loading = "eager"; i.decode().catch(() => {}); }
  }), { rootMargin: "200% 0px" });
  // Things enter once, one after the other when several come together.
  const enter = new IntersectionObserver((list) => {
    let n = 0;
    for (const e of list) {
      if (!e.isIntersecting && e.boundingClientRect.top > 0) continue;
      enter.unobserve(e.target); e.target.style.setProperty("--late", 80 * n++ + "ms"); e.target.classList.add("in");
    }
  }, { rootMargin: "0px 0px -8% 0px" });

  // A new kind of drawing makes the graphics card compile a shader, and the frame waits for it (30 to 130 ms on Windows).
  // So the kinds this page uses are drawn once, tiny and unseen, right after loading. A WebP can arrive there as
  // YUV or as RGB, a PNG is always RGB, and each needs its own shader.
  const warm = async () => {
    const box = document.createElement("div"); box.className = "warm"; box.ariaHidden = "true";
    box.innerHTML = '<p><img src="img/terminal.webp" alt=""><img src="img/files.webp" alt=""><img src="assets/icon.png" alt="">o</p><b></b><i></i>';
    await Promise.all([...box.querySelectorAll("img")].map((i) => i.decode())).catch(() => {});
    const fade = document.createElement("div"); fade.className = "warm fade"; fade.ariaHidden = "true"; fade.textContent = "o";
    document.body.append(box, fade); setTimeout(() => { box.remove(); fade.remove(); }, 1000);
  };

  const motion = matchMedia("(prefers-reduced-motion: no-preference) and (min-height: 33.75em)");
  let printed = -1;   // where the page stood when printing began
  const setup = () => {
    const live = motion.matches && printed < 0, slides = $(".slides");
    root.classList.toggle("live", live);
    slides.toggleAttribute("tabindex", live); if (live) slides.tabIndex = 0;
    slides.setAttribute("aria-label", live ? "Four features, scroll sideways" : "Four features");
    if (live) return measure();
    cancelAnimationFrame(frame); frame = 0;
    for (const el of $$("[data-scene] *")) el.removeAttribute("style");
  };
  motion.addEventListener("change", setup);
  addEventListener("beforeprint", () => { printed = scrollY; setup(); });
  addEventListener("afterprint", () => { const y = printed; printed = -1; setup(); scrollTo({ top: y, behavior: "instant" }); });
  addEventListener("scroll", wake, { passive: true });
  addEventListener("pageshow", measure);
  new ResizeObserver(measure).observe(document.body);
  setup();
  if (motion.matches) warm();
  $$("[data-scene], .gallery").forEach((e) => early.observe(e));
  $$("[data-in]").forEach((e) => enter.observe(e));

  // Highlights. The bar in the current dot is the clock; a touch stops it for good.
  const gallery = $(".gallery"), slides = $(".slides"), dots = $$(".dots button"), play = $(".play");
  let at = 0;
  const go = (i) => { const s = slides.children[(i + dots.length) % dots.length]; slides.scrollTo({ left: s.offsetLeft - (slides.clientWidth - s.offsetWidth) / 2, behavior: motion.matches ? "smooth" : "auto" }); };
  const run = (on) => { gallery.classList.toggle("auto", on); play.setAttribute("aria-label", on ? "Pause" : "Play"); };
  const mark = () => {
    const mid = slides.scrollLeft + slides.clientWidth / 2;
    at = dots.reduce((best, _, i) => { const d = (k) => Math.abs(slides.children[k].offsetLeft + slides.children[k].offsetWidth / 2 - mid); return d(i) < d(best) ? i : best; }, 0);
    dots.forEach((d, i) => i === at ? d.setAttribute("aria-current", "true") : d.removeAttribute("aria-current"));
  };
  slides.addEventListener("scroll", mark, { passive: true });
  dots.forEach((d, i) => d.addEventListener("click", () => { run(false); go(i); }));
  $(".prev").addEventListener("click", () => { run(false); go(at - 1); });
  $(".next").addEventListener("click", () => { run(false); go(at + 1); });
  play.addEventListener("click", () => run(!gallery.classList.contains("auto")));
  slides.addEventListener("pointerdown", () => run(false));
  slides.addEventListener("keydown", (e) => { if (e.key !== "Tab") run(false); });
  slides.addEventListener("wheel", (e) => { if (Math.abs(e.deltaX) > Math.abs(e.deltaY)) run(false); }, { passive: true });
  gallery.addEventListener("animationend", () => go(at + 1));
  new IntersectionObserver(([e]) => gallery.classList.toggle("seen", e.isIntersecting), { threshold: .6 }).observe(slides);
  mark(); run(motion.matches);
})();
