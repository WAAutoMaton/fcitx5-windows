import { initPanel } from './index'

interface RenderPayload {
  genLow: number
  genHigh: number
  skinRev: number
  dpi: number
  layout: 0 | 1
  theme: 0 | 1 | 2
  accent: string | number | null
  selected: number
  hasPrev: boolean
  hasNext: boolean
  candidates: Array<{ text: string, label: string, comment: string }>
}

function crc16Ccitt(bytes: Uint8Array, length: number): number {
  let crc = 0xFFFF
  for (let i = 0; i < length; ++i) {
    crc ^= (bytes[i] << 8)
    for (let b = 0; b < 8; ++b) {
      if ((crc & 0x8000) !== 0) {
        crc = ((crc << 1) ^ 0x1021) & 0xFFFF
      }
      else {
        crc = (crc << 1) & 0xFFFF
      }
    }
  }
  return crc
}

function computeShadowExtents(element: Element) {
  const rect = element.getBoundingClientRect()
  let left = rect.left
  let top = rect.top
  let right = rect.right
  let bottom = rect.bottom

  const raw = window.getComputedStyle(element).boxShadow
  if (raw && raw !== 'none') {
    const vals = raw.split(' ').map(Number.parseFloat)
    for (let i = 0; i + 6 < vals.length; i += 7) {
      const offsetX = vals[i + 3] || 0
      const offsetY = vals[i + 4] || 0
      const blur = vals[i + 5] || 0
      const spread = vals[i + 6] || 0
      const minX = rect.left + offsetX - blur - spread
      const minY = rect.top + offsetY - blur - spread
      const maxX = rect.right + offsetX + blur + spread
      const maxY = rect.bottom + offsetY + blur + spread
      if (minX < left)
        left = minX
      if (minY < top)
        top = minY
      if (maxX > right)
        right = maxX
      if (maxY > bottom)
        bottom = maxY
    }
  }
  return { left, top, right, bottom, rect }
}

function setupWindowsSsr() {
  const postToHost = (...args: unknown[]) => {
    try {
      const wv = (window as unknown as { chrome?: { webview?: { postMessage: (msg: string) => void } } }).chrome?.webview
      wv?.postMessage(JSON.stringify(args))
    }
    catch {
      // Ignore outside WebView2 host
    }
  }

  window.fcitx = postToHost as unknown as FCITX
  window.fcitx.distribution = ''
  window.fcitx.host = { system: 'Windows', version: 11 }

  const beacon = document.createElement('canvas')
  beacon.id = 'fcitx-ssr-beacon'
  beacon.width = 48
  beacon.height = 4
  beacon.style.cssText = 'position:fixed;left:0;top:0;width:48px;height:4px;z-index:999999;pointer-events:none;image-rendering:pixelated;'
  document.body.appendChild(beacon)
  const ctx = beacon.getContext('2d', { alpha: true })!
  ctx.imageSmoothingEnabled = false

  const stage = document.createElement('div')
  stage.id = 'fcitx-ssr-stage'
  stage.style.cssText = 'position:absolute;left:0;top:16px;'
  document.body.appendChild(stage)

  initPanel(stage)

  const themeEl = document.getElementById('fcitx-theme') as HTMLElement
  const decorationEl = stage.querySelector('.fcitx-decoration') as HTMLElement
  const panelEl = stage.querySelector('.fcitx-panel') as HTMLElement

  // Disable color transition animations during off-screen instant capture.
  const overrideStyle = document.createElement('style')
  overrideStyle.textContent = `
    #fcitx-theme, #fcitx-theme * {
      --color-transition-duration: 0ms !important;
      transition: none !important;
    }
  `
  document.head.appendChild(overrideStyle)

  let lastTheme: -1 | 0 | 1 | 2 = -1
  let lastAccent: string | number | null | undefined

  function clearBeacon() {
    ctx.clearRect(0, 0, 48, 4)
  }

  function writeBeacon(
    genLow: number,
    genHigh: number,
    skinRev: number,
    cropX: number,
    cropY: number,
    cropW: number,
    cropH: number,
    insetL: number,
    insetT: number,
    insetR: number,
    insetB: number,
    dpi: number,
  ) {
    const b = new Uint8Array(36)
    b[0] = 0x46
    b[1] = 0x53
    b[2] = 0x52
    b[3] = genLow & 0xFF
    b[4] = (genLow >>> 8) & 0xFF
    b[5] = (genLow >>> 16) & 0xFF
    b[6] = (genLow >>> 24) & 0xFF
    b[7] = genHigh & 0xFF
    b[8] = (genHigh >>> 8) & 0xFF
    b[9] = skinRev & 0xFF
    b[10] = (skinRev >>> 8) & 0xFF
    b[11] = (skinRev >>> 16) & 0xFF
    b[12] = cropX & 0xFF
    b[13] = (cropX >>> 8) & 0xFF
    b[14] = cropY & 0xFF
    b[15] = (cropY >>> 8) & 0xFF
    b[16] = cropW & 0xFF
    b[17] = (cropW >>> 8) & 0xFF
    b[18] = cropH & 0xFF
    b[19] = (cropH >>> 8) & 0xFF
    const uL = insetL & 0xFFFF
    const uT = insetT & 0xFFFF
    const uR = insetR & 0xFFFF
    const uB = insetB & 0xFFFF
    b[20] = uL & 0xFF
    b[21] = (uL >>> 8) & 0xFF
    b[22] = uT & 0xFF
    b[23] = (uT >>> 8) & 0xFF
    b[24] = uR & 0xFF
    b[25] = (uR >>> 8) & 0xFF
    b[26] = uB & 0xFF
    b[27] = (uB >>> 8) & 0xFF
    b[28] = dpi & 0xFF
    b[29] = (dpi >>> 8) & 0xFF
    b[30] = 1
    const crc = crc16Ccitt(b, 31)
    b[31] = crc & 0xFF
    b[32] = (crc >>> 8) & 0xFF
    b[33] = 0x52
    b[34] = 0x53
    b[35] = 0x46

    for (let i = 0; i < 12; ++i) {
      const r = b[i * 3]
      const g = b[i * 3 + 1]
      const bl = b[i * 3 + 2]
      ctx.fillStyle = `rgb(${r}, ${g}, ${bl})`
      ctx.fillRect(i * 4, 0, 4, 4)
    }
  }

  ;(window as unknown as Record<string, unknown>).fcitxSsrClear = () => {
    window.fcitx.hidePanel()
    clearBeacon()
  }

  ;(window as unknown as Record<string, unknown>).fcitxSsrApplySkin = (styleJson: string, skinRev: number) => {
    clearBeacon()
    window.fcitx.setStyle(styleJson)
    const link = document.getElementById('fcitx-user') as HTMLLinkElement | null
    const href = link?.getAttribute('href') || ''
    if (link && href.length > 0) {
      let reported = false
      const done = () => {
        if (!reported) {
          reported = true
          postToHost('skinLoaded', skinRev)
        }
      }
      link.onload = done
      link.onerror = done
      setTimeout(done, 60)
    }
    else {
      postToHost('skinLoaded', skinRev)
    }
  }

  ;(window as unknown as Record<string, unknown>).fcitxSsrRender = (p: RenderPayload) => {
    if (!p.candidates || p.candidates.length === 0) {
      window.fcitx.hidePanel()
      clearBeacon()
      return
    }
    if (p.theme !== lastTheme) {
      window.fcitx.setTheme(p.theme)
      lastTheme = p.theme
    }
    if (p.accent !== lastAccent) {
      window.fcitx.setAccentColor(p.accent)
      lastAccent = p.accent
    }
    window.fcitx.setLayout(p.layout)
    window.fcitx.updateInputPanel([], false, [], [], [])
    const cands: Candidate[] = p.candidates.map(c => ({
      text: c.text,
      label: c.label,
      comment: c.comment,
      actions: [],
      spaceBetweenComment: true,
    }))
    const pageable = p.hasPrev || p.hasNext
    window.fcitx.setCandidates(
      cands,
      p.selected,
      pageable,
      p.hasPrev,
      p.hasNext,
      0,
      false,
      false,
      [],
    )
    themeEl.style.setProperty('--color-transition-duration', '0ms')

    const scale = window.devicePixelRatio || (p.dpi / 96)
    const pShadow = computeShadowExtents(panelEl)
    const dRect = decorationEl.getBoundingClientRect()
    const minCssY = 16
    const boxLeft = Math.max(0, Math.min(pShadow.left, dRect.left))
    const boxTop = Math.max(minCssY, Math.min(pShadow.top, dRect.top))
    const boxRight = Math.max(pShadow.right, dRect.right)
    const boxBottom = Math.max(pShadow.bottom, dRect.bottom)

    const cropX = Math.max(0, Math.floor(boxLeft * scale))
    const cropY = Math.max(Math.ceil(minCssY * scale), Math.floor(boxTop * scale))
    const cropRight = Math.min(2560, Math.max(cropX + 1, Math.ceil(boxRight * scale)))
    const cropBottom = Math.min(1440, Math.max(cropY + 1, Math.ceil(boxBottom * scale)))
    const cropW = Math.max(1, cropRight - cropX)
    const cropH = Math.max(1, cropBottom - cropY)

    const pLeftPx = Math.round(pShadow.rect.left * scale)
    const pTopPx = Math.round(pShadow.rect.top * scale)
    const pRightPx = Math.round(pShadow.rect.right * scale)
    const pBottomPx = Math.round(pShadow.rect.bottom * scale)

    const insetL = pLeftPx - cropX
    const insetT = pTopPx - cropY
    const insetR = cropRight - pRightPx
    const insetB = cropBottom - pBottomPx

    writeBeacon(
      p.genLow >>> 0,
      p.genHigh >>> 0,
      p.skinRev >>> 0,
      cropX,
      cropY,
      cropW,
      cropH,
      insetL,
      insetT,
      insetR,
      insetB,
      p.dpi,
    )
  }

  postToHost('ssrReady')
}

setupWindowsSsr()
