// What the animations in custom.scss need from a script: drawings pause off the screen, eyes follow the
// pointer, numbers count up, cards and figures rise into view, pages fade in, and a θ goes back to the top.
// site/finish.py adds this file to every page. The site shows everything without it, only stiller.
;(() => {
  const still = matchMedia("(prefers-reduced-motion: reduce)")
  let hero, topButton, pointer

  const stage = new IntersectionObserver(
    (entries) => entries.forEach((e) => e.target.classList.toggle("offstage", !e.isIntersecting)),
    { rootMargin: "40px" },
  )

  const riser = new IntersectionObserver(
    (entries) => {
      for (const { target, isIntersecting } of entries) {
        if (!isIntersecting) continue
        riser.unobserve(target)
        target.classList.replace("below", "risen")
      }
    },
    { rootMargin: "0px 0px -4% 0px" },
  )

  function look() {
    const box = hero?.isConnected && hero.getBoundingClientRect()
    if (box) {
      const x = pointer.x - (box.left + box.width / 2)
      const y = pointer.y - (box.top + box.height / 2)
      const far = Math.max(Math.hypot(x, y), 120)
      hero.style.setProperty("--look-x", (x / far).toFixed(2))
      hero.style.setProperty("--look-y", (y / far).toFixed(2))
      hero.classList.add("following")
    }
    pointer = undefined
  }

  function countUp(el) {
    const end = Number(el.textContent)
    if (!end) return
    const start = performance.now()
    const tick = (now) => {
      const t = Math.min((now - start) / 1100, 1)
      el.textContent = Math.round(end * (1 - (1 - t) ** 3))
      if (t < 1) requestAnimationFrame(tick)
    }
    tick(start)
  }

  function setUp() {
    hero = document.querySelector(".home-hero")
    stage.disconnect()
    riser.disconnect()

    if (!topButton?.isConnected) {
      topButton = document.createElement("button")
      topButton.type = "button"
      topButton.className = "to-top"
      topButton.title = "Lên đầu trang"
      topButton.addEventListener("click", () =>
        window.scrollTo({ top: 0, behavior: still.matches ? "auto" : "smooth" }),
      )
      document.body.append(topButton)
    }
    onScroll()

    if (still.matches) return
    document.querySelectorAll(".home-hero, .topic-stage").forEach((el) => stage.observe(el))
    document.querySelectorAll(".home-stat .num").forEach(countUp)
    // Only what is below the fold: hiding what the reader already sees would make it flicker
    document
      .querySelectorAll(".topic-card, .folder-card, .recent-list li, article img")
      .forEach((el) => {
        if (el.getBoundingClientRect().top < innerHeight) return
        el.classList.add("below")
        riser.observe(el)
      })
  }

  let lastY = 0
  function onScroll() {
    // On a small screen the button covers text: there it only comes out while the reader scrolls back up
    const free = innerWidth > 800 || scrollY < lastY
    topButton?.classList.toggle("show", scrollY > innerHeight && free)
    lastY = scrollY
  }

  addEventListener("scroll", onScroll, { passive: true })
  addEventListener(
    "pointermove",
    (e) => {
      if (!hero || still.matches || e.pointerType === "touch") return
      if (!pointer) requestAnimationFrame(look)
      pointer = e
    },
    { passive: true },
  )

  setUp()
  let first = true
  document.addEventListener("nav", () => {
    // Quartz announces the first page too, which is already set up
    if (first) return (first = false)
    setUp()
    if (still.matches) return
    document
      .querySelector(".center")
      ?.animate([{ opacity: 0, transform: "translateY(10px)" }, {}], { duration: 260, easing: "ease-out" })
  })
})()
