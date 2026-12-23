// SPDX-License-Identifier: GPL-3.0-or-later
// The system's name in the home page's headline. A tap on the name puts in the next one, a tap on
// a system under the headline that one: the name rolls over, and the device beside it becomes that
// system's. Nothing changes by itself. What it says of a system is what the system's card on the
// page (its id is the button's data-sys) says.
(function () {
  var name = document.querySelector(".sysname"), pick = document.querySelector(".pick"), picked = document.querySelector(".picked");
  var stage = document.querySelector(".stage");
  if (!name || !pick || !picked || !stage) return;
  var typed = name.querySelector("span"), word = name.querySelector("b"), what = picked.querySelector(".what");
  var notes = stage.querySelectorAll(".demo-note");
  var buttons = [].slice.call(pick.querySelectorAll("button")), at = 0;
  var still = matchMedia("(prefers-reduced-motion: reduce)").matches || !word.animate;
  var GLIDE = { duration: 500, easing: "cubic-bezier(.3, .9, .3, 1)" }, going = null;
  var mark = document.createElement("span");
  mark.className = "at";
  pick.insertBefore(mark, pick.firstChild);

  function place() {
    var b = buttons[at];
    mark.style.width = b.offsetWidth + "px";
    mark.style.height = b.offsetHeight + "px";
    mark.style.transform = "translate(" + b.offsetLeft + "px, " + b.offsetTop + "px)";
  }

  // The old name rolls out as the new one rolls in; the width goes with them, so the full stop
  // after the name glides to its new place.
  function roll(old, text, up) {
    var from = word.getBoundingClientRect().width;
    if (going) going.cancel();
    if (typed.classList.contains("typed")) {  // done with, or cut short
      typed.classList.remove("typed");
      typed.lastChild.replaceWith(typed.lastChild.textContent);
    }
    word.textContent = "";
    var now = document.createElement("span");
    now.textContent = text;
    word.appendChild(now);
    if (still) return;
    var gone = document.createElement("span"), far = up ? 105 : -105;
    gone.className = "old";
    gone.setAttribute("aria-hidden", "true");
    gone.textContent = old;
    word.appendChild(gone);
    word.classList.add("roll");
    now.animate([{ transform: "translateY(" + far + "%)" }, { transform: "none" }], GLIDE);
    gone.animate([{ transform: "none" }, { transform: "translateY(" + -far + "%)" }], GLIDE);
    going = word.animate([{ width: from + "px" }, { width: word.getBoundingClientRect().width + "px" }], GLIDE);
    going.onfinish = function () {
      gone.remove();
      word.classList.remove("roll");
    };
  }

  function choose(i) {
    i %= buttons.length;
    if (i === at) return;
    var b = buttons[i], old = buttons[at], card = document.getElementById(b.dataset.sys), up = i > at;
    at = i;
    buttons.forEach(function (o) { o.setAttribute("aria-pressed", o === b); });
    place();
    roll(old.textContent, b.textContent, up);
    what.textContent = card.querySelector(".tag").textContent + " · " + card.querySelector(".state").textContent;
    picked.hash = card.id;
    stage.dataset.sys = card.id;
    notes.forEach(function (n) { n.hidden = (n.dataset.for || "ios") !== card.id; });
    stage.dispatchEvent(new CustomEvent("system", { detail: card.id }));
  }

  name.addEventListener("click", function () { choose(at + 1); });
  buttons.forEach(function (b, i) { b.addEventListener("click", function () { choose(i); }); });
  place();
  addEventListener("resize", place);
  if (document.fonts) document.fonts.ready.then(place);
})();
