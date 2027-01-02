/* PrismRT site: the comparison slider and the large view of images.
   Both enhance markup that is complete without JavaScript. */
(function () {
  "use strict";

  function el(tag, className, attrs) {
    var node = document.createElement(tag);
    if (className) node.className = className;
    for (var name in attrs || {}) node.setAttribute(name, attrs[name]);
    return node;
  }

  /* ---- Comparison slider -------------------------------------------------
     .pr-compare holds two or more .pr-compare__item, each an image with a
     label (tools/site/hooks.py writes them). Two images are shown at a time,
     split at the handle; with three or more, each side has a menu. */

  function compare(root) {
    var items = Array.prototype.slice.call(root.querySelectorAll(".pr-compare__item"));
    if (items.length < 2) return;
    var names = items.map(function (item) {
      return item.querySelector(".pr-compare__label").textContent.trim();
    });
    var first = items[0].querySelector("img");
    var frame = el("div", "pr-compare__frame");
    frame.style.aspectRatio = first.getAttribute("width") + " / " + first.getAttribute("height");
    root.style.setProperty("--pr-aspect", first.getAttribute("width") / first.getAttribute("height"));
    root.insertBefore(frame, items[0]);
    items.forEach(function (item) { frame.appendChild(item); });

    var shown = [0, 1];
    var position = 50;
    var handle = el("div", "pr-compare__handle", {
      role: "slider", tabindex: "0", "aria-valuemin": "0", "aria-valuemax": "100",
      "aria-orientation": "horizontal"
    });
    handle.appendChild(el("span", "pr-compare__grip"));
    frame.appendChild(handle);
    var expand = el("button", "pr-compare__open", {
      type: "button", "aria-label": "Show the comparison full screen", "aria-pressed": "false"
    });
    frame.appendChild(expand);

    function move(value) {
      position = Math.min(100, Math.max(0, value));
      frame.style.setProperty("--pr-split", position + "%");
      var left = Math.round(position);
      handle.setAttribute("aria-valuenow", left);
      handle.setAttribute("aria-valuetext",
        names[shown[0]] + " " + left + "%, " + names[shown[1]] + " " + (100 - left) + "%");
    }

    function show() {
      items.forEach(function (item, i) {
        item.classList.toggle("is-left", i === shown[0]);
        item.classList.toggle("is-right", i === shown[1]);
      });
      handle.setAttribute("aria-label", "Compare " + names[shown[0]] + " with " + names[shown[1]]);
      move(position);
    }

    if (items.length > 2) {
      root.classList.add("has-menus");
      var menus = [0, 1].map(function (side) {
        var menu = el("select", "pr-compare__menu pr-compare__menu--" + (side ? "right" : "left"), {
          "aria-label": side ? "Right image" : "Left image"
        });
        names.forEach(function (name, i) { menu.add(new Option(name, i)); });
        menu.addEventListener("change", function () {
          shown[side] = Number(menu.value);
          sync();
          show();
        });
        return menu;
      });
      // Each menu offers every image but the one the other side shows, so a
      // choice never changes the other side.
      var sync = function () {
        menus.forEach(function (menu, side) {
          menu.value = shown[side];
          Array.prototype.forEach.call(menu.options, function (option, i) {
            option.disabled = i === shown[1 - side];
          });
        });
      };
      sync();
      // The menus take the place of the two labels, in the frame's corners.
      menus.forEach(function (menu) { frame.appendChild(menu); });
    }

    function follow(event) {
      var box = frame.getBoundingClientRect();
      move((event.clientX - box.left) / box.width * 100);
    }
    var dragging = false;
    frame.addEventListener("pointerdown", function (event) {
      if (event.button || event.target.closest(".pr-compare__open, .pr-compare__menu")) return;
      dragging = true;
      frame.setPointerCapture(event.pointerId);
      root.classList.add("is-dragging");
      follow(event);
      handle.focus({ preventScroll: true });
      // No image drag and no text selection; touch-action in prism.css
      // keeps vertical touch scrolling.
      event.preventDefault();
    });
    frame.addEventListener("pointermove", function (event) { if (dragging) follow(event); });
    ["pointerup", "pointercancel", "lostpointercapture"].forEach(function (type) {
      frame.addEventListener(type, function () {
        dragging = false;
        root.classList.remove("is-dragging");
      });
    });
    frame.addEventListener("dragstart", function (event) { event.preventDefault(); });

    handle.addEventListener("keydown", function (event) {
      var step = event.shiftKey ? 10 : 2;
      var next = {
        ArrowLeft: position - step, ArrowDown: position - step,
        ArrowRight: position + step, ArrowUp: position + step,
        PageDown: position - 10, PageUp: position + 10, Home: 0, End: 100
      }[event.key];
      if (next === undefined) return;
      event.preventDefault();
      move(next);
    });

    // Full screen: the whole comparison (slider, menus, caption) fills the
    // window, and the screen where the browser allows it. The class alone
    // covers browsers without element full screen (iPhone Safari).
    function maximise(on) {
      if (on === root.classList.contains("is-max")) return;
      root.classList.toggle("is-max", on);
      document.documentElement.classList.toggle("pr-no-scroll", on);
      expand.setAttribute("aria-pressed", String(on));
      expand.setAttribute("aria-label", on ? "Leave full screen" : "Show the comparison full screen");
      if (on && root.requestFullscreen) {
        root.requestFullscreen().catch(function () {});
      } else if (!on && document.fullscreenElement === root) {
        document.exitFullscreen().catch(function () {});
      }
      handle.focus({ preventScroll: true });
    }
    expand.addEventListener("click", function () {
      maximise(!root.classList.contains("is-max"));
    });
    document.addEventListener("fullscreenchange", function () {
      if (document.fullscreenElement !== root) maximise(false);
    });
    document.addEventListener("keydown", function (event) {
      if (event.key === "Escape") maximise(false);
    });

    show();
    root.classList.add("is-ready");
  }

  /* ---- Large view ---------------------------------------------------------
     Images link to their file (tools/site/hooks.py writes the links; the home
     page template writes its own). With JavaScript a link opens a dialog with
     the image and its caption. The images of a page are one group, the home
     page's strip another, and the images of a comparison a third.
     On the samples page each scene is a group. */

  // A caption's own sentence, without its credit fields.
  function sentence(caption) {
    var copy = caption.cloneNode(true);
    copy.querySelectorAll("[data-k]").forEach(function (field) { field.remove(); });
    return copy.textContent.trim();
  }

  // What the view shows for an image: its caption is the figure's, or the
  // credit beside it, or else its alt text; a comparison adds the image's label.
  function describe(link, img, label) {
    var box = link.closest("figure, .pr-credit");
    var caption = box && (box.querySelector("figcaption") || box);
    var strong = caption && caption.querySelector("strong");
    var text = strong ? strong.textContent :
      caption && caption.tagName === "FIGCAPTION" ? sentence(caption) : "";
    return {
      // The link holds the full image; the page may show a smaller copy.
      href: link.href || img.src, img: img, caption: caption, focus: link,
      title: text ? (label ? text + ", " + label : text) : img.alt
    };
  }

  var dialog = null;
  function view() {
    if (dialog) return dialog;
    var view = el("dialog", "pr-view", { "aria-labelledby": "pr-view-title" });
    view.innerHTML =
      '<div class="pr-view__stage"><img alt=""></div>' +
      '<div class="pr-view__side">' +
        '<div class="pr-view__text" aria-live="polite">' +
          '<h2 id="pr-view-title"></h2><dl></dl></div>' +
        '<div class="pr-view__bar">' +
          '<button type="button" class="pr-view__prev" aria-label="Previous image"></button>' +
          '<span class="pr-view__count"></span>' +
          '<button type="button" class="pr-view__next" aria-label="Next image"></button></div>' +
      '</div>' +
      '<button type="button" class="pr-view__close" aria-label="Close"></button>';
    document.body.appendChild(view);
    var stage = view.querySelector(".pr-view__stage");
    var image = stage.querySelector("img");
    var title = view.querySelector("h2");
    var list = view.querySelector("dl");
    var count = view.querySelector(".pr-view__count");
    var items = [];
    var current = 0;

    function open(index) {
      current = (index + items.length) % items.length;
      var item = items[current];
      var thumb = item.img;
      image.removeAttribute("src");  // never the previous picture under the new caption
      // The size of the file: data-size where the page gives the image a width of its own.
      var size = thumb.dataset.size ? thumb.dataset.size.split("x") :
        [thumb.getAttribute("width"), thumb.getAttribute("height")];
      image.width = size[0];
      image.height = size[1];
      image.style.setProperty("--pr-w", size[0]);
      image.style.setProperty("--pr-r", size[0] / size[1]);
      image.alt = thumb.alt;
      image.src = item.href;
      title.textContent = item.title;
      list.textContent = "";
      if (item.caption) item.caption.querySelectorAll("[data-k]").forEach(function (field) {
        var name = el("dt");
        var value = el("dd");
        name.textContent = field.dataset.k;
        field.childNodes.forEach(function (n) { value.appendChild(n.cloneNode(true)); });
        list.appendChild(name);
        list.appendChild(value);
      });
      count.textContent = (current + 1) + " / " + items.length;
      view.querySelector(".pr-view__side").scrollTop = 0;
      [1, -1].forEach(function (d) {
        new Image().src = items[(current + d + items.length) % items.length].href;
      });
    }

    view.querySelector(".pr-view__prev").addEventListener("click", function () { open(current - 1); });
    view.querySelector(".pr-view__next").addEventListener("click", function () { open(current + 1); });
    view.querySelector(".pr-view__close").addEventListener("click", function () { view.close(); });
    view.addEventListener("close", function () {
      document.documentElement.classList.remove("pr-view-open");
      items[current].focus.focus();
    });
    // On the document: the focused link of the caption goes away with its image.
    document.addEventListener("keydown", function (event) {
      if (!view.open) return;
      if (event.key === "ArrowLeft") open(current - 1);
      else if (event.key === "ArrowRight") open(current + 1);
      else return;
      event.preventDefault();
    });

    // A click beside the image closes the view; a horizontal swipe turns it.
    var start = null;
    stage.addEventListener("pointerdown", function (event) {
      start = { x: event.clientX, y: event.clientY, id: event.pointerId };
      stage.setPointerCapture(event.pointerId);
    });
    stage.addEventListener("pointerup", function (event) {
      if (!start || start.id !== event.pointerId) return;
      var dx = event.clientX - start.x;
      var dy = event.clientY - start.y;
      start = null;
      if (Math.abs(dx) > 40 && Math.abs(dx) > Math.abs(dy)) open(current + (dx < 0 ? 1 : -1));
      else if (Math.abs(dx) < 8 && Math.abs(dy) < 8) {
        var box = image.getBoundingClientRect();
        if (event.clientX < box.left || event.clientX > box.right ||
            event.clientY < box.top || event.clientY > box.bottom) view.close();
      }
    });
    stage.addEventListener("pointercancel", function () { start = null; });
    stage.addEventListener("dragstart", function (event) { event.preventDefault(); });

    dialog = {
      show: function (group, index) {
        items = group;
        open(index);
        document.documentElement.classList.add("pr-view-open");
        view.showModal();
        view.querySelector(".pr-view__close").focus();
      }
    };
    return dialog;
  }

  function gallery(links) {
    // The strip, the hero and each sample scene are groups of their own; the other images share the page's.
    var groups = new Map();
    links.forEach(function (link) {
      var key = link.closest(".pr-strip, .pr-hero, .pr-scene") || document;
      if (!groups.has(key)) groups.set(key, []);
      groups.get(key).push(link);
    });
    groups.forEach(function (group) {
      var items = group.map(function (link) {
        return describe(link, link.querySelector("img") || document.querySelector(link.dataset.image));
      });
      group.forEach(function (link, i) {
        link.setAttribute("aria-haspopup", "dialog");
        link.addEventListener("click", function (event) {
          if (event.button || event.ctrlKey || event.metaKey || event.shiftKey) return;
          event.preventDefault();
          view().show(items, i);
        });
      });
    });
  }

  /* ---- Download buttons --------------------------------------------------
     Marks the packages for the visitor's system (the buttons are plain links
     and work without this). */

  function system() {
    var data = navigator.userAgentData;
    var text = ((data && data.platform) || "") + " " + (navigator.userAgent || "");
    if (/android|iphone|ipad|ipod|cros/i.test(text)) return "";
    if (/win/i.test(text) && !/darwin/i.test(text)) return "windows";
    if (/mac/i.test(text)) return "macos";
    if (/linux|x11/i.test(text)) return "linux";
    return "";
  }

  var mine = system();
  if (mine) {
    document.querySelectorAll('.pr-dl[data-os="' + mine + '"]').forEach(function (link) {
      link.classList.add("pr-dl--mine");
    });
  }

  /* The hero's download button: the main part downloads the visitor's package, the
     caret opens a menu of all three (links, so it is complete if this fails). */
  document.querySelectorAll(".pr-dlbtn").forEach(function (root) {
    var main = root.querySelector(".pr-dlbtn__main");
    var caret = root.querySelector(".pr-dlbtn__caret");
    var menu = root.querySelector(".pr-dlbtn__menu");
    var items = Array.prototype.slice.call(menu.querySelectorAll("a"));
    caret.hidden = false;
    var own = mine && menu.querySelector('a[data-os="' + mine + '"]');
    if (own) {
      main.href = own.href;
      main.insertBefore(own.querySelector("svg").cloneNode(true), main.firstChild);
    }

    function show(open, focus) {
      menu.hidden = !open;
      menu.classList.remove("pr-dlbtn__menu--up");
      if (open) {
        // Opens downward; upward only when the viewport has no room below.
        var low = menu.getBoundingClientRect().bottom > window.innerHeight;
        if (low && caret.getBoundingClientRect().top > menu.offsetHeight) menu.classList.add("pr-dlbtn__menu--up");
      }
      caret.setAttribute("aria-expanded", open ? "true" : "false");
      if (open && focus) items[focus === "last" ? items.length - 1 : 0].focus();
    }
    function step(by) {
      var at = items.indexOf(document.activeElement);
      items[(at + by + items.length) % items.length].focus();
    }
    caret.addEventListener("click", function () { show(menu.hidden); });
    caret.addEventListener("keydown", function (e) {
      if (e.key === "ArrowDown") { e.preventDefault(); show(true, "first"); }
      else if (e.key === "ArrowUp") { e.preventDefault(); show(true, "last"); }
    });
    menu.addEventListener("keydown", function (e) {
      if (e.key === "ArrowDown") { e.preventDefault(); step(1); }
      else if (e.key === "ArrowUp") { e.preventDefault(); step(-1); }
      else if (e.key === "Home") { e.preventDefault(); items[0].focus(); }
      else if (e.key === "End") { e.preventDefault(); items[items.length - 1].focus(); }
      else if (e.key === "Tab") show(false);
    });
    root.addEventListener("keydown", function (e) {
      if (e.key === "Escape" && !menu.hidden) { show(false); caret.focus(); }
    });
    document.addEventListener("click", function (e) {
      if (!root.contains(e.target)) show(false);
    });
  });

  // Videos have controls (tools/site/hooks.py). They start by themselves only
  // for visitors who did not ask their system for less motion.
  if (window.matchMedia("(prefers-reduced-motion: reduce)").matches) {
    document.querySelectorAll("video[autoplay]").forEach(function (video) {
      video.autoplay = false;
      video.pause();
    });
  }

  document.querySelectorAll(".pr-compare").forEach(compare);
  // Figures in the documents open in the viewer too: wrap each image that has no link of its own.
  document.querySelectorAll(".md-typeset figure img").forEach(function (img) {
    if (img.closest("a, .pr-compare")) return;
    var link = document.createElement("a");
    link.className = "pr-gallery__open";
    link.href = img.currentSrc || img.src;
    img.parentNode.insertBefore(link, img);
    link.appendChild(img);
  });
  var links = Array.prototype.slice.call(document.querySelectorAll(".pr-gallery__open"));
  if (links.length && typeof HTMLDialogElement === "function") gallery(links);
})();
