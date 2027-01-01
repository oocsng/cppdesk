// The page is complete without this file. "js" lets the style sheet hide what will play.
document.documentElement.classList.add("js");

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

// The connection plays once, when the viewer's ID comes well into view.
(() => {
  const typed = document.querySelector(".typed");
  new IntersectionObserver(([entry], observer) => {
    if (!entry.isIntersecting) return;
    observer.disconnect();
    document.querySelector(".connect").classList.add("play");
  }, { rootMargin: "0px 0px -30% 0px" }).observe(typed);
})();
