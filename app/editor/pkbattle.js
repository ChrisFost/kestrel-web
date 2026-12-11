// Kestrel DS/3DS editor Battle tab: Gen 5 / Gen 7 singles against the computer.
// Our own engine. Damage, crits, STAB, type chart, accuracy/evasion, stat stages, the major status
// conditions, confusion, flinch, drain/recoil/heal and multi-hit follow the Gen 5 / Gen 7 rules.
// Move and species data come from the editor's gen5data/gen7data tables. Deterministic with a seed.
(function (root) {
  'use strict';
  const STAGE_NAME = { 2: 'Attack', 3: 'Defense', 4: 'Sp. Atk', 5: 'Sp. Def', 6: 'Speed', 7: 'accuracy', 8: 'evasion' };
  const SIDX = { 2: 1, 3: 2, 4: 4, 5: 5, 6: 3 }; // pokeapi stat id -> index in [hp, atk, def, spe, spa, spd]
  const AIL = { 1: 'par', 2: 'slp', 3: 'frz', 4: 'brn', 5: 'psn', 6: 'cnf' };
  const ST_TXT = { par: 'PAR', slp: 'SLP', frz: 'FRZ', brn: 'BRN', psn: 'PSN', tox: 'TOX' };
  const LEVITATE = 26, VOLT_ABSORB = 10, WATER_ABSORB = 11, FLASH_FIRE = 18, LEFTOVERS = 234;
  const stageMul = (s) => (s >= 0 ? (2 + s) / 2 : 2 / (2 - s));
  const accMul = (s) => (s >= 0 ? (3 + s) / 3 : 3 / (3 - s));
  function rng(seed) { let s = (Math.imul(seed >>> 0, 2654435761) ^ 0x9E3779B9) >>> 0 || 1; return () => { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; return s / 4294967296; }; }

  function calc(D, gen, m) {
    const s = D.species[m.species], f = s.forms[m.form || 0] || s.forms[0], nat = D.natures[(m.nature || 0) % 25];
    return f.base.map((b, i) => {
      const iv = (gen === 7 && ((m.hyper || 0) >> i) & 1) ? 31 : m.ivs[i];
      let v = Math.floor((2 * b + iv + Math.floor(m.evs[i] / 4)) * m.level / 100);
      if (i === 0) return m.species === 292 ? 1 : v + m.level + 10;
      v += 5; if (nat.up !== nat.down) { if (i === nat.up) v = Math.floor(v * 1.1); if (i === nat.down) v = Math.floor(v * 0.9); }
      return v;
    });
  }
  function makeMon(D, gen, m, owner) {
    const s = D.species[m.species], f = s.forms[m.form || 0] || s.forms[0];
    const stats = calc(D, gen, m);
    const hp = m.hp !== undefined && m.hp > 0 ? Math.min(m.hp, stats[0]) : stats[0];
    return { species: m.species, name: m.nickname || s.name, owner, level: m.level, types: f.types.slice(), stats, maxHP: stats[0], hp,
      ability: m.ability || f.abilities[0], item: m.item || 0, moves: m.moves.filter(Boolean).map((id) => ({ id, pp: Math.max(1, (D.moves[id] || { pp: 5 }).pp) })),
      status: '', slp: 0, tox: 0, st: {}, conf: 0, flinch: false, seen: [] };
  }
  const typeEff = (D, mt, types) => types.filter((t, i) => i === 0 || t !== types[0]).reduce((a, t) => a * ((D.chart[mt - 1] || [])[t - 1] ?? 2) / 2, 1);

  class Battle {
    constructor(D, gen, teams, opts = {}) {
      this.D = D; this.gen = gen; this.r = rng(opts.seed || Date.now()); this.log = []; this.over = -1; this.turn = 0;
      this.names = opts.names || ['You', 'Foe'];
      this.side = teams.map((t, i) => ({ team: t.map((m) => makeMon(D, gen, m, this.names[i])), act: 0 }));
      this.side.forEach((sd) => { sd.act = Math.max(0, sd.team.findIndex((m) => m.hp > 0)); });
      this.say(`${this.names[1]} sent out ${this.mon(1).name}! Go, ${this.mon(0).name}!`, 'lt');
    }
    mon(i) { return this.side[i].team[this.side[i].act]; }
    say(t, c) { this.log.push({ t, c: c || '' }); }
    who(m) { return `${m.owner}'s ${m.name}`; }
    speed(m) { let v = m.stats[3] * stageMul(m.st[6] || 0); if (m.status === 'par') v = this.gen >= 7 ? v / 2 : v / 4; return v; }
    stat(m, id, crit) {
      let s = m.st[id] || 0;
      if (crit) s = (id === 2 || id === 4) ? Math.max(0, s) : Math.min(0, s);
      return Math.floor(m.stats[SIDX[id]] * stageMul(s));
    }
    // a: {kind:'move', i} or {kind:'switch', to}
    play(a0, a1) {
      if (this.over >= 0) return;
      this.turn++; this.say(`Turn ${this.turn}`, 'lt');
      const acts = [a0, a1];
      [0, 1].forEach((i) => { if (acts[i].kind === 'switch') this.doSwitch(i, acts[i].to); });
      const order = [0, 1].filter((i) => acts[i].kind === 'move');
      const prio = (i) => (this.D.moves[this.mon(i).moves[acts[i].i]?.id] || {}).prio || 0;
      order.sort((x, y) => (prio(y) - prio(x)) || (this.speed(this.mon(y)) - this.speed(this.mon(x))) || (this.r() < 0.5 ? -1 : 1));
      for (const i of order) {
        const me = this.mon(i), foe = this.mon(1 - i);
        if (me.hp <= 0 || this.over >= 0) continue;
        if (foe.hp <= 0) continue;
        this.useMove(i, acts[i].i);
        if (this.checkFaint()) break;
      }
      [0, 1].forEach((i) => { const m = this.mon(i); m.flinch = false; if (m.hp > 0 && this.over < 0) this.endTurn(m); });
      this.checkFaint();
    }
    doSwitch(i, to) {
      const sd = this.side[i]; const old = this.mon(i);
      old.st = {}; old.conf = 0; if (old.status === 'tox') old.tox = 1;
      sd.act = to; this.say(`${this.names[i]} sent out ${this.mon(i).name}!`, 'lt');
    }
    endTurn(m) {
      const D = this.D;
      if (m.status === 'brn') this.dmg(m, Math.max(1, Math.floor(m.maxHP / (this.gen >= 7 ? 16 : 8))), `${this.who(m)} is hurt by its burn!`);
      if (m.status === 'psn') this.dmg(m, Math.max(1, Math.floor(m.maxHP / 8)), `${this.who(m)} is hurt by poison!`);
      if (m.status === 'tox') { m.tox++; this.dmg(m, Math.max(1, Math.floor(m.maxHP * (m.tox - 1) / 16)), `${this.who(m)} is hurt by poison!`); }
      if (m.hp > 0 && m.item === LEFTOVERS && m.hp < m.maxHP) { m.hp = Math.min(m.maxHP, m.hp + Math.max(1, Math.floor(m.maxHP / 16))); this.say(`${this.who(m)} restored a little HP with its Leftovers!`); }
    }
    dmg(m, n, txt) { m.hp = Math.max(0, m.hp - n); if (txt) this.say(txt); }
    checkFaint() {
      let any = false;
      [0, 1].forEach((i) => { const m = this.mon(i); if (m.hp <= 0 && !m.fainted) { m.fainted = true; any = true; this.say(`${this.who(m)} fainted!`, 'faint'); } });
      [0, 1].forEach((i) => { if (this.side[i].team.every((m) => m.hp <= 0) && this.over < 0) { this.over = 1 - i; this.say(`${this.names[1 - i]} won the battle!`, 'win'); } });
      return any;
    }
    needSwitch(i) { return this.over < 0 && this.mon(i).hp <= 0; }
    canAct(m) {
      if (m.status === 'slp') { if (--m.slp <= 0) { m.status = ''; this.say(`${this.who(m)} woke up!`); } else { this.say(`${this.who(m)} is fast asleep.`); return false; } }
      if (m.status === 'frz') { if (this.r() < 0.2) { m.status = ''; this.say(`${this.who(m)} thawed out!`); } else { this.say(`${this.who(m)} is frozen solid!`); return false; } }
      if (m.flinch) { this.say(`${this.who(m)} flinched and couldn't move!`); return false; }
      if (m.conf > 0) {
        if (--m.conf === 0) this.say(`${this.who(m)} snapped out of its confusion!`);
        else { this.say(`${this.who(m)} is confused!`); if (this.r() < (this.gen >= 7 ? 1 / 3 : 0.5)) {
          const d = Math.floor(Math.floor(Math.floor(2 * m.level / 5 + 2) * 40 * this.stat(m, 2) / this.stat(m, 3)) / 50) + 2;
          this.dmg(m, d, 'It hurt itself in its confusion!'); return false; } }
      }
      if (m.status === 'par' && this.r() < 0.25) { this.say(`${this.who(m)} is paralyzed! It can't move!`); return false; }
      return true;
    }
    applyAil(t, ail, mv) {
      const D = this.D;
      if (ail === 'cnf') { if (!t.conf) { t.conf = 2 + Math.floor(this.r() * 4); this.say(`${this.who(t)} became confused!`); return true; } return false; }
      if (t.status) return false;
      const ty = t.types;
      if ((ail === 'brn' && ty.includes(10)) || (ail === 'frz' && ty.includes(15)) || (ail === 'psn' && (ty.includes(4) || ty.includes(9))) || (ail === 'par' && this.gen >= 6 && ty.includes(13))) return false;
      if (ail === 'psn' && mv === 92) { t.status = 'tox'; t.tox = 1; this.say(`${this.who(t)} was badly poisoned!`); return true; }
      t.status = ail; if (ail === 'slp') t.slp = 1 + Math.floor(this.r() * 3);
      this.say(`${this.who(t)} ${{ par: 'is paralyzed! It may be unable to move!', slp: 'fell asleep!', frz: 'was frozen solid!', brn: 'was burned!', psn: 'was poisoned!' }[ail]}`);
      return true;
    }
    stages(t, list, chance) {
      for (const [id, n] of list) {
        if (chance && this.r() * 100 >= chance) return;
        const cur = t.st[id] || 0, nv = Math.max(-6, Math.min(6, cur + n));
        if (nv === cur) { this.say(`${this.who(t)}'s ${STAGE_NAME[id]} won't go any ${n > 0 ? 'higher' : 'lower'}!`); continue; }
        t.st[id] = nv; this.say(`${this.who(t)}'s ${STAGE_NAME[id]} ${n > 0 ? 'rose' : 'fell'}${Math.abs(n) > 1 ? ' sharply' : ''}!`);
      }
    }
    useMove(i, k) {
      const D = this.D, me = this.mon(i), foe = this.mon(1 - i);
      const slot = me.moves[k] || me.moves[0];
      const struggle = !slot || me.moves.every((x) => x.pp <= 0);
      const id = struggle ? 165 : slot.id, mv = D.moves[id] || { name: '?', power: 0, cls: 1, type: 1 };
      if (!this.canAct(me)) return;
      if (!struggle) slot.pp--;
      if (i === 1 && !me.seen.includes(id)) me.seen.push(id);
      this.say(`${this.who(me)} used ${mv.name}!`, 'use');
      const self = mv.tgt === 7 || mv.tgt === 4 || mv.tgt === 13;
      const tgt = self ? me : foe;
      if (!self && mv.acc && mv.cat !== 9) {
        const a = mv.acc * accMul((me.st[7] || 0) - (foe.st[8] || 0));
        if (this.r() * 100 >= a) { this.say(`${this.who(me)}'s attack missed!`); return; }
      }
      if (mv.cls === 1) {
        if (!self && typeEff(D, mv.type, foe.types) === 0 && (mv.ail || mv.cat === 1)) { this.say(`It doesn't affect ${this.who(foe)}...`); return; }
        let did = false;
        if (mv.ail && AIL[mv.ail]) did = this.applyAil(tgt, AIL[mv.ail], id) || did;
        if (mv.st) { this.stages(mv.cat === 2 && !self ? foe : tgt, mv.st); did = true; }
        if (mv.heal) { const h = Math.floor(me.maxHP * mv.heal / 100); if (me.hp < me.maxHP) { me.hp = Math.min(me.maxHP, me.hp + h); this.say(`${this.who(me)} regained health!`); } else this.say(`${this.who(me)}'s HP is full!`); did = true; }
        if (!did) this.say('But it failed!');
        return;
      }
      if (mv.cat === 9) { // one-hit KO
        if (foe.level > me.level || this.r() * 100 >= 30 + me.level - foe.level || typeEff(D, mv.type, foe.types) === 0) { this.say(`${this.who(me)}'s attack missed!`); return; }
        foe.hp = 0; this.say("It's a one-hit KO!"); return;
      }
      const eff = typeEff(D, mv.type, foe.types);
      if (eff === 0 || (mv.type === 5 && foe.ability === LEVITATE) || (mv.type === 13 && foe.ability === VOLT_ABSORB) || (mv.type === 11 && foe.ability === WATER_ABSORB) || (mv.type === 10 && foe.ability === FLASH_FIRE)) {
        this.say(`It doesn't affect ${this.who(foe)}...`); return;
      }
      const hits = mv.hmin ? (mv.hmin === mv.hmax ? mv.hmin : (mv.hmin === 2 && mv.hmax === 5 ? [2, 2, 3, 3, 4, 5][Math.floor(this.r() * 6)] : mv.hmin + Math.floor(this.r() * (mv.hmax - mv.hmin + 1)))) : 1;
      let total = 0, n = 0;
      for (; n < hits && foe.hp > 0; n++) {
        const cs = Math.min(3, mv.crit || 0), crit = this.r() < (this.gen >= 7 ? [1 / 24, 1 / 8, 1 / 2, 1] : [1 / 16, 1 / 8, 1 / 4, 1 / 3])[cs];
        const phys = mv.cls === 2;
        const A = this.stat(me, phys ? 2 : 4, crit), Dd = this.stat(foe, phys ? 3 : 5, crit);
        const power = struggle ? 50 : mv.power || 40;
        let d = Math.floor(Math.floor(Math.floor(2 * me.level / 5 + 2) * power * A / Math.max(1, Dd)) / 50) + 2;
        if (crit) d = Math.floor(d * (this.gen >= 6 ? 1.5 : 2));
        d = Math.floor(d * (85 + Math.floor(this.r() * 16)) / 100);
        if (me.types.includes(mv.type) && !struggle) d = Math.floor(d * 1.5);
        if (!struggle) d = Math.floor(d * eff);
        if (phys && me.status === 'brn') d = Math.floor(d / 2);
        d = Math.max(1, d);
        const dealt = Math.min(d, foe.hp); foe.hp -= dealt; total += dealt;
        if (crit) this.say('A critical hit!');
      }
      if (hits > 1) this.say(`Hit ${n} time(s)!`);
      if (!struggle && eff > 1) this.say("It's super effective!"); else if (!struggle && eff < 1) this.say("It's not very effective...");
      if (struggle) this.dmg(me, Math.max(1, Math.floor(me.maxHP / 4)), `${this.who(me)} is damaged by recoil!`);
      else if (mv.drain > 0) { const h = Math.max(1, Math.floor(total * mv.drain / 100)); me.hp = Math.min(me.maxHP, me.hp + h); this.say(`${this.who(foe)} had its energy drained!`); }
      else if (mv.drain < 0) this.dmg(me, Math.max(1, Math.floor(total * -mv.drain / 100)), `${this.who(me)} is damaged by recoil!`);
      if (foe.hp > 0) {
        if (mv.ail && AIL[mv.ail] && this.r() * 100 < (mv.ailc || 100)) this.applyAil(foe, AIL[mv.ail], id);
        if (mv.flinch && this.r() * 100 < mv.flinch) foe.flinch = true;
        if (mv.st && mv.cat === 6) this.stages(foe, mv.st, mv.statc);
      }
      if (mv.st && mv.cat === 7) this.stages(me, mv.st, mv.statc);
    }
  }

  // ---- computer player -------------------------------------------------------------------------------
  function expected(b, i, k) {
    const D = b.D, me = b.mon(i), foe = b.mon(1 - i), mv = D.moves[me.moves[k].id];
    if (!mv || me.moves[k].pp <= 0) return -1;
    if (mv.cls === 1) {
      if (mv.ail && !foe.status && AIL[mv.ail] !== 'cnf' && typeEff(D, mv.type, foe.types) > 0) return 0.25 + (foe.hp / foe.maxHP) * 0.15;
      if (mv.st && mv.tgt === 7) return (me.hp / me.maxHP > 0.7 && (me.st[mv.st[0][0]] || 0) < 2) ? 0.2 : 0.02;
      if (mv.heal) return me.hp / me.maxHP < 0.4 ? 0.5 : 0;
      return 0.05;
    }
    const eff = typeEff(D, mv.type, foe.types);
    const phys = mv.cls === 2, A = b.stat(me, phys ? 2 : 4), Dd = b.stat(foe, phys ? 3 : 5);
    let d = (Math.floor(Math.floor(2 * me.level / 5 + 2) * (mv.power || 40) * A / Math.max(1, Dd)) / 50 + 2) * 0.925 * eff * (me.types.includes(mv.type) ? 1.5 : 1) * ((mv.acc || 100) / 100);
    if (mv.hmin) d *= (mv.hmin + mv.hmax) / 2;
    return Math.min(1.2, d / Math.max(1, foe.hp));
  }
  function aiMove(b, i) {
    const me = b.mon(i); let best = 0, bv = -2;
    me.moves.forEach((_, k) => { const v = expected(b, i, k) + b.r() * 0.08; if (v > bv) { bv = v; best = k; } });
    return { kind: 'move', i: best };
  }
  function aiSwitch(b, i) {
    const sd = b.side[i], foe = b.mon(1 - i); let best = -1, bv = -1e9;
    sd.team.forEach((m, k) => { if (m.hp <= 0) return;
      const off = Math.max(...m.moves.map((x) => { const mv = b.D.moves[x.id]; return mv && mv.cls !== 1 ? typeEff(b.D, mv.type, foe.types) * (m.types.includes(mv.type) ? 1.5 : 1) : 0; }), 0);
      const def = Math.max(...foe.types.map((t) => typeEff(b.D, t, m.types)));
      const v = off - def + m.hp / m.maxHP; if (v > bv) { bv = v; best = k; } });
    return best;
  }

  // a random foe team near the player's levels, with the moves the species knows by that level in this game
  function randomTeam(D, gen, size, level, r) {
    const ids = Object.keys(D.species).map(Number).filter((id) => D.learn[id] && D.learn[id].length);
    const out = [];
    while (out.length < size) {
      const id = ids[Math.floor(r() * ids.length)], s = D.species[id], f = s.forms[0];
      const bst = f.base.reduce((a, b) => a + b, 0);
      if (bst > 600 || bst < 250 + level * 2.5) continue;
      if (out.some((m) => m.species === id)) continue;
      const known = []; for (const [lv, mv] of D.learn[id]) if (lv <= level && !known.includes(mv)) known.push(mv);
      const dmg = known.filter((m) => D.moves[m] && D.moves[m].cls !== 1);
      if (!dmg.length) continue;
      let moves = known.slice(-4); if (!moves.some((m) => D.moves[m].cls !== 1)) moves[0] = dmg[dmg.length - 1];
      const nature = Math.floor(r() * 25);
      out.push({ species: id, form: 0, nickname: s.name, level, nature, ability: f.abilities[Math.floor(r() * 2)] || f.abilities[0],
        ivs: [0, 0, 0, 0, 0, 0].map(() => Math.floor(r() * 32)), evs: [0, 0, 0, 0, 0, 0], moves, item: 0 });
    }
    return out;
  }

  // ---- UI ----------------------------------------------------------------------------------------------
  const esc = (s) => String(s ?? '').replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
  const TYCOL = { 1: '#a8a878', 2: '#c03028', 3: '#a890f0', 4: '#a040a0', 5: '#e0c068', 6: '#b8a038', 7: '#a8b820', 8: '#705898', 9: '#b8b8d0', 10: '#f08030', 11: '#6890f0', 12: '#78c850', 13: '#f8d030', 14: '#f85888', 15: '#98d8d8', 16: '#7038f8', 17: '#705848', 18: '#ee99ac' };
  let B = null, CFG = { lvl: 0 }, ctx = null;
  function hpcol(f) { return f > 0.5 ? '#4cd17a' : f > 0.2 ? '#ffcc66' : '#ff6b6b'; }
  function tyb(D, t) { return `<span class="ty" style="background:${TYCOL[t]}">${esc(D.types[t])}</span>`; }
  function types(D, m) { return m.types.filter((t, i) => i === 0 || t !== m.types[0]).map((t) => tyb(D, t)).join(''); }
  function stg(m) { return Object.entries(m.st).filter(([, v]) => v).map(([k, v]) => `${STAGE_NAME[k]} ${v > 0 ? '+' : ''}${v}`).join(', '); }
  function render(M, D, S, gen) {
    if (ctx && (ctx.S !== S || ctx.gen !== gen)) B = null; // another save was loaded
    ctx = { M, D, S, gen };
    if (!B) {
      const team = (S.party || []).filter(Boolean).filter((m) => !m.egg);
      const avg = team.length ? Math.round(team.reduce((a, m) => a + m.level, 0) / team.length) : 50;
      M.innerHTML = `<div class="panel bt"><h3 style="margin-top:0">Battle the computer</h3>
        <p class="dim">Your party (${team.length}) against a random team of the same size. Uses this game's rules (${gen === 7 ? 'Gen 7' : 'Gen 5'}) and nothing here changes your save.</p>
        <div class="row"><label class="f">Foe level <select id="bt-lv">${[-10, -5, 0, 5, 10].map((d) => `<option value="${d}" ${d === CFG.lvl ? 'selected' : ''}>${Math.max(1, Math.min(100, avg + d))}${d ? ` (${d > 0 ? '+' : ''}${d})` : ' (same as yours)'}</option>`).join('')}</select></label>
        <label class="row"><input type="checkbox" id="bt-heal" checked> Start at full HP</label>
        <button class="primary" id="bt-go" ${team.length ? '' : 'disabled'}>Start battle</button></div></div>`;
      M.querySelector('#bt-go').onclick = () => {
        CFG.lvl = +M.querySelector('#bt-lv').value; const heal = M.querySelector('#bt-heal').checked;
        const r = rng(Date.now()); const lv = Math.max(1, Math.min(100, avg + CFG.lvl));
        const mine = team.map((m) => Object.assign({}, m, heal ? { hp: undefined } : {}));
        B = new Battle(D, gen, [mine, randomTeam(D, gen, team.length, lv, r)], { names: [S.trainer.name || 'You', 'Computer'] });
        render(M, D, S, gen);
      };
      return;
    }
    const me = B.mon(0), foe = B.mon(1);
    let h = `<div class="bt"><div class="card"><b>${esc(foe.name)}</b> <span class="dim">Lv ${foe.level}</span> ${types(D, foe)} ${foe.status ? `<span class="warn">${ST_TXT[foe.status]}</span>` : ''}${foe.conf ? ' <span class="warn">confused</span>' : ''}
      <div class="hpbar"><div style="width:${100 * foe.hp / foe.maxHP}%;background:${hpcol(foe.hp / foe.maxHP)}"></div></div><span class="dim">${Math.ceil(100 * foe.hp / foe.maxHP)}% HP · ${B.side[1].team.filter((m) => m.hp > 0).length} left${stg(foe) ? ' · ' + stg(foe) : ''}${foe.seen.length ? ' · seen: ' + foe.seen.map((x) => esc(D.moves[x].name)).join(', ') : ''}</span></div>
      <div class="card"><b>${esc(me.name)}</b> <span class="dim">Lv ${me.level}</span> ${types(D, me)} ${me.status ? `<span class="warn">${ST_TXT[me.status]}</span>` : ''}${me.conf ? ' <span class="warn">confused</span>' : ''}
      <div class="hpbar"><div style="width:${100 * me.hp / me.maxHP}%;background:${hpcol(me.hp / me.maxHP)}"></div></div><span class="dim">${me.hp}/${me.maxHP} HP · Atk ${me.stats[1]} Def ${me.stats[2]} SpA ${me.stats[4]} SpD ${me.stats[5]} Spe ${me.stats[3]}${stg(me) ? ' · ' + stg(me) : ''}</span></div>`;
    if (B.over >= 0) h += `<p class="${B.over === 0 ? 'ok' : 'bad'}"><b>${B.over === 0 ? 'You won!' : 'You lost.'}</b></p><button class="primary" id="bt-new">New battle</button>`;
    else if (B.needSwitch(0)) h += '<p>Choose your next Pokémon:</p>' + switchGrid(D);
    else {
      h += '<div class="mvgrid">' + me.moves.map((x, k) => {
        const mv = D.moves[x.id]; const e = typeEff(D, mv.type, foe.types);
        const col = mv.cls === 1 ? '#ffcc66' : e === 0 ? '#ff6b6b' : e > 1 ? '#4cd17a' : e < 1 ? '#ff9f43' : '#9aa1b8';
        const badge = ['', 'STATUS', 'PHYS', 'SPEC'][mv.cls];
        return `<button class="mvb" data-k="${k}" style="border-color:${col}" ${x.pp <= 0 ? 'disabled' : ''}><span>${esc(mv.name)} <span class="ty" style="background:${TYCOL[mv.type]}">${esc(D.types[mv.type])}</span><span class="badge" style="border:1px solid ${col};color:${col}">${badge}</span></span><small>Power ${mv.power || '-'} · Acc ${mv.acc || '-'} · PP ${x.pp}${mv.cls !== 1 ? ` · x${e}` : ''}</small></button>`;
      }).join('') + '</div><p class="dim">Switch:</p>' + switchGrid(D) + '<div class="row"><button id="bt-quit">Forfeit</button></div>';
    }
    h += `<div class="blog" id="bt-log">${B.log.slice(-80).map((l) => `<div class="${l.c}">${esc(l.t)}</div>`).join('')}</div></div>`;
    M.innerHTML = h;
    const lg = M.querySelector('#bt-log'); lg.scrollTop = lg.scrollHeight;
    M.querySelectorAll('.mvb').forEach((b) => b.onclick = () => act({ kind: 'move', i: +b.dataset.k }));
    M.querySelectorAll('.swb').forEach((b) => b.onclick = () => {
      const to = +b.dataset.k;
      if (B.needSwitch(0)) { B.doSwitch(0, to); if (B.needSwitch(1)) B.doSwitch(1, aiSwitch(B, 1)); render(M, D, S, gen); }
      else act({ kind: 'switch', to });
    });
    const nb = M.querySelector('#bt-new'); if (nb) nb.onclick = () => { B = null; render(M, D, S, gen); };
    const q = M.querySelector('#bt-quit'); if (q) q.onclick = () => { B = null; render(M, D, S, gen); };
  }
  function switchGrid(D) {
    return '<div class="mvgrid">' + B.side[0].team.map((m, k) => (k === B.side[0].act || m.hp <= 0) ? '' :
      `<button class="swb mvb" data-k="${k}"><span>${esc(m.name)} <span class="dim">Lv ${m.level}</span></span><small>${m.hp}/${m.maxHP} HP ${m.status ? ST_TXT[m.status] : ''} · ${m.moves.map((x) => esc(D.moves[x.id].name)).join(', ')}</small></button>`).join('') + '</div>';
  }
  function act(a) {
    B.play(a, aiMove(B, 1));
    if (B.needSwitch(1)) { const k = aiSwitch(B, 1); if (k >= 0) B.doSwitch(1, k); }
    render(ctx.M, ctx.D, ctx.S, ctx.gen);
  }

  const api = { Battle, randomTeam, typeEff, render, aiMove, aiSwitch, rng };
  if (typeof module !== 'undefined') module.exports = api; else root.PKBattle = api;
})(typeof window !== 'undefined' ? window : globalThis);
