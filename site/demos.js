// SPDX-License-Identifier: GPL-3.0-or-later
// Small demos of the systems beside iOS, on the device that takes the phone's place (systems.js
// says which). They are far simpler than the phone's (phone.js), whose icons, wallpapers and words
// they borrow: a home, a few apps with one screen each, a way back. All of it is the project's own
// drawing. A demo is built when its system is first chosen, and its clock runs while it is seen.
(function () {
  var A = window.idroidArt, stage = document.querySelector(".stage");
  var glass = stage && stage.querySelector(".glass"), crown = stage && stage.querySelector(".crown");
  if (!A || !glass || !crown) return;
  var zh = document.documentElement.getAttribute("data-lang") === "zh", T = A.strings[zh ? "zh" : "en"], loc = zh ? "zh-CN" : "en-US";
  var still = matchMedia("(prefers-reduced-motion: reduce)").matches;
  var L = zh ? {
    timer: "计时器", files: "访达", term: "终端", min: "分钟", cancel: "取消", pause: "暂停", go: "继续", ready: "时间到", demo: "演示",
    menu: ["文件", "编辑", "显示", "窗口"], side: ["最近使用", "应用程序", "桌面", "文稿", "下载"], dirs: ["桌面", "文稿", "下载", "图片", "音乐", "影片"],
    tv: ["今晚看什么", "手机屏幕就是遥控器"], home: "返回", close: "关闭"
  } : {
    timer: "Timers", files: "Finder", term: "Terminal", min: "min", cancel: "Cancel", pause: "Pause", go: "Resume", ready: "Time's up", demo: "demo",
    menu: ["File", "Edit", "View", "Window"], side: ["Recents", "Applications", "Desktop", "Documents", "Downloads"], dirs: ["Desktop", "Documents", "Downloads", "Pictures", "Music", "Movies"],
    tv: ["What to watch tonight", "Your phone's screen is the remote"], home: "Back", close: "Close"
  };
  var VERSION = { ipados: ["iPadOS 27.2.1", "iPad mini"], macos: ["macOS 27.2.1", "MacBook Air (M1)"] };

  function two(n) { return (n < 10 ? "0" : "") + n; }
  function hm(d) { return zh ? two(d.getHours()) + ":" + two(d.getMinutes()) : (d.getHours() + 11) % 12 + 1 + ":" + two(d.getMinutes()); }
  function day(o) { return new Date().toLocaleDateString(loc, o); }
  function svg(inner, fit) { return '<svg viewBox="0 0 60 60" aria-hidden="true"' + (fit ? ' preserveAspectRatio="xMidYMid slice"' : "") + ">" + inner + "</svg>"; }

  // ---------- icons: the phone's, and four it has no need of ----------
  var MORE = {
    calendar: function () {
      return '<rect width="60" height="60" fill="#fff"/><text x="30" y="17" font-size="10" font-weight="600" text-anchor="middle" fill="#FF3B30">' + day({ weekday: "short" }) +
        '</text><text x="30" y="48" font-size="31" font-weight="300" text-anchor="middle" fill="#111">' + new Date().getDate() + "</text>";
    },
    timer: function () {
      return '<rect width="60" height="60" fill="#0B0B0C"/><circle cx="30" cy="32" r="17" fill="none" stroke="#5a3a08" stroke-width="5"/><path d="M30 15a17 17 0 1 1-17 17" fill="none" stroke="#FF9F0A" stroke-width="5" stroke-linecap="round"/><path d="M30 32V22" stroke="#fff" stroke-width="3" stroke-linecap="round"/>';
    },
    files: function () {
      return '<rect width="60" height="60" fill="url(#pi-wht)"/><path d="M10 20a4 4 0 0 1 4-4h10l5 5h17a4 4 0 0 1 4 4v18a4 4 0 0 1-4 4H14a4 4 0 0 1-4-4z" fill="#1C8CF5"/><path d="M10 27h40v16a4 4 0 0 1-4 4H14a4 4 0 0 1-4-4z" fill="#5FC0FF"/>';
    },
    term: function () {
      return '<rect width="60" height="60" fill="#d8d8dc"/><rect x="4" y="4" width="52" height="52" rx="10" fill="#1b1b1d"/><path d="M14 20l9 8-9 8M27 38h12" fill="none" stroke="#fff" stroke-width="4" stroke-linecap="round" stroke-linejoin="round"/>';
    }
  };
  function draw(id) { return (MORE[id] || A.art[id])(); }
  function title(id) { return L[id] || T.apps[id]; }
  function icon(id, fit) {
    return '<button class="icn" type="button" data-app="' + id + '" aria-label="' + title(id) + '"><span class="sq">' + svg(draw(id), fit) + "</span><span>" + title(id) + "</span></button>";
  }
  function icons(ids) { return ids.map(function (id) { return icon(id); }).join(""); }

  // ---------- one screen for each app ----------
  var PAGES = {
    weather: function (sys) {
      var hours = [["now", "21°", "part"], [1, "22°", "sun"], [2, "23°", "sun"], [3, "22°", "part"], [4, "20°", "cloud"]], h = new Date().getHours();
      return "<span>" + T.wx.place + "</span><b>21°</b><span>" + T.wx.cond + "</span><small>" + T.wx.hl + "</small>" + (sys === "watchos" ? "" :
        '<ul class="frost">' + hours.map(function (x) { return "<li>" + (x[0] === "now" ? T.wx.now : two((h + x[0]) % 24)) + A.glyph(x[2]) + x[1] + "</li>"; }).join("") + "</ul>");
    },
    photos: function (sys) {
      var n = { watchos: 6, homeview: 9, tvos: 18, macos: 15 }[sys] || 28, s = "";
      for (var i = 0; i < n; i++) s += '<i style="background:' + A.tiles[(i * 3 + (i >> 2)) % A.tiles.length] + '"></i>';
      return s;
    },
    music: function () {
      return '<i class="art"></i><b>' + T.tracks[0][0] + "</b><small>" + T.tracks[0][1] + '</small><div><button type="button" data-do="prev" aria-label="' + (zh ? "上一首" : "Previous") + '">' + A.glyph("prev") +
        '</button><button type="button" data-do="play" aria-label="' + (zh ? "播放" : "Play") + '">' + A.glyph("play") + '</button><button type="button" data-do="next" aria-label="' + (zh ? "下一首" : "Next") + '"><span style="display:block;scale:-1 1">' + A.glyph("prev") + "</span></button></div>";
    },
    messages: function (sys) {
      return "<h6>" + T.who + "</h6>" + T.thread.slice(0, sys === "watchos" ? 2 : 4).map(function (m) { return '<p class="' + (m[0] ? "me" : "") + '">' + m[1] + "</p>"; }).join("");
    },
    reminders: function (sys) {
      return "<h6>" + T.apps.reminders + "</h6>" + T.rem.slice(0, sys === "watchos" ? 3 : 4).map(function (r) { return '<button type="button" data-do="tick" aria-pressed="false">' + r + "</button>"; }).join("");
    },
    notes: function () { var n = T.note.split("\n"); return "<h6>" + n[0] + "</h6>" + n.slice(1, 7).join("\n").trim(); },
    maps: function () { return svg(A.art.maps(), true); },
    clock: function () { return '<svg data-clock="30" viewBox="0 0 60 60"></svg>'; },
    settings: function (sys) {
      var v = VERSION[sys], t = T.set.info;
      return "<h6>" + T.apps.settings + "</h6><ul>" + [[zh ? "系统" : "System", v[0]], [t[2][0], v[1]], t[3], t[4]].map(function (r) { return "<li>" + r[0] + "<span>" + r[1] + "</span></li>"; }).join("") + "</ul>";
    },
    mail: function () {
      return "<h6>" + T.inbox + "</h6><ul>" + T.mails.map(function (m) { return "<li><b>" + m[0] + "</b>" + m[1] + "<small>" + m[2] + "</small></li>"; }).join("") + "</ul>";
    },
    safari: function (sys) {
      return "<b>" + T.web[0].replace("iOS", VERSION[sys] ? VERSION[sys][0].split(" ")[0] : "iOS") + "</b><span>idroid.run</span>";
    },
    calendar: function () {
      var d = new Date(), first = new Date(d.getFullYear(), d.getMonth(), 1).getDay(), n = new Date(d.getFullYear(), d.getMonth() + 1, 0).getDate(), s = "<tr>";
      for (var i = 0; i < first; i++) s += "<td></td>";
      for (i = 1; i <= n; i++) s += "<td>" + (i === d.getDate() ? "<b>" + i + "</b>" : i) + "</td>" + ((i + first) % 7 ? "" : "</tr><tr>");
      return "<h6>" + day({ year: "numeric", month: "long" }) + "</h6><table><tr>" + T.week.map(function (w) { return "<th>" + w + "</th>"; }).join("") + "</tr>" + s + "</tr></table>";
    },
    timer: function () {
      return '<div class="set">' + [1, 3, 5, 10].map(function (m) { return '<button type="button" data-min="' + m + '"><b>' + m + "</b>" + L.min + "</button>"; }).join("") + "</div>";
    }
  };
  var DARK = { timer: 1, clock: 1 }, WHITE_ON = { timer: 1, clock: 1, weather: 1, music: 1, safari: 1 };  // the latter: a bright status bar

  function page(sys, id) {
    var p = document.createElement("div");
    p.className = "app-page pg-" + id + (DARK[id] || sys === "watchos" && /messages|reminders/.test(id) ? " dark" : "");
    p.innerHTML = PAGES[id](sys);
    var track = 0, left = 0, clock = 0;
    function run() {
      p.innerHTML = '<div class="run" role="timer"></div><div class="ctl"><button type="button" data-do="cancel">' + L.cancel + '</button><button type="button" data-do="hold">' + L.pause + "</button></div>";
      say(); go();
    }
    function say() { p.querySelector(".run").textContent = left ? Math.floor(left / 60) + ":" + two(left % 60) : L.ready; }
    function go() { clearInterval(clock); clock = setInterval(function () { if (!p.isConnected || !left) { clearInterval(clock); return; } left--; say(); }, 1000); }
    p.addEventListener("click", function (e) {
      var b = e.target.closest("button");
      if (!b) return;
      e.stopPropagation();
      var what = b.dataset.do;
      if (b.dataset.min) { left = b.dataset.min * 60; run(); }
      else if (what === "tick") b.setAttribute("aria-pressed", b.getAttribute("aria-pressed") !== "true");
      else if (what === "play") {
        p.classList.toggle("play");
        b.innerHTML = p.classList.contains("play") ? '<svg class="g" viewBox="0 0 24 24" aria-hidden="true"><path stroke-width="4" d="M8 6v12M16 6v12"/></svg>' : A.glyph("play");
        b.setAttribute("aria-label", p.classList.contains("play") ? L.pause : zh ? "播放" : "Play");
      } else if (what === "prev" || what === "next") {
        track = (track + (what === "next" ? 1 : T.tracks.length - 1)) % T.tracks.length;
        p.querySelector("b").textContent = T.tracks[track][0]; p.querySelector("small").textContent = T.tracks[track][1];
      } else if (what === "cancel") { clearInterval(clock); p.innerHTML = PAGES.timer(); }
      else if (what === "hold" && left) {
        if (clock) { clearInterval(clock); clock = 0; b.textContent = L.go; } else { go(); b.textContent = L.pause; }
      }
    });
    return p;
  }

  // ---------- a device: its home, and one app at a time over it ----------
  function Face(sys, cls, html) {
    var f = document.createElement("div");
    f.className = "face " + cls;
    f.dataset.for = sys;
    f.setAttribute("role", "group");
    f.setAttribute("aria-label", zh ? "iDroid 中的演示：" + title2(sys) : "A demo of " + title2(sys) + " inside iDroid");
    f.innerHTML = html;
    glass.appendChild(f);
    var open = null, opener = null, way = f.querySelector(".bar");  // the home behind an app is out of the keyboard's reach
    function homes(off) { [].forEach.call(f.querySelectorAll(".home"), function (h) { h.inert = off; }); }
    f.launch = function (id, from) {
      if (open) return;
      open = page(sys, id);
      f.appendChild(open);
      f.classList.add("in");
      f.classList.toggle("light", !WHITE_ON[id]);
      opener = document.activeElement;
      if (way) { homes(true); way.focus({ preventScroll: true }); }
      tick();
      if (still || !open.animate) return;
      var a = f.getBoundingClientRect(), b = from.getBoundingClientRect(), k = a.width / f.offsetWidth || 1;
      var x = (b.left + b.width / 2 - a.left - a.width / 2) / k, y = (b.top + b.height / 2 - a.top - a.height / 2) / k;
      open.from = { transform: "translate(" + x + "px, " + y + "px) scale(" + b.width / a.width + ")", opacity: 0, borderRadius: "60px" };
      open.animate([open.from, { opacity: 1, offset: .4 }, { transform: "none", opacity: 1, borderRadius: "0px" }], { duration: 380, easing: "cubic-bezier(.2, .8, .2, 1)" });
    };
    f.leave = function () {
      if (!open) return false;
      var p = open; open = null;
      f.classList.remove("in", "light");
      if (way) { homes(false); if (f.contains(document.activeElement) && f.contains(opener)) opener.focus({ preventScroll: true }); }
      if (p.from) p.animate([{ transform: "none", opacity: 1 }, p.from], { duration: 260, easing: "ease-in", fill: "forwards" }).onfinish = function () { p.remove(); };
      else p.remove();
      return true;
    };
    f.addEventListener("click", function (e) {
      var b = e.target.closest("[data-app]");
      if (b && !f.own) f.launch(b.dataset.app, b.querySelector(".sq") || b);
    });
    return f;
  }
  function title2(sys) { return { ipados: "iPadOS", macos: "macOS", watchos: "watchOS", tvos: "tvOS", homeview: "HomeView" }[sys]; }
  function wall(i) { return '<div class="full" style="background:' + A.walls[i] + '"></div>'; }
  function bar(f, act) {  // the bar at the bottom: a tap or a swipe up
    var b = f.querySelector(".bar"), y = null, done = 0;
    b.addEventListener("pointerdown", function (e) { y = e.clientY; b.setPointerCapture(e.pointerId); });
    b.addEventListener("pointerup", function (e) { if (y !== null && y - e.clientY > 12) { done = e.timeStamp; act(); } y = null; });
    b.addEventListener("click", function (e) { if (!done || e.timeStamp - done > 400) act(); });
  }

  var MAKE = {
    ipados: function () {
      var f = Face("ipados", "ipad", wall(0) + '<div class="full home"><div class="wg"><button class="wc" type="button" data-app="clock" aria-label="' + T.apps.clock + '"><svg data-clock="29" viewBox="0 0 60 60"></svg></button>' +
        '<button class="ww" type="button" data-app="weather"><small>' + T.wx.place + "</small><b>21°</b><small>" + T.wx.cond + '</small></button><button class="wd" type="button" data-app="calendar"><em>' + day({ weekday: "long" }) + "</em><b>" + new Date().getDate() + "</b><small>" + T.event[0] + "</small></button></div>" +
        '<div class="gr">' + icons(["mail", "calendar", "maps", "weather", "reminders", "notes", "clock", "settings"]) + '</div><div class="dk frost">' + icons(["safari", "messages", "photos", "music"]) + "</div></div>" +
        '<div class="st"><span data-time></span><span>100%</span></div><button class="bar" type="button" aria-label="' + L.home + '"><i></i></button>');
      bar(f, f.leave);
      return f;
    },
    watchos: function () {
      var f = Face("watchos", "watch", '<button class="dial home" type="button" aria-label="' + (zh ? "表盘" : "Watch face") + '"><svg data-dial viewBox="0 0 188 230" aria-hidden="true"></svg></button><div class="full home ap" hidden>' +
        icons(["weather", "messages", "music", "clock", "photos", "maps", "reminders"]) + "</div>");
      var dial = f.querySelector(".dial"), apps = f.querySelector(".ap");
      function flip(on) { apps.hidden = !on; dial.hidden = on; if (!still && f.animate) (on ? apps : dial).animate([{ scale: on ? .7 : 1.25, opacity: 0 }, { scale: 1, opacity: 1 }], { duration: 320, easing: "cubic-bezier(.2, .8, .2, 1)" }); tick(); }
      f.own = true;
      dial.addEventListener("click", function () { flip(true); });
      apps.addEventListener("click", function (e) {
        var b = e.target.closest("[data-app]");
        if (b) { if (b.dataset.app === "clock") flip(false); else f.launch(b.dataset.app, b.querySelector(".sq")); }
      });
      crown.onclick = function () { if (!f.leave()) flip(apps.hidden); };
      return f;
    },
    homeview: function () {
      var f = Face("homeview", "hv", wall(2) + '<button class="big home" type="button" aria-label="' + (zh ? "时钟" : "Clock") + '"><span class="wx">' + A.glyph("part") + "21° " + T.wx.cond + '</span><span><b data-time></b>' + day({ weekday: "long", month: "long", day: "numeric" }) +
        '</span></button><div class="full home ap" hidden>' + icons(["calendar", "timer", "weather", "photos", "music", "notes"]) + '</div><button class="bar" type="button" aria-label="' + L.home + '"><i></i></button>');
      var big = f.querySelector(".big"), apps = f.querySelector(".ap");
      function list(on) {
        if (apps.hidden !== on) return;
        apps.hidden = !on; big.style.visibility = on ? "hidden" : "";
        if (on && !still && apps.animate) apps.animate([{ translate: "0 30%", opacity: 0 }, { translate: "0 0", opacity: 1 }], { duration: 320, easing: "cubic-bezier(.2, .8, .2, 1)" });
      }
      big.addEventListener("click", function () { list(true); });
      bar(f, function () { if (!f.leave()) list(apps.hidden); });
      return f;
    },
    tvos: function () {
      var ids = ["photos", "music", "weather", "maps", "messages"], at = 0;
      var f = Face("tvos", "tv", '<div class="top" style="background:' + A.walls[1] + '"><p><b>' + L.tv[0] + "</b>" + L.tv[1] + '</p></div><div class="full home"><div class="row">' + ids.map(function (id) { return icon(id, id === "maps").replace('<rect width="60"', '<rect x="-30" width="120"'); }).join("") + "</div></div>");
      var tiles = [].slice.call(f.querySelectorAll(".icn")), x = null, slid = false;
      f.own = true;
      function focus(i) { at = Math.max(0, Math.min(tiles.length - 1, i)); tiles.forEach(function (t, j) { t.classList.toggle("at-tile", j === at); }); }
      focus(0);
      f.addEventListener("pointerdown", function (e) { x = e.clientX; slid = false; });
      f.addEventListener("pointermove", function (e) {
        if (x === null || Math.abs(e.clientX - x) < 34) return;
        focus(at + (e.clientX > x ? 1 : -1)); x = e.clientX; slid = true;
      });
      ["pointerup", "pointercancel", "pointerleave"].forEach(function (n) { f.addEventListener(n, function () { x = null; }); });
      f.addEventListener("keydown", function (e) { var d = { ArrowRight: 1, ArrowLeft: -1 }[e.key]; if (d) { focus(at + d); tiles[at].focus(); e.preventDefault(); } });
      f.addEventListener("click", function (e) {
        if (slid) { slid = false; return; }
        if (f.leave()) return;
        var i = tiles.indexOf(e.target.closest(".icn"));
        if (i >= 0 && i !== at) focus(i); else f.launch(ids[at], tiles[at].querySelector(".sq"));
      });
      return f;
    },
    macos: function () {
      var DOCK = ["files", "safari", "messages", "photos", "music", "notes", "term", "settings"], top = 1, wins = {};
      // width, height, left, top: on a screen of 308 x 200, in the proportions such windows have on a Mac's
      var SIZE = { files: [198, 116, 20, 21], term: [130, 80, 162, 82], safari: [206, 132, 52, 24], messages: [164, 112, 34, 32], photos: [190, 120, 70, 28], music: [122, 122, 96, 24], notes: [158, 108, 88, 36], settings: [142, 122, 80, 28] };
      var f = Face("macos", "mac", wall(0) + '<div class="full desk"></div><div class="mb"><img src="/idroid-logo.svg" alt=""><b></b>' + L.menu.map(function (m) { return "<span>" + m + "</span>"; }).join("") + '<span data-stamp></span></div><div class="dk frost">' + icons(DOCK) + "</div>");
      var desk = f.querySelector(".desk"), name = f.querySelector(".mb b");
      f.own = true;
      function front(id) {
        wins[id].style.zIndex = ++top;
        name.textContent = title(id);
      }
      function body(id) {
        var b = document.createElement("div");
        b.className = "bd";
        if (id === "term") b.innerHTML = '<div class="term"><em>darwin@Mac ~ %</em> uname -sm\nDarwin arm64\n<em>darwin@Mac ~ %</em> sw_vers\nmacOS 27.2.1\n<em>darwin@Mac ~ %</em> ▮</div>';
        else if (id === "files") b.innerHTML = '<div class="fi"><ul>' + L.side.map(function (s) { return "<li>" + s + "</li>"; }).join("") + "</ul><div>" + L.dirs.map(function (d) { return '<span><svg viewBox="8 14 44 35" aria-hidden="true"><path d="M10 20a4 4 0 0 1 4-4h10l5 5h17a4 4 0 0 1 4 4v18a4 4 0 0 1-4 4H14a4 4 0 0 1-4-4z" fill="#1C8CF5"/><path d="M10 27h40v16a4 4 0 0 1-4 4H14a4 4 0 0 1-4-4z" fill="#5FC0FF"/></svg>' + d + "</span>"; }).join("") + "</div></div>";
        else b.appendChild(page("macos", id));
        return b;
      }
      function show(id, quiet) {
        if (wins[id]) { front(id); return; }
        var s = SIZE[id], w = wins[id] = document.createElement("div");
        w.className = "mw" + (id === "term" ? " dk-t" : "");
        w.style.cssText = "width:" + s[0] + "px;height:" + s[1] + "px;left:" + s[2] + "px;top:" + s[3] + "px";
        w.innerHTML = '<header><button type="button" aria-label="' + L.close + '"></button><i></i><i></i><span>' + (id === "files" ? "darwin" : id === "term" ? "darwin — zsh" : title(id)) + "</span></header>";
        w.appendChild(body(id));
        desk.appendChild(w);
        front(id);
        f.querySelector('.dk [data-app="' + id + '"]').classList.add("run");
        if (!quiet && !still && w.animate) w.animate([{ scale: .6, opacity: 0, translate: "0 40px" }, { scale: 1, opacity: 1, translate: "0 0" }], { duration: 300, easing: "cubic-bezier(.2, .8, .2, 1)" });
        w.addEventListener("pointerdown", function () { front(id); });
        w.querySelector("header button").addEventListener("click", function () {
          delete wins[id];
          f.querySelector('.dk [data-app="' + id + '"]').classList.remove("run");
          name.textContent = title("files");
          if (still || !w.animate) w.remove(); else w.animate([{ opacity: 1, scale: 1 }, { opacity: 0, scale: .9 }], { duration: 160 }).onfinish = function () { w.remove(); };
        });
        var bar = w.querySelector("header"), from = null;
        bar.addEventListener("pointerdown", function (e) {
          if (e.target.closest("button")) return;
          var k = f.getBoundingClientRect().width / f.offsetWidth || 1;
          from = [e.clientX, e.clientY, w.offsetLeft, w.offsetTop, k];
          bar.setPointerCapture(e.pointerId);
        });
        bar.addEventListener("pointermove", function (e) {
          if (!from) return;
          w.style.left = Math.max(30 - w.offsetWidth, Math.min(f.offsetWidth - 30, from[2] + (e.clientX - from[0]) / from[4])) + "px";
          w.style.top = Math.max(13, Math.min(f.offsetHeight - 40, from[3] + (e.clientY - from[1]) / from[4])) + "px";
        });
        ["pointerup", "pointercancel"].forEach(function (n) { bar.addEventListener(n, function () { from = null; }); });
      }
      f.querySelector(".dk").addEventListener("click", function (e) { var b = e.target.closest("[data-app]"); if (b) show(b.dataset.app); });
      show("files", true); show("term", true);
      return f;
    }
  };

  // ---------- clocks ----------
  function dial(d) {  // the watch's face: marks, hands, the date and two small readings
    var s = "", m = d.getMinutes(), h = d.getHours() % 12 + m / 60;
    for (var i = 0; i < 60; i++) s += '<path d="M94 ' + (i % 5 ? 29 : 27) + "V" + (i % 5 ? 33 : 39) + '" stroke="' + (i % 5 ? "#5c6068" : "#fff") + '" stroke-width="' + (i % 5 ? 1.3 : 2.6) + '" stroke-linecap="round" transform="rotate(' + i * 6 + ' 94 115)"/>';
    return '<circle cx="94" cy="115" r="90" fill="#10131b"/>' + s +
      '<g font-family="-apple-system,system-ui,sans-serif" text-anchor="middle" font-weight="600"><circle cx="24" cy="24" r="15" fill="#1c3f7a"/><text x="24.5" y="28.5" font-size="12" fill="#fff">21°</text><circle cx="164" cy="24" r="15" fill="#5b1420"/><text x="164" y="28.5" font-size="12" fill="#fff">' + d.getDate() + "</text>" +
      '<circle cx="24" cy="206" r="15" fill="#123d22"/><path d="M18 206l4 4 8-8" fill="none" stroke="#3ddc84" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/><circle cx="164" cy="206" r="12.5" fill="none" stroke="#1d5b36" stroke-width="4"/><path d="M164 193.500a12.500 12.500 0 1 1-12.500 12.500" fill="none" stroke="#3ddc84" stroke-width="4" stroke-linecap="round"/>' +
      '<text x="94" y="80" font-size="11" fill="#ff9f0a">' + d.toLocaleDateString(loc, { weekday: "short", day: "numeric" }) + "</text></g>" +
      '<g stroke-linecap="round" stroke="#fff"><path d="M94 115V72" stroke-width="7" transform="rotate(' + h * 30 + ' 94 115)"/><path d="M94 115V44" stroke-width="5" transform="rotate(' + m * 6 + ' 94 115)"/></g><path d="M94 127V36" stroke="#ff9f0a" stroke-width="1.6" stroke-linecap="round" transform="rotate(' + d.getSeconds() * 6 + ' 94 115)"/><circle cx="94" cy="115" r="4" fill="#ff9f0a"/>';
  }
  var faces = {}, on = null, beat = 0;
  function tick() {
    if (!on) return;
    var d = new Date(), q = function (s, fn) { [].forEach.call(on.querySelectorAll(s), fn); };
    q("[data-time]", function (e) { e.textContent = hm(d); });
    q("[data-stamp]", function (e) { e.textContent = d.toLocaleDateString(loc, { month: "short", day: "numeric", weekday: "short" }) + " " + hm(d); });
    q("[data-clock]", function (e) { e.innerHTML = A.clock(d, +e.dataset.clock, true); });
    q("[data-dial]", function (e) { e.innerHTML = dial(d); });
  }

  // The Mac and the TV are as wide as there is room: beside the text, out to the window's edge; under
  // it, the whole width. --fit is their size against the one they are drawn at, --off how far their
  // middle is from the phone's.
  function room() {
    var r = stage.getBoundingClientRect(), all = document.documentElement.clientWidth, beside = matchMedia("(min-width: 961px)").matches;
    var left = beside ? r.left - 22 : 8, right = beside ? all - 20 : all - 8, w = Math.min(580, right - left);
    if (beside) right = left + w;
    stage.style.setProperty("--fit", (w / 349).toFixed(4));  // 349: the Mac's base
    stage.style.setProperty("--off", ((left + right) / 2 - r.left - r.width / 2).toFixed(1) + "px");
  }
  addEventListener("resize", room);
  room();

  stage.addEventListener("system", function (e) {
    var sys = e.detail;
    if (on) on.classList.remove("on");
    clearInterval(beat);
    on = MAKE[sys] ? faces[sys] || (faces[sys] = MAKE[sys]()) : null;
    crown.tabIndex = sys === "watchos" ? 0 : -1;
    if (!on) return;
    void on.offsetWidth;  // so that a new one fades in too
    on.classList.add("on");
    tick();
    beat = setInterval(tick, 1000);
  });
})();
