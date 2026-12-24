// Отрисовка страницы телетекста уровня 1 на canvas — тот же разбор атрибутов, что
// (ETSI EN 300 706 §12.2 табл. 26, §15.3 ESC).
// rows: {номер ряда: [40 кодов]}; opts: {reveal, cursor:{r,c},
//   over: {'r,c': символ} — поправки X/26 (уже подходящие к клеткам),
//   cs: 96 символов основного набора для кодов 0x20..0x7F (без него —
//       латиница с немецким вариантом), cs2: второй набор для ESC (или нет),
//   flashOn: фаза мигания (true — мигающие символы видны),
//   tv: как на экране ТВ — видно только содержимое рамок (новости, субтитры)}.
// Возвращает ссылки на страницы [{r,c,p}] со свойствами .flash и .box —
// есть ли на странице мигание и рамки.
const TT = (() => {
  const COL = ['#000', '#f00', '#0f0', '#ff0', '#00f', '#f0f', '#0ff', '#fff'];
  const DEF_CLUT = [
    '#000000','#ff0000','#00ff00','#ffff00','#0000ff','#ff00ff','#00ffff','#ffffff',
    '#000000','#770000','#007700','#777700','#000077','#770077','#007777','#777777',
    '#ff0055','#ff7700','#00ff77','#ffffbb','#00ccaa','#550000','#665522','#cc7777',
    '#333333','#ff7777','#77ff77','#ffff77','#7777ff','#ff77ff','#77ffff','#dddddd'
  ];
  const REMAP_FG = [0,0,0,8,8,16,16,16], REMAP_BG = [0,8,16,8,16,8,16,24];
  function l25Bits(tr, lo1, hi1) {
    let val = 0;
    for (let b = lo1; b <= hi1; b++) {
      const idx = Math.floor((b - 1) / 18), bit = (b - 1) % 18;
      const t = (idx >= 0 && idx < 13 && tr[idx] >= 0) ? tr[idx] : 0;
      if ((t >> bit) & 1) val |= (1 << (b - lo1));
    }
    return val;
  }
  function rgb12(c) {
    const h = n => ((n & 15) * 17).toString(16).padStart(2, '0');
    return '#' + h(c) + h(c >> 4) + h(c >> 8);
  }
  function drawG3(g, x, y, w, h, ch) {
    if (ch >= 0x40 && ch <= 0x5f) {
      const mx = x + w / 2, my = y + h / 2, lw = Math.max(2, w / 6), lh = Math.max(2, h / 10);
      const hl = (x0, x1, yy) => g.fillRect(x0, yy - lh / 2, x1 - x0, lh);
      const vl = (xx, y0, y1) => g.fillRect(xx - lw / 2, y0, lw, y1 - y0);
      if (ch === 0x48) hl(x, x + w, my);
      else if (ch === 0x49) vl(mx, y, y + h);
      else if (ch === 0x4a) { hl(mx, x + w, my); vl(mx, my, y + h); }
      else if (ch === 0x4b) { hl(x, mx + lw / 2, my); vl(mx, my, y + h); }
      else if (ch === 0x4c) { hl(mx, x + w, my); vl(mx, y, my + lh / 2); }
      else if (ch === 0x4d) { hl(x, mx + lw / 2, my); vl(mx, y, my + lh / 2); }
      else if (ch === 0x53) g.fillRect(x, y, w, h);
      else { hl(x, x + w, my); vl(mx, y, y + h); }
      return;
    }
    const inv = ch >= 0x60 && ch <= 0x7f, base = inv ? ch - 0x40 : ch;
    for (let yy = 0; yy < h; yy++) {
      const v = (yy + 0.5) / h;
      for (let xx = 0; xx < w; xx++) {
        const u = (xx + 0.5) / w;
        let on = false;
        switch (base) {
          case 0x20: on = v >= (2 / 3) + (2 / 3) * u; break;
          case 0x21: on = v >= (2 / 3) + (1 / 3) * u; break;
          case 0x22: on = v >= (1 / 3) + (4 / 3) * u; break;
          case 0x23: on = v >= (1 / 3) + (2 / 3) * u; break;
          case 0x24: on = v >= 2 * u; break;
          case 0x25: on = v >= u; break;
          case 0x26: on = u <= 0.5; break;
          case 0x27: on = v >= 0.5 && v >= u && v >= 1 - u; break;
          case 0x28: on = v >= (1 / 3) - (2 / 3) * u; break;
          case 0x29: on = v >= (1 / 3) - (1 / 3) * u; break;
          case 0x2a: on = v >= (2 / 3) - (4 / 3) * u; break;
          case 0x2b: on = v >= (2 / 3) - (2 / 3) * u; break;
          case 0x2c: on = v >= 1 - 2 * u; break;
          case 0x2d: on = v >= (2 / 3) - (1 / 3) * u; break;
          case 0x2e: on = u <= 0.5 && v >= u && v <= 1 - u; break;
          case 0x2f: on = v <= 0.5 && v <= u && v <= 1 - u; break;
          case 0x30: on = v >= (4 / 3) - (2 / 3) * u; break;
          case 0x31: on = v >= 1 - (1 / 3) * u; break;
          case 0x32: on = v >= (5 / 3) - (4 / 3) * u; break;
          case 0x33: on = v >= 1 - (2 / 3) * u; break;
          case 0x34: on = v >= 2 - 2 * u; break;
          case 0x35: on = v >= 1 - u; break;
          case 0x36: on = v >= 0.5; break;
          case 0x37: on = u >= 0.5; break;
          case 0x38: on = v >= (2 / 3) * (u - 0.5); break;
          case 0x39: on = v >= (1 / 3) * u; break;
          case 0x3a: on = v >= (4 / 3) * (u - 0.5); break;
          case 0x3b: on = v >= (2 / 3) * u; break;
          case 0x3c: on = v >= 2 * (u - 0.5); break;
          case 0x3d: on = v >= (1 / 3) + (1 / 3) * u; break;
          case 0x3e: on = u >= 0.5 && v <= u && v >= 1 - u; break;
          case 0x3f: on = true; break;
        }
        if (inv) on = !on;
        if (on) g.fillRect(x + xx, y + yy, 1, 1);
      }
    }
  }
  const DE = {0x23:'#',0x24:'$',0x40:'§',0x5b:'Ä',0x5c:'Ö',0x5d:'Ü',0x5e:'^',0x5f:'_',0x60:'°',0x7b:'ä',0x7c:'ö',0x7d:'ü',0x7e:'ß',0x7f:'■'};
  const DEF = Array.from({length: 96}, (_, i) => DE[i + 0x20] || String.fromCharCode(i + 0x20)).join('');
  const CW = 12, CH = 20, TVGREY = '#3c3c3c';
  let CS = null;                                       // набор последней отрисованной страницы

  // Знакогенератор SAA5050 (как в приёмниках и BBC Micro Mode 7): матрицы 5×9 из проекта
  // только знаки наборов; код:9 рядов в hex.
  const FONT_SRC = "20:000000000000000000;21:040404040400040000;22:0a0a0a000000000000;23:0a0a1f0a1f0a0a0000;24:0e15140e05150e0000;25:181902040813030000;26:0814140815120d0000;27:040404000000000000;28:020408080804020000;29:080402020204080000;2a:04150e040e15040000;2b:0004041f0404000000;2c:000000000004040800;2d:0000000e0000000000;2e:000000000000040000;2f:000102040810000000;30:040a1111110a040000;31:040c040404040e0000;32:0e11010608101f0000;33:1f01020601110e0000;34:02060a121f02020000;35:1f101e0101110e0000;36:0608101e11110e0000;37:1f0102040808080000;38:0e11110e11110e0000;39:0e11110f01020c0000;3a:000004000000040000;3b:000004000004040800;3c:020408100804020000;3d:00001f001f00000000;3e:080402010204080000;3f:0e1102040400040000;40:0e11171517100e0000;41:040a11111f11110000;42:1e11111e11111e0000;43:0e11101010110e0000;44:1e11111111111e0000;45:1f10101e10101f0000;46:1f10101e1010100000;47:0e11101013110f0000;48:1111111f1111110000;49:0e04040404040e0000;4a:0101010101110e0000;4b:111214181412110000;4c:1010101010101f0000;4d:111b15151111110000;4e:111119151311110000;4f:0e11111111110e0000;50:1e11111e1010100000;51:0e11111115120d0000;52:1e11111e1412110000;53:0e11100e01110e0000;54:1f0404040404040000;55:1111111111110e0000;56:1111110a0a04040000;57:1111111515150a0000;58:11110a040a11110000;59:11110a040404040000;5a:1f01020408101f0000;5b:0f08080808080f0000;5c:001008040201000000;5d:1e02020202021e0000;5e:040a11000000000000;5f:0000000000001f0000;60:080402000000000000;61:00000e010f110f0000;62:10101e1111111e0000;63:00000f1010100f0000;64:01010f1111110f0000;65:00000e111f100e0000;66:0204040e0404040000;67:00000f1111110f010e;68:10101e111111110000;69:04000c0404040e0000;6a:040004040404040408;6b:0808090a0c0a090000;6c:0c04040404040e0000;6d:00001a151515150000;6e:00001e111111110000;6f:00000e1111110e0000;70:00001e1111111e1010;71:00000f1111110f0101;72:00000b0c0808080000;73:00000f100e011e0000;74:04040e040404020000;75:0000111111110f0000;76:000011110a0a040000;77:0000111115150a0000;78:0000110a040a110000;79:0000111111110f010e;7a:00001f0204081f0000;7b:030404080404030000;7c:040404040404040000;7d:180404020404180000;7e:081502000000000000;a1:000004000404040404;a3:0609081c08081f0000;a4:0000110e0a0e110000;a7:0e11100e110e01110e;b0:060906000000000000;bc:080808080903050701;bd:101010101601020407;be:180418041903050701;bf:00000400040408110e;c4:0a000e111f11110000;c5:04000e111f11110000;c9:02041f101e101f0000;d6:0a000e1111110e0000;dc:0a00111111110e0000;df:0c1212161111161010;e0:08040e010f110f0000;e1:02040e010f110f0000;e2:040a0e010f110f0000;e4:0a000e010f110f0000;e5:04000e010f110f0000;e7:00000f1010100f0204;e8:08040e111f100e0000;e9:02040e111f100e0000;ea:040a0e111f100e0000;eb:0a000e111f100e0000;ec:0804000c04040e0000;ed:0204000c04040e0000;ee:040a000c04040e0000;ef:0a000c0404040e0000;f1:050a1e111111110000;f2:0804000e11110e0000;f3:0204000e11110e0000;f4:040a000e11110e0000;f6:000a000e11110e0000;f7:0004001f0004000000;f9:0804111111110f0000;fa:0204111111110f0000;fb:040a001111110f0000;fc:000a001111110f0000;fd:0204111111110f010e;10d:0a040f1010100f0000;11b:0a040e111f100e0000;159:05020b0c0808080000;161:0a040f100e011e0000;165:09091c080808040000;16f:0400111111110f0000;17e:0a041f0204081f0000;402:1e08080e0909090102;403:02041f101010100000;404:0609101c1009060000;406:0e04040404040e0000;407:0a000e0404040e0000;408:0101010101110e0000;409:0c1414171515170000;40a:1414141f1515170000;40b:1e08080e0909090000;40c:020411121812110000;40f:1111111111111f0400;410:0e1111111f11110000;411:1f10101f11111f0000;412:1e11111e11111e0000;413:1f1010101010100000;414:060a0a0a0a0a1f1100;415:1f10101e10101f0000;416:1515150e1515150000;417:0e11010601110e0000;418:111113151911110000;419:151113151911110000;41a:111214181412110000;41b:070909090909190000;41c:111b15151111110000;41d:1111111f1111110000;41e:0e11111111110e0000;41f:1f1111111111110000;420:1e11111e1010100000;421:0e11101010110e0000;422:1f0404040404040000;423:1111111f01011f0000;424:041f1515151f040000;425:11110a040a11110000;426:1212121212121f0100;427:1111111f0101010000;428:1515151515151f0000;429:1515151515151f0100;42a:1808080f09090f0000;42b:1111111d15151d0000;42c:1010101f11111f0000;42d:0c12010701120c0000;42e:1215151d1515120000;42f:0f11110f0509110000;430:00000e010f110f0000;431:0e101e1111111e0000;432:00001e111e111e0000;433:00001f101010100000;434:0000060a0a0a1f1100;435:00000e111f100e0000;436:000015150e15150000;437:00000e1106110e0000;438:000011131519110000;439:000411131519110000;43a:000011121c12110000;43b:000007090909190000;43c:0000111b1511110000;43d:000011111f11110000;43e:00000e1111110e0000;43f:00001f111111110000;440:00001e1111111e1010;441:00000e1110110e0000;442:00001f040404040000;443:0000111111110f010e;444:00040e1515150e0400;445:0000110a040a110000;446:0000121212121f0100;447:00001111110f010000;448:0000151515151f0000;449:0000151515151f0100;44a:000018080e090e0000;44b:000011111d151d0000;44c:000010101e111e0000;44d:00000c1206120c0000;44e:000012151d15120000;44f:00000f110f05190000;452:081e080e0909090102;453:02041f101010100000;454:00000c1218120c0000;456:04000c0404040e0000;457:0a000c0404040e0000;458:040004040404040408;459:00000c141615160000;45a:000014141e15160000;45b:081e080e0909090000;45c:020411121c12110000;2014:0000001f0000000000;2016:0a0a0a0a0a0a0a0000;2190:0004081f0804000000;2191:00040e150404000000;2192:0004021f0204000000;25a0:1f1f1f1f1f1f1f0000";
  const FONT = new Map(FONT_SRC.split(';').map(e => { const [k, v] = e.split(':');
    return [parseInt(k, 16), Array.from({length: 9}, (_, i) => parseInt(v.substr(2 * i, 2), 16))]; }));
  const ROUND = new Map();
  // клетка 12×20 со «сглаживанием» SAA5050: пустая точка получает угловую четверть там,
  // где по диагонали сходятся две закрашенные соседки -> прямоугольники [x, y, w] по рядам
  function rounded(code) {
    if (ROUND.has(code)) return ROUND.get(code);
    const g = FONT.get(code); let runs = null;
    if (g) {
      const px = (c, r) => c >= 1 && c < 6 && r >= 1 && r < 10 && ((g[r - 1] >> (5 - c)) & 1) === 1;
      const m = Array.from({length: 20}, () => new Array(12).fill(false));
      for (let r = 0; r < 10; r++) for (let c = 0; c < 6; c++) {
        const x = 2 * c, y = 2 * r;
        if (px(c, r)) { m[y][x] = m[y][x + 1] = m[y + 1][x] = m[y + 1][x + 1] = true; continue; }
        const w = px(c - 1, r), e = px(c + 1, r), n = px(c, r - 1), so = px(c, r + 1);
        if (w && n && !px(c - 1, r - 1)) m[y][x] = true;
        if (e && n && !px(c + 1, r - 1)) m[y][x + 1] = true;
        if (w && so && !px(c - 1, r + 1)) m[y + 1][x] = true;
        if (e && so && !px(c + 1, r + 1)) m[y + 1][x + 1] = true;
      }
      runs = [];
      for (let y = 0; y < 20; y++) for (let x = 0; x < 12;) {
        if (!m[y][x]) { x++; continue; }
        let x1 = x; while (x1 < 12 && m[y][x1]) x1++;
        runs.push([x, y, x1 - x]); x = x1;
      }
    }
    ROUND.set(code, runs);
    return runs;
  }

  function parseL25(l25, cs) {
    const pal = {clut: DEF_CLUT.slice(), screen: 0, rowCol: new Array(25).fill(0), blackBgSub: false,
                 fgRemap: 0, bgRemap: 0, leftC: 0, rightC: 0, active: false,
                 dc4g: (l25 && l25.dc4g) || [0,1,2,3], dc4n: (l25 && l25.dc4n) || [0,1,2,3],
                 dc16g: (l25 && l25.dc16g) || [0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15],
                 dc16n: (l25 && l25.dc16n) || [0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15]};
    const enh = Array.from({length: 25}, () => Array.from({length: 56}, () => null));
    if (!l25 || (!l25['26'] && !l25['28'])) return {pal, enh};
    const p28 = l25['28'] || {}, p26 = l25['26'] || {};
    const apply28 = (tr, base, glob) => {
      if (!tr || tr[0] < 0 || l25Bits(tr, 1, 4) !== 0) return;
      pal.active = true;
      if (glob) {
        const le = l25Bits(tr, 22, 22) !== 0, re = l25Bits(tr, 23, 23) !== 0, lc = l25Bits(tr, 25, 28);
        if (le) { pal.leftC = lc === 0 ? 16 : lc; pal.rightC = re ? Math.max(0, 16 - pal.leftC) : 0; }
        else if (re) { pal.leftC = 0; pal.rightC = 16; }
      }
      for (let i = 0; i < 16; i++) pal.clut[base + i] = rgb12(l25Bits(tr, 29 + i * 12, 40 + i * 12));
      if (glob) {
        pal.screen = l25Bits(tr, 221, 225);
        const dr = l25Bits(tr, 226, 230);
        pal.rowCol[0] = 0;
        for (let r = 1; r < 25; r++) pal.rowCol[r] = dr;
        pal.blackBgSub = l25Bits(tr, 231, 231) !== 0;
        const rm = l25Bits(tr, 232, 234) & 7;
        pal.fgRemap = REMAP_FG[rm]; pal.bgRemap = REMAP_BG[rm];
      }
    };
    if (p28['4']) apply28(p28['4'], 0, !p28['0']);
    if (p28['0']) apply28(p28['0'], 16, true);
    else if (p28['2'] && p28['2'][0] === 0) {
      pal.active = true;
      for (let i = 0; i < 16; i++) pal.clut[16 + i] = rgb12(l25Bits(p28['2'], 19 + i * 12, 30 + i * 12));
      pal.blackBgSub = true;
    }
    const getE = (r, c) => enh[r][c] || (enh[r][c] = {fg:-1,bg:-1,mosaic:0,g3:0,drcs:-1,text:'',hasAttr:false,hasFont:false,bold:false,italic:false,prop:false,flash:-1,objMode:0});
    const run = (stream, origR, origC, otype, depth) => {
      if (depth > 4) return;
      let curR = otype === 0 ? -1 : origR, curC = otype === 0 ? 0 : origC, modR = 0, modC = 0, hasMod = false;
      let gdrcsSub = 0, ndrcsSub = 0;
      let objFg = otype === 3 ? pal.fgRemap + 7 : -1, objBg = otype === 3 ? pal.bgRemap : -1;
      for (const v of stream) {
        if (v < 0) { curR = -1; hasMod = false; continue; }
        const addr = v & 0x3f, mode = (v >> 6) & 0x1f, data = (v >> 11) & 0x7f;
        if (addr >= 40) {
          if (mode === 0x1f) break;
          if (mode === 0x10) { modR = addr - 40; modC = data; hasMod = true; continue; }
          if (mode === 0x18) { if ((data >> 6) & 1) ndrcsSub = data & 15; else gdrcsSub = data & 15; pal.active = true; hasMod = false; continue; }
          if (mode >= 0x11 && mode <= 0x13) {
            const itype = mode - 0x10, src = (addr >> 3) & 3, N9 = ((addr & 3) << 7) | data;
            const bR = (curR >= 0 ? curR : 0) + (hasMod ? modR : 0), bC = curC + (hasMod ? modC : 0);
            hasMod = false;
            if (src === 1) {
              const dc0 = (N9 >> 4) & 15, ti0 = N9 & 15, sub = [];
              const dcs = Object.keys(p26).map(Number).sort((a,b) => a - b);
              for (const dc of dcs) {
                if (dc < dc0) continue;
                const tr = p26[dc]; let stop = false;
                for (let k = (dc === dc0 ? ti0 : 0); k < 13; k++) {
                  const tv = tr[k]; if (tv < 0) { stop = true; break; }
                  const ta = tv & 0x3f, tm = (tv >> 6) & 0x1f;
                  if (ta >= 40 && tm === 0x1f) { stop = true; break; }
                  if (!sub.length && ta >= 40 && tm >= 0x15 && tm <= 0x17) continue;
                  sub.push(tv);
                }
                if (stop || sub.length > 120) break;
              }
              if (sub.length) { pal.active = true; run(sub, bR, bC, itype, depth + 1); }
            } else if ((src === 2 || src === 3) && l25.obj) {
              const key = (src << 12) | (itype << 9) | N9, arr = l25.obj[key];
              if (arr && arr.length > 1) { pal.active = true; run(arr.slice(1), bR, bC, itype, depth + 1); }
            }
            continue;
          }
          hasMod = false;
          if (mode === 0x00 && otype === 0 && (data & 0x60) === 0) { pal.screen = data & 0x1f; pal.active = true; }
          else if (mode === 0x01) {
            curR = origR + (addr === 40 ? (otype === 0 ? 24 : 0) : addr - 40); curC = origC;
            if (otype === 0 && curR >= 0 && curR < 25) {
              if ((data & 0x60) === 0) { pal.rowCol[curR] = data & 0x1f; pal.active = true; }
              else if ((data & 0x60) === 0x60) { for (let rr = curR; rr < 25; rr++) pal.rowCol[rr] = data & 0x1f; pal.active = true; }
            }
          } else if (mode === 0x04) {
            curR = origR + (addr === 40 ? (otype === 0 ? 24 : 0) : addr - 40);
            curC = origC + (data < 56 ? data : 0);
          } else if (mode === 0x07) {
            curR = origR; curC = origC;
            if (otype === 0) {
              if ((data & 0x60) === 0) { pal.rowCol[0] = data & 0x1f; pal.active = true; }
              else if ((data & 0x60) === 0x60) { for (let rr = 0; rr < 25; rr++) pal.rowCol[rr] = data & 0x1f; pal.active = true; }
            }
          }
        } else {
          hasMod = false;
          const tc = origC + addr;
          if (curR < 0 || curR >= 25 || tc < 0 || tc >= 56) continue;
          curC = tc;
          const e = getE(curR, curC), isP = otype === 2 || otype === 3;
          if (otype === 2 && e.objMode === 0) e.objMode = 1;
          else if (otype === 3) e.objMode = 2;
          if (mode === 0x00 && (data & 0x60) === 0) { if (isP) objFg = data & 31; e.fg = data & 31; pal.active = true; }
          else if (mode === 0x01 && data >= 0x20) { e.mosaic = data; e.g3 = 0; e.drcs = -1; e.text = ''; pal.active = true; if (isP) { if (e.fg < 0) e.fg = objFg; if (e.bg < 0) e.bg = objBg; } }
          else if ((mode === 0x02 || mode === 0x0b) && data >= 0x20) { e.g3 = data; e.mosaic = 0; e.drcs = -1; e.text = ''; pal.active = true; if (isP) { if (e.fg < 0) e.fg = objFg; if (e.bg < 0) e.bg = objBg; } }
          else if (mode === 0x03 && (data & 0x60) === 0) { if (isP) objBg = data & 31; e.bg = data & 31; pal.active = true; }
          else if (mode === 0x07) { e.flash = data & 31; pal.active = true; }
          else if (mode === 0x09 && data >= 0x20) { e.text = cs[data - 0x20] || ' '; e.mosaic = 0; e.g3 = 0; e.drcs = -1; }
          else if (mode === 0x0c) { e.hasAttr = true; e.dh = !!(data & 1); e.box = !!(data & 2); e.conceal = !!(data & 4); e.invert = !!(data & 16); e.ul = !!(data & 32); e.dw = !!(data & 64); pal.active = true; }
          else if (mode === 0x0d) {
            const norm = (data >> 6) & 1, cidx = data & 0x3f;
            if (cidx < 48) {
              const sub = norm ? ndrcsSub : gdrcsSub;
              let dk = ((sub & 15) << 7) | (norm << 6) | cidx;
              if (sub && l25.drcs && !l25.drcs[dk] && l25.drcs[(norm << 6) | cidx]) dk = (norm << 6) | cidx;
              e.drcs = dk; e.mosaic = 0; e.g3 = 0; e.text = ''; pal.active = true;
            }
          } else if (mode === 0x0e) {
            const fp = !!(data & 1), fb = !!(data & 2), fi = !!(data & 4), er = (data >> 4) & 7;
            for (let rr = curR; rr <= Math.min(24, curR + er); rr++) {
              const ef = getE(rr, curC);
              ef.hasFont = true; ef.prop = fp; ef.bold = fb; ef.italic = fi;
              if (otype === 2 && ef.objMode === 0) ef.objMode = 1;
              else if (otype === 3) ef.objMode = 2;
            }
            pal.active = true;
          }
        }
      }
    };
    if (l25.def && l25.obj) {
      for (const dk of l25.def) {
        const arr = l25.obj[dk];
        if (arr && arr.length > 1) { pal.active = true; run(arr.slice(1), 0, 0, arr[0] || 1, 1); }
      }
    }
    const main = [];
    for (const dc of Object.keys(p26).map(Number).sort((a,b) => a - b)) main.push(...p26[dc]);
    run(main, 0, 0, 0, 0);
    return {pal, enh};
  }

  function cells(rows, cs, cs2, over, l25) {
    const {pal, enh} = parseL25(l25, cs);
    const maxC = pal.active && (pal.leftC > 0 || pal.rightC > 0) ? 56 : 40;
    const out = []; let hasFlash = false, hasBox = false, skipRow = false;
    for (let r = 0; r < 25; r++) {
      if (skipRow) { skipRow = false; continue; }
      const b = rows[r];
      const hasE = pal.active && enh[r].some(Boolean);
      if (!b && !hasE) continue;
      let fg = pal.active ? pal.fgRemap + 7 : 7;
      let bg = pal.active ? (pal.blackBgSub ? pal.rowCol[r] : pal.bgRemap) : 0;
      let mos = false, sep = false, flMode = 0, conceal = false, hold = false, box = false, ul = false, inv = false;
      let bold = false, italic = false, prop = false;
      let held = 0x20, heldSep = false, w = 1, h = 1, set = cs, prev = -1, skipCol = false, rowDH = false;
      const row = [];
      for (let c = 0; c < maxC; c++) {
        if (pal.active && (c === 40 || (pal.leftC > 0 && c === 56 - pal.leftC))) {
          fg = pal.fgRemap + 7; bg = pal.rowCol[r]; mos = sep = conceal = hold = ul = inv = bold = italic = prop = skipCol = false; flMode = 0; w = h = 1;
        }
        const ch = (b && c < 40) ? (b[c] & 0x7f) : 0x20;
        const e = pal.active ? enh[r][c] : null;
        if (ch < 0x20) {
          if (ch == 0x09) flMode = 0;
          else if (ch == 0x0c) { if (w != 1 || h != 1) held = 0x20; w = 1; h = 1; }
          else if (ch == 0x18) conceal = true; else if (ch == 0x19) sep = false; else if (ch == 0x1a) sep = true;
          else if (ch == 0x1c) bg = pal.active ? (pal.blackBgSub ? pal.rowCol[r] : pal.bgRemap) : 0;
          else if (ch == 0x1d) bg = fg; else if (ch == 0x1e) hold = true;
        }
        let cFg = fg, cBg = bg, cUl = ul, cInv = inv, cSep = sep, cFm = flMode, cCon = conceal, cBox = box, cW = w, cH = h, cBold = bold, cItalic = italic, cProp = prop;
        if (e) {
          if (e.objMode === 0) {
            if (e.fg >= 0) fg = e.fg; if (e.bg >= 0) bg = e.bg;
            if (e.flash >= 0) { flMode = e.flash & 3; if (flMode) hasFlash = true; }
            if (e.hasAttr) { w = e.dw ? 2 : 1; h = (e.dh && r < 23) ? 2 : 1; if (h === 2) rowDH = true; box = e.box; if (box) hasBox = true; conceal = e.conceal; inv = e.invert; ul = e.ul; sep = e.ul; }
            if (e.hasFont) { bold = e.bold; italic = e.italic; prop = e.prop; }
            cFg = fg; cBg = bg; cUl = ul; cInv = inv; cSep = sep; cFm = flMode; cCon = conceal; cBox = box; cW = w; cH = h; cBold = bold; cItalic = italic; cProp = prop;
          } else {
            if (e.objMode === 2) { cFg = pal.fgRemap + 7; cBg = pal.bgRemap; cUl = cInv = cSep = cCon = cBox = cBold = cItalic = cProp = false; cFm = 0; cW = cH = 1; }
            if (e.fg >= 0) cFg = e.fg; if (e.bg >= 0) cBg = e.bg;
            if (e.flash >= 0) { cFm = e.flash & 3; if (cFm) hasFlash = true; }
            if (e.hasAttr) { cW = e.dw ? 2 : 1; cH = (e.dh && r < 23) ? 2 : 1; if (cH === 2) rowDH = true; cBox = e.box; if (cBox) hasBox = true; cCon = e.conceal; cInv = e.invert; cUl = e.ul; cSep = e.ul; }
            if (e.hasFont) { cBold = e.bold; cItalic = e.italic; cProp = e.prop; }
          }
        }
        if (!skipCol) {
          const hasG = e && (e.mosaic || e.g3 || e.drcs >= 0 || e.text);
          const cell = {r, c, text: '', mosaic: 0, g3: 0, drcs: -1, sep: cSep, ul: cUl, bold: cBold, italic: cItalic, prop: cProp, fg: cInv ? cBg : cFg, bg: cInv ? cFg : cBg, flash: cFm !== 0, flMode: cFm, conceal: cCon, w: (ch < 0x20 && !hasG) ? 1 : cW, h: cH, bh: 1, box: cBox};
          if (e && e.drcs >= 0) cell.drcs = e.drcs;
          else if (e && e.mosaic) cell.mosaic = e.mosaic;
          else if (e && e.g3) cell.g3 = e.g3;
          else if (e && e.text) cell.text = e.text;
          else if (ch < 0x20) { cell.text = ' '; if (hold && mos && held != 0x20) { cell.mosaic = held; cell.sep = heldSep; cell.text = ''; } }
          else {
            const ov = c < 40 && over && over[r + ',' + c];
            if (mos && (ch & 0x20) && !ov) { cell.mosaic = ch; held = ch; heldSep = sep; }
            else cell.text = ov || set[ch - 0x20];
          }
          row.push(cell);
          if (cell.w === 2) skipCol = true;
        } else skipCol = false;
        if (c < 40 && ch < 0x20) {
          if (ch <= 7) { fg = (pal.active ? pal.fgRemap : 0) + ch; mos = false; conceal = false; held = 0x20; }
          else if (ch == 0x08) { flMode = 1; hasFlash = true; }
          else if (ch == 0x0a && prev == 0x0a) box = false;
          else if (ch == 0x0b && prev == 0x0b) { box = true; hasBox = true; }
          else if (ch >= 0x0d && ch <= 0x0f) {
            let nw = ch == 0x0d ? 1 : 2, nh = ch == 0x0e ? 1 : 2;
            if (r >= 23) nh = 1;
            if (nw != w || nh != h) held = 0x20;
            w = nw; h = nh; if (h == 2) rowDH = true;
          }
          else if (ch >= 0x10 && ch <= 0x17) { fg = (pal.active ? pal.fgRemap : 0) + (ch - 0x10); mos = true; conceal = false; }
          else if (ch == 0x1b && cs2) set = set === cs ? cs2 : cs;
          else if (ch == 0x1f) hold = false;
        }
        prev = ch;
      }
      if (rowDH) { for (const cell of row) cell.bh = 2; skipRow = true; }
      out.push(...row);
    }
    return {cells: out, hasFlash, hasBox, pal};
  }

  function render(g, rows, opts = {}) {
    CS = opts.cs || DEF;
    const {cells: cs, hasFlash, hasBox, pal} = cells(rows, CS, opts.cs2 || null, opts.over, opts.l25 || null);
    const leftC = (pal.active && !opts.tv) ? pal.leftC : 0;
    const rightC = (pal.active && !opts.tv) ? pal.rightC : 0;
    const totalC = leftC + 40 + rightC;
    const W = totalC * CW, H = 25 * CH;
    if (g.canvas && g.canvas.width !== W) g.canvas.width = W;
    const clut = pal.active ? pal.clut : COL;
    g.fillStyle = opts.tv ? TVGREY : (pal.active ? clut[pal.screen & 31] : '#000');
    g.fillRect(0, 0, W, H);
    if (pal.active && !opts.tv) {
      for (let r = 0; r < 25; r++) if (!rows[r]) { g.fillStyle = clut[pal.rowCol[r] & 31]; g.fillRect(0, r * CH, W, CH); }
    }
    const visCol = c => c < 40 ? leftC + c : (rightC > 0 && c < 40 + rightC) ? leftC + c : (leftC > 0 && c >= 56 - leftC && c < 56) ? c - (56 - leftC) : -1;
    const flashOn = opts.flashOn !== false;
    for (const cell of cs) {
      const vc = visCol(cell.c);
      if (vc < 0 || (opts.tv && !cell.box)) continue;
      const x = vc * CW, y = cell.r * CH, w = cell.w * CW, h = cell.h * CH;
      if (!(opts.tv && pal.active && (cell.bg & 31) === 8)) {
        g.fillStyle = clut[cell.bg & 31]; g.fillRect(x, y, Math.max(w, CW), Math.max(h, cell.bh * CH));
      }
      if (cell.conceal && !opts.reveal) continue;
      const fm = cell.flMode || (cell.flash ? 1 : 0);
      if (fm === 1 && !flashOn) continue;
      if (fm === 2 && flashOn) continue;
      g.fillStyle = clut[(fm === 3 && !flashOn ? (cell.fg ^ 8) : cell.fg) & 31];
      if (cell.drcs >= 0 && opts.l25 && opts.l25.drcs && opts.l25.drcs[cell.drcs]) {
        const [dm, hex] = opts.l25.drcs[cell.drcs], isN = !!(cell.drcs & 64);
        for (let yy = 0; yy < 10; yy++) for (let xx = 0; xx < 12; xx++) {
          const pv = parseInt(hex[yy * 12 + xx] || '0', 16);
          if (dm === 0) { if (!pv) continue; g.fillStyle = clut[(fm === 3 && !flashOn ? (cell.fg ^ 8) : cell.fg) & 31]; }
          else if (dm === 1) { const ci = (isN ? pal.dc4n : pal.dc4g)[pv & 3] & 31; if (opts.tv && ci === 8) continue; g.fillStyle = clut[ci]; }
          else { const ci = (isN ? pal.dc16n : pal.dc16g)[pv & 15] & 31; if (opts.tv && ci === 8) continue; g.fillStyle = clut[ci]; }
          g.fillRect(x + xx * w / 12, y + yy * h / 10, Math.ceil(w / 12), Math.ceil(h / 10));
        }
      } else if (cell.g3) {
        drawG3(g, x, y, w, h, cell.g3);
      } else if (cell.mosaic) {
        const ch = cell.mosaic, bits = [ch & 1, ch & 2, ch & 4, ch & 8, ch & 16, ch & 64], cw = w / 2, chh = h / 3;
        for (let i = 0; i < 6; i++) if (bits[i]) {
          const cx = x + (i % 2) * cw, cy = y + Math.floor(i / 2) * chh;
          if (cell.sep) g.fillRect(cx + 1, cy + 1, cw - 2, chh - 2); else g.fillRect(cx, cy, cw, Math.ceil(chh));
        }
      } else if (cell.text && cell.text != ' ') {
        g.save(); g.translate(x, y); g.scale(cell.w * CW / 12, cell.h * CH / 20);
        if (cell.italic) g.transform(1, 0, -0.15, 1, 1.5, 0);
        const runs = cell.text.length === 1 ? rounded(cell.text.codePointAt(0)) : null;
        if (runs) {
          for (const [rx, ry, rw] of runs) g.fillRect(rx, ry, cell.bold ? Math.min(12 - rx, rw + 1) : rw, 1);
        } else {
          g.font = (cell.italic ? 'italic ' : '') + (cell.bold ? '900 ' : 'bold ') + '17px ' + (cell.prop ? 'sans-serif' : '"Courier New",monospace');
          g.textBaseline = 'top'; g.fillText(cell.text, 0, 1);
        }
        g.restore();
        if (cell.ul) g.fillRect(x, y + h - 2, w, 2);
      } else if (cell.ul) {
        g.fillRect(x, y + h - 2, w, 2);
      }
    }
    // номера страниц в тексте — ссылки
    const links = [];
    for (let r = 1; r < 25; r++) {
      const b = rows[r]; if (!b) continue;
      const s = Array.from(b, x => (x & 0x7f) >= 0x20 ? String.fromCharCode(x & 0x7f) : ' ').join('');
      for (const m of s.matchAll(/(?<!\d)([1-8]\d\d)(?!\d)/g)) links.push({r, c: leftC + m.index, p: m[1]});
    }
    if (opts.cursor) {
      const {r, c} = opts.cursor;
      g.strokeStyle = '#f80'; g.lineWidth = 2; g.strokeRect((leftC + c) * CW + 1, r * CH + 1, CW - 2, CH - 2);
    }
    links.flash = hasFlash; links.box = hasBox;
    return links;
  }

  // мигание 0,75 Гц: 3/4 видно, 1/4 скрыто (как в приёмниках WST).
  // draw(flashOn) рисует страницу и возвращает результат render; animate(draw) — функция
  // «перерисовать с начала», сама запускает таймер, если на странице есть мигание.
  function animate(draw) {
    let on = true, timer = null;
    const tick = () => { on = !on; const l = draw(on); timer = l && l.flash ? setTimeout(tick, on ? 1000 : 333) : null; };
    return () => { clearTimeout(timer); on = true; const l = draw(true); timer = l && l.flash ? setTimeout(tick, 1000) : null; };
  }

  // символ с клавиатуры -> код телетекста (в наборе последней отрисованной страницы)
  function charCode(k) {
    const set = CS || DEF; const i = set.indexOf(k);
    return k.length == 1 && i >= 0 && k != '■' ? i + 0x20 : null;
  }

  // цветные кнопки FLOF: красная, зелёная, жёлтая, голубая
  const KEYS = [['#d22', 'красная'], ['#2a2', 'зелёная'], ['#cc2', 'жёлтая'], ['#2cc', 'голубая']];
  return {render, animate, charCode, CW, CH, COL, KEYS};
})();
