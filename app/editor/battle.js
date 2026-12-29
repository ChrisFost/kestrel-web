// Kestrel battle tab (inside the Pokémon editor): rule sets, team building, and the battle screen.
// Opponents: the computer, a second player on the same device (side by side), or a friend over the link relay (room code).
'use strict';
const KBUI = (() => {
  const RELAY = (() => { try { return (window.parent !== window && window.parent.KESTREL_RELAY) || window.KESTREL_RELAY; } catch (e) { return ''; } })() || 'wss://kestrel-relay.chrisfost-kestrel.workers.dev';
  const FORMATS = [
    { id: 'anything', name: 'Anything Goes', desc: 'Singles. Any team, any level, legends welcome.' },
    { id: 'onelegend', name: 'One legendary max', desc: 'Singles. At most one legendary or mythical (pack or Gen 1: Articuno, Zapdos, Moltres, Mewtwo, Mew).', maxLegends: 1 },
    { id: 'nfe', name: 'Basic / NFE only', desc: 'Singles. Only Pokémon that can still evolve (basic or middle stage).', stage: 'nfe' },
    { id: 'lc', name: 'Little Cup', desc: 'Singles at level 5. Only first-stage Pokémon that can evolve. One of each species.', stage: 'lc', level: 5, speciesClause: true },
    { id: 'doubles', name: 'Doubles', desc: 'Two Pokémon out at a time. Earthquake, Surf and Explosion hit everyone nearby (your partner too); Rock Slide and Blizzard hit both foes.', doubles: true, min: 2 },
    { id: 'vgc', name: 'VGC-style', desc: 'Doubles at level 50. Bring up to 6, pick 4 at team preview. One of each species, at most one box legend (like Lugia or Mewtwo), no mythicals.', doubles: true, level: 50, pick: 4, speciesClause: true, maxRestricted: 1, noMythical: true, min: 4 },
  ];
  const fmtById = (id) => FORMATS.find((f) => f.id === id) || FORMATS[0];
  const N = (s) => String(s).toUpperCase().replace(/[^A-Z0-9]/g, '');
  // Gen 1 evolution stages (as in Red/Blue): first stage that can evolve, and middle stage
  const LC = new Set('BULBASAUR CHARMANDER SQUIRTLE CATERPIE WEEDLE PIDGEY RATTATA SPEAROW EKANS PIKACHU SANDSHREW NIDORANF NIDORANM CLEFAIRY VULPIX JIGGLYPUFF ZUBAT ODDISH PARAS VENONAT DIGLETT MEOWTH PSYDUCK MANKEY GROWLITHE POLIWAG ABRA MACHOP BELLSPROUT TENTACOOL GEODUDE PONYTA SLOWPOKE MAGNEMITE DODUO SEEL GRIMER SHELLDER GASTLY DROWZEE KRABBY VOLTORB EXEGGCUTE CUBONE KOFFING RHYHORN HORSEA GOLDEEN STARYU MAGIKARP EEVEE OMANYTE KABUTO DRATINI'.split(' '));
  const MID = new Set('IVYSAUR CHARMELEON WARTORTLE METAPOD KAKUNA PIDGEOTTO NIDORINA NIDORINO GLOOM POLIWHIRL KADABRA MACHOKE WEEPINBELL GRAVELER HAUNTER DRAGONAIR'.split(' '));
  const GEN1_LEGEND = { ARTICUNO: 'sub', ZAPDOS: 'sub', MOLTRES: 'sub', MEWTWO: 'restricted', MEW: 'mythical' };
  const KEYS = ['hp', 'atk', 'def', 'spd', 'spc'];
  const esc = (s) => String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  const cap = (s) => String(s).charAt(0) + String(s).slice(1).toLowerCase();
  const TYPE_COLOR = { NORMAL: '#a8a878', FIGHTING: '#c03028', FLYING: '#a890f0', POISON: '#a040a0', GROUND: '#e0c068', ROCK: '#b8a038', BUG: '#a8b820', GHOST: '#705898',
    FIRE: '#f08030', WATER: '#6890f0', GRASS: '#78c850', ELECTRIC: '#f8d030', PSYCHIC: '#f85888', ICE: '#98d8d8', DRAGON: '#7038f8', TRI: '#9aa1b8' };

  let D = null, S = null, ST = null; // ST: tab state
  const defaults = () => ({ screen: 'setup', format: 'anything', opp: 'ai-normal', src: 'party', src2: 'random', size: 6, hack: false, picked: [], picked2: [], code: '', code2: '', room: '', msg: '' });

  // ---------- teams ----------
  function calcFromBase(base, lv, dv, se) {
    const hpdv = ((dv.atk & 1) << 3) | ((dv.def & 1) << 2) | ((dv.spd & 1) << 1) | (dv.spc & 1);
    const dvs = [hpdv, dv.atk, dv.def, dv.spd, dv.spc];
    const o = {}; KEYS.forEach((k, i) => { o[k] = Math.min(999, Math.floor(((base[i] + dvs[i]) * 2 + Math.floor(Math.min(255, Math.ceil(Math.sqrt(se[k] || 0))) / 4)) * lv / 100) + (i === 0 ? lv + 10 : 5)); });
    return o;
  }
  function stageOf(name, L) {
    if (L) return L.evolves ? 'lc' : 'final';
    const n = N(name); return LC.has(n) ? 'lc' : MID.has(n) ? 'mid' : 'final';
  }
  function moveInfo(id, ups) {
    const d = D.moves[id]; if (!d) return null;
    return { name: d.name, type: d.type.replace('_TYPE', ''), power: d.power, acc: d.acc || 100, pp: Gen1Save.maxPP(D, id, ups || 0) || d.pp };
  }
  // save mon -> battle mon
  function fromSave(m, hack) {
    const L = Gen1Save.legendOf(m), sp = D.species[m.species];
    if (!sp) return null;
    const base = L ? L.gen1_base : sp.stats;
    const typeIds = L ? L.gen1_type_ids : (m.types && m.types.length === 2 ? m.types : sp.types); // the Pokémon's own types, as the game set them
    const name = L ? L.name : sp.name;
    const bm = { name: m.nick || name, species: name, dex: L ? L.natdex : sp.dex, level: m.level, types: typeIds.map((t) => (D.types[t] || 'NORMAL')),
      base, dvs: m.dvs, statexp: m.statexp, baseSpd: base[3],
      moves: m.moves.map((id, i) => id ? moveInfo(id, (m.ppups || [])[i]) : null).filter(Boolean),
      legend: L ? L.class : (GEN1_LEGEND[N(name)] || null), stage: stageOf(name, L), pack: !!L, hack: !!hack, spriteDex: sp.dex };
    bm.stats = (hack && m.stats) ? Object.fromEntries(KEYS.map((k, i) => [k, m.stats[i]])) : calcFromBase(base, m.level, m.dvs, m.statexp);
    return bm;
  }
  function atLevel(bm, lv) { if (!lv || bm.level === lv) return bm; return { ...bm, level: lv, stats: calcFromBase(bm.base, lv, bm.dvs, bm.statexp) }; }
  function saveMons() { // all of the player's own Pokémon: party then boxes
    const out = []; S.party.forEach((m, i) => out.push({ m, where: 'Party', i }));
    S.boxes.forEach((b, bi) => b.forEach((m, i) => out.push({ m, where: 'Box ' + (bi + 1), i })));
    return out;
  }
  const GOOD_STATUS = ['THUNDER WAVE', 'SWORDS DANCE', 'REST', 'RECOVER', 'AMNESIA', 'HYPNOSIS', 'TOXIC', 'REFLECT', 'SLEEP POWDER', 'AGILITY', 'SUBSTITUTE', 'SOFTBOILED', 'LEECH SEED', 'STUN SPORE', 'GLARE'];
  const COVER = ['EARTHQUAKE', 'ICE BEAM', 'THUNDERBOLT', 'BODY SLAM', 'PSYCHIC', 'ROCK SLIDE', 'SURF', 'BLIZZARD', 'FLAMETHROWER', 'DRILL PECK', 'SUBMISSION', 'HYPER BEAM', 'SLUDGE', 'MEGA DRAIN', 'DOUBLE-EDGE', 'SEISMIC TOSS'];
  // Random sets: varied picks, weighted toward the Pokémon's better attacking stat, and a stat booster that
  // matches what most of its attacks use (Attack boosters for a physical set, Special boosters for a special one).
  const BOOST_PHYS = ['SWORDS DANCE', 'SHARPEN', 'MEDITATE', 'BIDE'], BOOST_SPEC = ['AMNESIA', 'GROWTH', 'MEDITATE'];
  const STATUS_ANY = ['THUNDER WAVE', 'REST', 'RECOVER', 'HYPNOSIS', 'TOXIC', 'REFLECT', 'LIGHT SCREEN', 'SLEEP POWDER', 'AGILITY', 'SUBSTITUTE', 'SOFTBOILED', 'LEECH SEED', 'STUN SPORE', 'GLARE', 'CONFUSE RAY', 'WITHDRAW', 'LOVELY KISS', 'SPORE', 'SING'];
  const NO_RANDOM = ['SELFDESTRUCT', 'EXPLOSION', 'DREAM EATER', 'STRUGGLE', 'FISSURE', 'HORN DRILL', 'GUILLOTINE', 'SKY ATTACK'];
  // Kestrel Blue and Merlin Blue: every move is physical or special on its own. PureBlue and the original games: by type.
  const splitGame = () => { if (D && D.special) { KBattle.setSpecial(D.special.map((id) => (D.moves[id] || {}).name)); return true; } return !(D && /^(PureBlue|Pokemon )/.test(D.game || '')); };
  const pureGame = () => !(D && /^(Merlin Blue|Pokemon )/.test(D.game || ''));
  function pickMoves(sp, types, rng, byName) {
    const split = splitGame();
    const cat = (id) => KBattle.catFor({ ...D.moves[id], type: D.moves[id].type.replace('_TYPE', '') }, split);
    const st = sp.stats || [50, 50, 50, 50, 50], lean = st[1] > st[4] * 1.15 ? 'physical' : st[4] > st[1] * 1.15 ? 'special' : '';
    const all = Object.entries(D.moves).map(([id, m]) => [+id, m]).filter(([, m]) => m.name && !NO_RANDOM.includes(m.name));
    const attacks = all.filter(([, m]) => m.power >= 40);
    const weight = (id, m) => { let w = Math.pow(m.power / 60, 1.5); if (lean && cat(id) === lean) w *= 2.5; else if (lean) w *= 0.5; if ((m.acc || 100) < 80) w *= 0.6; return w; };
    const pick = (list) => { const tot = list.reduce((a, [id, m]) => a + weight(id, m), 0); let r = rng.next() * tot; for (const [id, m] of list) { r -= weight(id, m); if (r <= 0) return id; } return list.length ? list[list.length - 1][0] : 0; };
    const moves = [], add = (id) => { if (id && !moves.includes(id) && moves.length < 4) moves.push(id); };
    // 1-2 same-type attacks (one per type for dual types)
    for (const t of [...new Set(types)]) add(pick(attacks.filter(([id, m]) => m.type.replace('_TYPE', '') === t && !moves.includes(id))));
    // coverage: attacks of other types (sometimes two)
    const cover = () => pick(attacks.filter(([id, m]) => !types.includes(m.type.replace('_TYPE', '')) && !moves.includes(id) && !moves.some((x) => D.moves[x].type === m.type)));
    while (moves.length < 3) { const id = cover(); if (!id) break; add(id); }
    // last slot: a matching booster, a status move, or one more attack
    const used = moves.filter((id) => cat(id) !== 'status').map(cat), phys = used.filter((c) => c === 'physical').length, spec = used.length - phys;
    const boostList = (phys > spec ? BOOST_PHYS : spec > phys ? BOOST_SPEC : []).map((n) => byName[n]).filter(Boolean);
    const statusList = STATUS_ANY.map((n) => byName[n]).filter(Boolean);
    const r = rng.next();
    if (r < 0.35 && boostList.length) add(boostList[rng.int(boostList.length)]);
    else if (r < 0.75 && statusList.length) add(statusList[rng.int(statusList.length)]);
    while (moves.length < 4) { const id = cover() || pick(attacks.filter(([id]) => !moves.includes(id))); if (!id) break; add(id); }
    return moves;
  }
  function randomTeam(fmt, size, rng) {
    const lv = fmt.level || 50, dv = { atk: 15, def: 15, spd: 15, spc: 15 }, se = { hp: 65535, atk: 65535, def: 65535, spd: 65535, spc: 65535 };
    const mvByName = {}; Object.entries(D.moves).forEach(([id, m]) => { mvByName[m.name] = +id; });
    const pool = [];
    Object.entries(D.species).forEach(([id, s]) => { if (/MISSINGNO/.test(s.name) || s.dex < 1 || s.dex > 151) return; pool.push({ id: +id, s, L: null }); });
    Gen1Save.Pack.list.forEach((L) => pool.push({ id: L.sp, s: D.species[L.sp], L }));
    if (!pool.length) return [];
    const team = [], seen = new Set(); let legends = 0, restricted = 0;
    const maxLeg = fmt.maxLegends ?? (fmt.stage ? 0 : 2);
    for (let tries = 0; team.length < size && tries < 4000; tries++) {
      const p = pool[rng.int(pool.length)]; const name = p.L ? p.L.name : p.s.name;
      if (seen.has(N(name))) continue;
      const leg = p.L ? p.L.class : GEN1_LEGEND[N(name)] || null;
      const stage = stageOf(name, p.L);
      if (fmt.stage === 'lc' && stage !== 'lc') continue;
      if (fmt.stage === 'nfe' && stage === 'final') continue;
      if (leg && (legends >= maxLeg || rng.next() < 0.6)) continue;
      if (leg === 'restricted' && fmt.maxRestricted !== undefined && restricted >= fmt.maxRestricted) continue;
      if (leg === 'mythical' && fmt.noMythical) continue;
      const types = (p.L ? p.L.gen1_type_ids : p.s.types).map((t) => D.types[t]);
      let moves;
      if (p.L) moves = p.L.moveIds.slice(0, 4);
      else moves = pickMoves(p.s, types, rng, mvByName);
      const m = { species: p.id, catch: p.L ? p.L.tag : p.s.catch, nick: name.slice(0, 10), level: lv, dvs: dv, statexp: se, moves, ppups: [3, 3, 3, 3] };
      const bm = fromSave(m, false); bm.random = true;
      team.push(bm); seen.add(N(name)); if (leg) legends++; if (leg === 'restricted') restricted++;
    }
    return team;
  }
  function validate(team, fmt, hack) {
    const errs = [], min = fmt.min || 1;
    if (team.length < min) errs.push(`${fmt.name} needs at least ${min} Pokémon (you have ${team.length}).`);
    if (team.length > 6) errs.push('At most 6 Pokémon.');
    const legs = team.filter((m) => m.legend);
    if (fmt.maxLegends !== undefined && legs.length > fmt.maxLegends) errs.push(`At most ${fmt.maxLegends} legendary: you have ${legs.map((m) => m.species).join(', ')}.`);
    if (fmt.maxRestricted !== undefined) { const r = team.filter((m) => m.legend === 'restricted'); if (r.length > fmt.maxRestricted) errs.push(`At most ${fmt.maxRestricted} box legend: you have ${r.map((m) => m.species).join(', ')}.`); }
    if (fmt.noMythical) { const r = team.filter((m) => m.legend === 'mythical'); if (r.length) errs.push(`No mythicals: ${r.map((m) => m.species).join(', ')}.`); }
    if (fmt.stage === 'lc') { const bad = team.filter((m) => m.stage !== 'lc'); if (bad.length) errs.push(`Little Cup is first-stage Pokémon that can evolve only: ${bad.map((m) => m.species).join(', ')} can't play.`); }
    if (fmt.stage === 'nfe') { const bad = team.filter((m) => m.stage === 'final'); if (bad.length) errs.push(`Only Pokémon that can still evolve: ${bad.map((m) => m.species).join(', ')} can't play.`); }
    if (fmt.speciesClause) { const seen = {}; for (const m of team) { const k = N(m.species); if (seen[k]) errs.push(`Only one ${m.species} allowed.`); seen[k] = 1; } }
    if (!hack) {
      for (const m of team) {
        if (/MISSINGNO/.test(m.species)) errs.push(`${m.name} is a glitch Pokémon (turn on Hackmons to use it).`);
        if (!m.moves.length) errs.push(`${m.name} has no moves.`);
        const names = m.moves.map((x) => x.name); if (new Set(names).size !== names.length) errs.push(`${m.name} knows the same move twice (Hackmons only).`);
      }
    }
    return errs;
  }
  const encodeTeam = (team) => btoa(unescape(encodeURIComponent(JSON.stringify({ v: 1, team }))));
  function decodeTeam(code) {
    try { const o = JSON.parse(decodeURIComponent(escape(atob(code.trim())))); if (!o || !Array.isArray(o.team)) throw 0; return o.team.slice(0, 6); } catch (e) { return null; }
  }
  // Build a side's team from the setup choices. which: 1 = me, 2 = second player / computer
  function buildTeam(which) {
    const fmt = fmtById(ST.format), src = which === 1 ? ST.src : ST.src2, size = Math.max(1, Math.min(6, +ST.size || 6));
    let team = [];
    if (src === 'party') team = S.party.map((m) => fromSave(m, ST.hack)).filter(Boolean);
    else if (src === 'pick') { const all = saveMons(); team = (which === 1 ? ST.picked : ST.picked2).map((k) => all[k]).filter(Boolean).map((x) => fromSave(x.m, ST.hack)).filter(Boolean); }
    else if (src === 'random') team = randomTeam(fmt, size, KBattle.rngFrom((Date.now() ^ (which * 7777)) >>> 0));
    else if (src === 'code') team = decodeTeam(which === 1 ? ST.code : ST.code2) || [];
    team = team.slice(0, 6).map((m) => atLevel(m, fmt.level));
    if (src === 'party' && !fmt.pick) team = team.slice(0, size);
    return team;
  }

  // ---------- setup screen ----------
  function render(main, d, s) {
    D = d; S = s; if (!ST) ST = defaults();
    if (ST.screen === 'battle' && BT) return drawBattle(main);
    if (ST.screen === 'preview' && BT) return drawPreview(main);
    if (ST.screen === 'lobby') return drawLobby(main);
    const fmt = fmtById(ST.format);
    const all = saveMons();
    const pickList = (key) => `<div class="pickgrid">${all.map((x, k) => { const L = Gen1Save.legendOf(x.m), sp = D.species[x.m.species]; const on = ST[key].indexOf(k);
      return `<button class="pk ${on >= 0 ? 'on' : ''}" onclick="KBUI.togglePick('${key}',${k})">${on >= 0 ? `<b class="num">${on + 1}</b>` : ''}${esc(x.m.nick)} <small>${esc(L ? L.name : sp ? sp.name : '?')} Lv${x.m.level} · ${esc(x.where)}</small></button>`; }).join('')}</div>`;
    const srcSel = (key, who) => `<select onchange="KBUI.set('${key}', this.value)">
      ${[['party', who === 1 ? 'My party' : 'Party (this game)'], ['pick', 'Pick from party & boxes'], ['random', 'Random team'], ['code', 'Paste a team code']].map(([v, n]) => `<option value="${v}" ${ST[key] === v ? 'selected' : ''}>${n}</option>`).join('')}</select>`;
    let preview1 = []; try { preview1 = buildTeam(1); } catch (e) {}
    const errs = ST.src === 'random' ? [] : validate(preview1, fmt, ST.hack);
    const opp = ST.opp;
    main.innerHTML = `<div class="panel bt">
      <h3 style="margin-top:0">Battle</h3>
      <div class="row">
        <label class="f">Rules<select onchange="KBUI.set('format', this.value)">${FORMATS.map((f) => `<option value="${f.id}" ${f.id === ST.format ? 'selected' : ''}>${f.name}</option>`).join('')}</select></label>
        <label class="f">Opponent<select onchange="KBUI.set('opp', this.value)">
          ${[['ai-easy', 'Computer (easy)'], ['ai-normal', 'Computer (normal)'], ['ai-hard', 'Computer (hard)'], ['local', 'Two players on this device'], ['online', 'Online with a room code']].map(([v, n]) => `<option value="${v}" ${opp === v ? 'selected' : ''}>${n}</option>`).join('')}</select></label>
        <label class="f">Team size<select onchange="KBUI.set('size', +this.value)">${[1, 2, 3, 4, 5, 6].map((n) => `<option ${n === +ST.size ? 'selected' : ''}>${n}</option>`).join('')}</select></label>
      </div>
      <p class="dim">${esc(rulesNote())} ${ROM ? 'Sprites and the type chart come from your game.' : ''}</p>
      ${romNote()}
      <p class="dim">${esc(fmt.desc)}${fmt.level ? ` Everyone is set to level ${fmt.level} for this battle (your save isn't changed).` : ''}</p>
      <label class="row"><input type="checkbox" ${ST.hack ? 'checked' : ''} onchange="KBUI.set('hack', this.checked)"> Hackmons <span class="dim">(keep edited stats and types, glitch Pokémon and repeat moves allowed; the format's rules still apply)</span></label>
      <h4>${opp === 'local' ? 'Player 1 team' : 'Your team'}</h4>
      <div class="row">${srcSel('src', 1)} ${ST.src === 'party' || ST.src === 'pick' ? `<button onclick="KBUI.copyCode()">Copy team code</button>` : ''}</div>
      ${ST.src === 'pick' ? pickList('picked') : ''}
      ${ST.src === 'code' ? `<textarea rows="2" style="width:100%" placeholder="Paste the team code from another phone or PC" oninput="ST_set('code', this.value)">${esc(ST.code)}</textarea>` : ''}
      ${ST.src !== 'random' ? teamSummary(preview1) : '<p class="dim">A random team that fits the rules (level ' + (fmt.level || 50) + ', strong DVs and stat exp). Moves are picked by type, not checked against learnsets.</p>'}
      ${opp === 'local' ? `<h4>Player 2 team</h4><div class="row">${srcSel('src2', 2)}</div>
        ${ST.src2 === 'pick' ? pickList('picked2') : ''}
        ${ST.src2 === 'code' ? `<textarea rows="2" style="width:100%" placeholder="Paste player 2's team code" oninput="ST_set('code2', this.value)">${esc(ST.code2)}</textarea>` : ''}` : ''}
      ${opp.startsWith('ai') ? '<p class="dim">The computer gets a random team that fits the rules.</p>' : ''}
      <label class="f">Battle style<select id="bstyle" onchange="KBUI.set('style', this.value)"><option value="set" ${ST.style !== 'shift' ? 'selected' : ''}>Set (no free switch after a faint, like link battles)</option><option value="shift" ${ST.style === 'shift' ? 'selected' : ''}>Shift (you may switch when they send in a new Pokémon)</option></select></label>
      ${opp === 'online' ? `<div class="row"><button class="primary" onclick="KBUI.host()">Make a room</button> <span class="dim">or</span>
        <input id="roomcode" placeholder="Room code" maxlength="8" style="width:110px;text-transform:uppercase" value="${esc(ST.room)}"> <button onclick="KBUI.join()">Join</button></div>
        <p class="dim">Both players open Battle. One makes a room and reads the code to the other, who joins. The room maker's rules are used.</p>` : ''}
      ${errs.length ? `<ul class="warn">${errs.map((e) => `<li>${esc(e)}</li>`).join('')}</ul>` : ''}
      ${opp !== 'online' ? `<div class="row"><button class="primary" onclick="KBUI.start()">Start battle</button></div>` : ''}
      ${ST.msg ? `<p class="warn">${esc(ST.msg)}</p>` : ''}
    </div>`;
    if (!romTried && !romBusy) ensureRom().then(() => rerender());
  }
  function teamSummary(team) {
    if (!team.length) return '<p class="dim">No Pokémon chosen yet.</p>';
    return `<div class="tsum">${team.map((m) => `<span class="tm">${esc(m.name)} <small>${esc(m.species)} Lv${m.level}${m.legend ? ' ★' : ''}</small></span>`).join('')}</div>`;
  }
  window.ST_set = (k, v) => { ST[k] = v; };
  function set(k, v) { ST[k] = v; ST.msg = ''; rerender(); }
  function togglePick(key, k) { const a = ST[key], i = a.indexOf(k); if (i >= 0) a.splice(i, 1); else if (a.length < 6) a.push(k); rerender(); }
  let rerender = () => {};
  function copyCode() {
    const code = encodeTeam(buildTeam(1));
    (navigator.clipboard ? navigator.clipboard.writeText(code) : Promise.reject()).then(() => { ST.msg = 'Team code copied. Paste it on the other device (Paste a team code).'; rerender(); },
      () => { ST.msg = ''; prompt('Copy this team code:', code); });
  }

  // Rules that come from the player's game: physical/special rule and (with the ROM) its own type chart
  function gameRules() {
    const split = splitGame();
    let chart = null;
    if (ROM) {
      const A = chartAt(ROM); chart = {}; if (A < 0) return { split, pure: pureGame(), chart: null, shift: ST.style === 'shift' };
      for (let i = 0; i < 200; i++) {
        const a = ROM[A + i * 3]; if (a === 0xFF) break;
        const d = ROM[A + i * 3 + 1], x = ROM[A + i * 3 + 2];
        const an = D.types[a], dn = D.types[d]; if (!an || !dn) continue;
        (chart[an] = chart[an] || {})[dn] = x / 10;
      }
      if (Object.keys(chart).length < 10) chart = null;
    }
    return { split, pure: pureGame(), chart, shift: ST.style === 'shift' };
  }
  const rulesNote = () => !splitGame() ? (D.game || 'Classic') + ' rules: physical or special goes by the move\'s type (classic).' : (D && D.game || 'Kestrel Blue') + ' rules: each move is physical or special on its own (the split).';

  // ---------- running a battle ----------
  let BT = null; // {B, mode:'ai'|'local'|'online', me, names, pending:[[],[]], teams, ai, net, preview}
  async function start() {
    await ensureRom();
    const fmt = fmtById(ST.format);
    const t1 = buildTeam(1);
    const e1 = validate(t1, fmt, ST.hack);
    if (e1.length) { ST.msg = 'Fix your team first: ' + e1[0]; return rerender(); }
    let t2, n2;
    if (ST.opp === 'local') { t2 = buildTeam(2); n2 = 'Player 2'; const e2 = validate(t2, fmt, ST.hack); if (e2.length) { ST.msg = 'Player 2: ' + e2[0]; return rerender(); } }
    else { t2 = randomTeam(fmt, Math.max(fmt.min || 1, Math.min(6, fmt.pick ? 6 : t1.length)), KBattle.rngFrom((Date.now() * 31) >>> 0)); n2 = 'Computer'; }
    const mode = ST.opp === 'local' ? 'local' : 'ai';
    BT = { mode, me: 0, ai: ST.opp.replace('ai-', ''), names: [ST.opp === 'local' ? 'Player 1' : (S.player_name || 'You'), n2], teams: [t1, t2], seed: (Math.random() * 2 ** 32) >>> 0, fmt, rules: gameRules() };
    beginPreviewOrBattle();
  }
  function beginPreviewOrBattle() {
    if (BT.fmt.pick) { BT.order = [null, null]; ST.screen = 'preview'; if (BT.mode === 'ai') BT.order[1] = aiPreview(BT.teams[1], BT.fmt.pick); BT.sel = [[], []]; return rerender(); }
    launch(BT.teams[0], BT.teams[1]);
  }
  function aiPreview(team, n) { return team.map((m, i) => [i, KEYS.reduce((a, k) => a + m.stats[k], 0)]).sort((a, b) => b[1] - a[1]).slice(0, n).map((x) => x[0]); }
  function launch(t1, t2) {
    const R = BT.rules || gameRules();
    const B = KBattle.create({ seed: BT.seed, doubles: !!BT.fmt.doubles, split: R.split, pure: R.pure !== false, chart: R.chart, shift: !!R.shift, sides: [{ name: BT.names[0], team: t1 }, { name: BT.names[1], team: t2 }] });
    B.movePool = Object.values(D.moves).map((m) => ({ name: m.name, type: m.type.replace('_TYPE', ''), power: m.power, acc: m.acc || 100, pp: m.pp }));
    BT.B = B; BT.pending = [null, null]; BT.draft = [[], []]; BT.step = 0; BT.logPos = 0;
    BT.view = snapshot(B); BT.view.act = B.sides.map((s) => s.active.map(() => -1));
    ST.screen = 'battle';
    ensureRom().then(() => { playNew(); const g = document.getElementById('gscene'); if (g && g.scrollIntoView) g.scrollIntoView({ block: 'start', behavior: 'smooth' }); });
  }
  function drawPreview(main) {
    const n = BT.fmt.pick, sides = BT.mode === 'local' ? [0, 1] : [BT.me];
    main.innerHTML = `<div class="panel bt"><h3 style="margin-top:0">Team preview</h3><p class="dim">Pick ${n} in the order you want them (the first ${BT.fmt.doubles ? 'two lead' : 'one leads'}).</p>
      ${sides.map((si) => `<h4>${esc(BT.names[si])}${BT.order[si] ? ' ✓ ready' : ''}</h4>
        <div class="pickgrid">${BT.teams[si].map((m, i) => { const k = BT.sel[si].indexOf(i);
          return `<button class="pk ${k >= 0 ? 'on' : ''}" ${BT.order[si] ? 'disabled' : ''} onclick="KBUI.prevPick(${si},${i})">${k >= 0 ? `<b class="num">${k + 1}</b>` : ''}${esc(m.name)} <small>${esc(m.species)} Lv${m.level} · ${m.types.map(cap).join('/')}</small></button>`; }).join('')}</div>
        ${BT.order[si] ? '' : `<button class="primary" ${BT.sel[si].length === Math.min(n, BT.teams[si].length) ? '' : 'disabled'} onclick="KBUI.prevDone(${si})">Ready</button>`}`).join('')}
      ${BT.mode === 'online' ? `<p class="dim">Your opponent's team: ${BT.teams[1 - BT.me].map((m) => esc(m.species)).join(', ')}</p>` : ''}
      ${BT.mode !== 'local' ? `<p class="dim">${BT.order[1 - BT.me] ? 'Your opponent is ready.' : 'Waiting for your opponent to pick...'}</p>` : ''}
      <button onclick="KBUI.quit()">Leave</button></div>`;
  }
  function prevPick(si, i) { const a = BT.sel[si], k = a.indexOf(i); if (k >= 0) a.splice(k, 1); else if (a.length < BT.fmt.pick) a.push(i); rerender(); }
  function prevDone(si) {
    BT.order[si] = [...BT.sel[si]];
    if (BT.mode === 'online') send({ t: 'preview', order: BT.order[si] });
    maybeFinishPreview();
  }
  function maybeFinishPreview() {
    if (BT.order[0] && BT.order[1]) launch(BT.order[0].map((i) => BT.teams[0][i]), BT.order[1].map((i) => BT.teams[1][i]));
    else rerender();
  }

  // ---------- battle screen (Gen 1 style; sprites come from the player's own ROM) ----------
  let ROM = null, romTried = false;
  const TOKEN = new URLSearchParams(location.search).get('t') || '';
  const BATTLE_VER = 'v35';
  let romWhy = [];
  const romOk = (r, src) => {
    if (!r || !r.length) { if (src) romWhy.push(src + ': no file'); return false; }
    const b = typeof Gen1Pic !== 'undefined' && Gen1Pic.findBase ? Gen1Pic.findBase(r) : (r[0x2C6445] === 1 ? 0x2C6445 : -1);
    if (src) romWhy.push(`${src}: ${(r.length / 1048576).toFixed(1)} MB, ${b >= 0 ? 'Pokémon table found' : 'no Pokémon table'}`);
    if (b >= 0 && typeof Gen1Pic !== 'undefined' && Gen1Pic.useRom) Gen1Pic.useRom(r);
    return b >= 0;
  };
  // type chart: PureRGB's starts WATER>FIRE x2, FIRE>GRASS x2, FIRE>ICE x2
  function chartAt(rom) {
    const sig = [0x15, 0x14, 20, 0x14, 0x16, 20, 0x14, 0x19, 20];
    const hit = (i) => sig.every((v, k) => rom[i + k] === v);
    if (hit(0x0F645A)) return 0x0F645A;
    for (let i = 0; i + 9 < rom.length; i++) if (rom[i] === 0x15 && hit(i)) return i;
    return -1;
  }
  // ROM from IndexedDB directly (same site as the app), so it works even when the app page around the editor is an older version
  function idbRom() {
    return new Promise((res) => {
      if (!window.indexedDB) return res(null);
      const rq = indexedDB.open('kestrel');
      rq.onerror = () => { romWhy.push('storage: ' + (rq.error && rq.error.message)); res(null); };
      rq.onupgradeneeded = () => { try { rq.transaction.abort(); } catch (e) {} res(null); };
      rq.onsuccess = () => {
        const db = rq.result;
        if (!db.objectStoreNames.contains('games') || !db.objectStoreNames.contains('roms')) { romWhy.push('storage: no game library'); db.close(); return res(null); }
        const g = db.transaction('games').objectStore('games').getAll();
        g.onerror = () => { db.close(); res(null); };
        g.onsuccess = async () => {
          const games = (g.result || []).filter((x) => x.system !== 'gba' && (!x.size || x.size > 0x2C6445))
            .sort((a, b) => (/kestrel/i.test(b.name) - /kestrel/i.test(a.name)) || ((b.played || 0) - (a.played || 0)));
          romWhy.push(`storage: ${(g.result || []).length} games, ${games.length} Game Boy`);
          for (const x of games) {
            const r = await new Promise((ok) => { const q = db.transaction('roms').objectStore('roms').get(x.id); q.onsuccess = () => ok(q.result); q.onerror = () => ok(null); });
            const u = r ? new Uint8Array(r) : null;
            if (romOk(u, 'storage ' + String(x.name || '').slice(0, 24))) { db.close(); return res(u); }
          }
          db.close(); res(null);
        };
      };
    });
  }
  let romBusy = null;
  async function ensureRom() {
    if (ROM) return ROM;
    if (romBusy) return romBusy;
    romBusy = (async () => {
      romWhy = [];
      try {
        const be = window.parent !== window && window.parent.KestrelEditorBackend;
        if (!be) romWhy.push('app: not found'); else if (!be.rom) romWhy.push('app: older version (no game hand-off)');
        else { const r = await be.rom(); if (romOk(r, 'app')) ROM = new Uint8Array(r); }
      } catch (e) { romWhy.push('app: ' + (e && e.message || e)); }
      if (!ROM) { try { const r = await idbRom(); if (r) ROM = r; } catch (e) { romWhy.push('storage: ' + (e && e.message || e)); } }
      if (!ROM && TOKEN) { try { const r = await fetch('api/rom?t=' + TOKEN); if (r.ok) { const u = new Uint8Array(await r.arrayBuffer()); if (romOk(u, 'PC')) ROM = u; } else romWhy.push('PC: ' + r.status); } catch (e) { romWhy.push('PC: ' + (e && e.message || e)); } }
      romTried = true; romBusy = null; return ROM;
    })();
    return romBusy;
  }
  // sprites load by themselves from the game library; the picker only shows if that failed, with the reason
  function romNote() {
    if (ROM) return '';
    if (!romTried) return '<p class="dim">Loading sprites from your game…</p>';
    return `<p class="dim">Sprites couldn't load from your game library (${esc(romWhy.join(' · ') || 'no game found')}). Last resort: <label class="linkish">pick the game file<input type="file" accept=".gb,.gbc" style="display:none" onchange="KBUI.pickRom(this)"></label>.<br><small>Battle ${BATTLE_VER}</small></p>`;
  }
  function pickRom(input) {
    const f = input.files && input.files[0]; if (!f) return;
    f.arrayBuffer().then((b) => { const u = new Uint8Array(b); if (romOk(u)) { ROM = u; Gen1Pic.clear(); ST.msg = 'Sprites on.'; } else ST.msg = 'That file isn\'t PureBlue or Kestrel Blue (the original Blue/Red layout is different), so no sprites from it.'; rerender(); });
  }
  const sprite = (m, back) => (ROM && typeof Gen1Pic !== 'undefined' && m.spriteDex) ? Gen1Pic.dataUrl(ROM, m.spriteDex, back) : null;
  const snapshot = (B) => ({ act: B.sides.map((s) => [...s.active]), hp: B.sides.map((s) => s.team.map((m) => m.hp)), gone: B.sides.map((s) => s.team.map((m) => m.hp <= 0)) });
  const typeChip = (t) => `<span class="ty" style="background:${TYPE_COLOR[t] || '#666'}">${cap(t)}</span>`;
  const STAT_TXT = { slp: 'SLP', par: 'PAR', psn: 'PSN', tox: 'PSN', brn: 'BRN', frz: 'FRZ' };
  const EFF_COL = { status: '#e8c840', none: '#d84a4a', super: '#3cb043', weak: '#e08a2a', normal: '#8a8f98' };
  const EFF_TXT = { status: 'Status', none: 'No effect', super: 'Super ×2', weak: 'Weak ×½', normal: 'Neutral ×1' };
  const CAT_TXT = { physical: 'PHYS', special: 'SPEC', status: 'STATUS' };
  const catBadge = (mv) => { const c = KBattle.category(mv); return `<span class="cat ${c}">${CAT_TXT[c]}</span>`; };
  function effKind(mv, foes) {
    if (KBattle.category(mv) === 'status') return 'status';
    const effs = foes.map((t) => KBattle.effectiveness(mv.type === 'TRI' ? '' : mv.type, t.types));
    if (!effs.length) return 'normal';
    const e = Math.max(...effs);
    return e === 0 ? 'none' : e >= 2 ? 'super' : e < 1 ? 'weak' : 'normal';
  }
  // status text with turn counters (counted turns are what a player could count too)
  function statusLine(B, m, mine) {
    const out = [];
    if (m.status === 'slp') out.push(`Asleep${m.slpFor ? ` · ${m.slpFor} turn${m.slpFor > 1 ? 's' : ''} so far` : ''}${mine ? ` (wakes in ≤${m.slp})` : ''}`);
    else if (m.status === 'tox') out.push(`Badly poisoned · next hit ${m.tox + 1}/16 HP`);
    else if (m.status === 'psn') out.push('Poisoned (1/16 HP a turn)');
    else if (m.status === 'brn') out.push('Burned (attack halved, 1/16 HP a turn)');
    else if (m.status === 'par') out.push('Paralyzed (speed ÷4, 25% no move)');
    else if (m.status === 'frz') out.push('Frozen (fire moves thaw it)');
    const v = m.v || {};
    if (v.cnf > 0) out.push(`Confused${v.cnfFor ? ` · ${v.cnfFor} turn${v.cnfFor > 1 ? 's' : ''} so far` : ''}`);
    if (v.trapped > 0) out.push(`Trapped · ${v.trapped} more turn${v.trapped > 1 ? 's' : ''}`);
    if (v.seed) out.push('Seeded');
    if (v.sub) out.push(`Substitute (${v.sub - 1} HP)`);
    if (v.disable) out.push(`${esc(m.moves[v.disable.move]?.name || 'A move')} disabled`);
    if (v.focus) out.push('Focus Energy');
    if (v.mist) out.push('Mist');
    if (v.recharge) out.push('Must recharge');
    if (v.charge) out.push('Charging');
    if (v.rampage) out.push(`Thrashing · ${v.rampage.turns} more`);
    if (v.bide) out.push('Storing energy');
    return out;
  }
  const STG_TXT = { atk: 'Atk', def: 'Def', spd: 'Spe', spc: 'Spc', acc: 'Acc', eva: 'Eva' };
  const stages = (m) => Object.entries(m.boost || {}).filter(([, n]) => n).map(([k, n]) => `<span class="${n > 0 ? 'up' : 'dn'}">${STG_TXT[k]} ${n > 0 ? '+' : ''}${n}</span>`).join(' ');
  const statRow = (m) => `<div class="srow"><span>HP ${m.maxhp}</span><span>Atk ${m.stats.atk}</span><span>Def ${m.stats.def}</span><span>Spe ${m.stats.spd}</span><span>Spc ${m.stats.spc}</span></div>`;
  const moveList = (m) => `<div class="mlist">${m.moves.map((mv) => `<span style="border-color:${TYPE_COLOR[mv.type] || '#666'}">${esc(mv.name)} <small>${cap(mv.type)} ${CAT_TXT[KBattle.category(mv)]}${mv.power > 1 ? ' ' + mv.power : ''} · ${mv.pp}/${mv.maxpp}${KBattle.describe(mv) ? ' · ' + esc(KBattle.describe(mv)) : ''}</small></span>`).join('')}</div>`;
  const hpBar = (p) => `<span class="mbar"><i style="width:${(Math.max(0, p) * 100).toFixed(1)}%;background:${p > .5 ? '#3cb043' : p > .2 ? '#e0b000' : '#d02020'}"></i></span>`;
  function seenMoves(B, si, idx) { const set = []; for (const e of B.log) if (e.t === 'use' && e.side === si && e.idx === idx && e.move && !set.includes(e.move)) set.push(e.move); return set; }
  const SCR_TXT = { reflect: 'Reflect', light: 'Light Screen' };
  const screensTxt = (s) => Object.entries(s.screens || {}).map(([k, n]) => `${SCR_TXT[k] || k} · ${n} turn${n > 1 ? 's' : ''} left`).join(', ');
  // card for a Pokémon on the field: foes show only what you could know
  function fieldCard(B, si, slot, mine) {
    const m = KBattle.monAt(B, si, slot); if (!m || m.hp <= 0) return '';
    const st = statusLine(B, m, mine), stg = stages(m);
    const seen = mine ? [] : seenMoves(B, si, m.idx);
    return `<div class="fcard ${mine ? 'mine' : 'foe'}"><div class="fhead"><b>${esc(m.name)}</b> <span class="dim">Lv ${m.level}</span> ${m.types.filter((t, i, a) => a.indexOf(t) === i).map(typeChip).join('')}
      <span class="fhp">${mine ? `${m.hp}/${m.maxhp}` : Math.ceil(m.hp / m.maxhp * 100) + '%'}</span></div>
      ${st.length ? `<div class="fst">${st.join(' · ')}</div>` : ''}${stg ? `<div class="fstg">${stg}</div>` : ''}
      ${mine ? statRow(m) : `<div class="dim fseen">Moves seen: ${seen.length ? seen.map(esc).join(', ') : 'none yet'}</div>`}</div>`;
  }
  function fieldInfo(B) {
    const me = BT.me, them = 1 - me;
    const scr = [them, me].map((si) => { const t = screensTxt(B.sides[si]); return t ? `<div class="dim">${esc(B.sides[si].name)}: ${t}</div>` : ''; }).join('');
    const foes = B.sides[them].active.map((_, s) => fieldCard(B, them, s, BT.mode === 'local')).join('');
    const mine = B.sides[me].active.map((_, s) => fieldCard(B, me, s, true)).join('');
    return `<details class="finfo" ${ST.infoOpen === false ? '' : 'open'} ontoggle="KBUI.infoToggle(this.open)"><summary>Battle info</summary>${foes}${mine}${scr}</details>`;
  }
  function infoBox(B, si, slot, mine) {
    const V = BT.view, idx = V.act[si][slot]; if (idx === undefined || idx < 0) return '';
    if (V.gone[si][idx]) return '';
    const m = B.sides[si].team[idx], hp = V.hp[si][idx], p = Math.max(0, hp / m.maxhp);
    const st = !BT.playing && m.status ? `<span class="gst">${STAT_TXT[m.status]}</span>` : `<span class="glv">:L${m.level}</span>`;
    return `<div class="ginfo ${mine ? 'mine' : 'foe'} n${B.sides[si].active.length} s${slot}" id="inf-${si}-${slot}">
      <div class="gname">${esc(m.name)}</div><div class="gline">${st}</div>
      <div class="ghp"><b>HP:</b><span class="gbar"><i id="hpb-${si}-${slot}" style="width:${(p * 100).toFixed(1)}%;background:${p > .5 ? '#3cb043' : p > .2 ? '#e0b000' : '#d02020'}"></i></span></div>
      ${mine ? `<div class="gnum" id="hpn-${si}-${slot}">${hp}/ ${m.maxhp}</div>` : ''}</div>`;
  }
  function spriteEl(B, si, slot, mine) {
    const V = BT.view, idx = V.act[si][slot]; if (idx === undefined || idx < 0) return '';
    const m = B.sides[si].team[idx], url = sprite(m, mine), gone = V.gone[si][idx];
    const n = B.sides[si].active.length;
    return `<div class="gspr ${mine ? 'back' : 'front'} n${n} s${slot} ${gone ? 'gone' : ''}" id="spr-${si}-${slot}">
      ${url ? `<img src="${url}" alt="">` : `<div class="gph">${esc(m.species)}</div>`}</div>`;
  }
  function sceneHTML(B) {
    const me = BT.me, them = 1 - me, n = B.sides[0].active.length;
    let h = '';
    for (let s = 0; s < B.sides[them].active.length; s++) h += spriteEl(B, them, s, false) + infoBox(B, them, s, false);
    for (let s = 0; s < B.sides[me].active.length; s++) h += spriteEl(B, me, s, true) + infoBox(B, me, s, true);
    return h + `<div class="gballs foe">${balls(B, them)}</div><div class="gballs mine">${balls(B, me)}</div>`;
  }
  function balls(B, si) { return B.sides[si].team.map((m, i) => `<i class="${BT.view.gone[si][i] ? 'out' : (m.status && !BT.playing ? 'sick' : 'ok')}"></i>`).join(''); }
  function drawBattle(main) {
    const B = BT.B, me = BT.me;
    const lines = B.log.filter((x) => x.t === 'msg' || x.t === 'turn').map((x) => x.t === 'turn' ? `<div class="lt">Turn ${x.n}</div>` : `<div class="${x.cls || ''}">${esc(x.text)}</div>`).join('');
    const controls = BT.mode === 'local' ? [0, 1] : [me];
    const last = BT.text || (B.over ? (B.winner < 0 ? 'Draw!' : `${B.sides[B.winner].name} won!`) : '');
    main.innerHTML = `<div class="panel bt">
      <div class="row" style="justify-content:space-between;margin-top:0"><b>${esc(BT.fmt.name)}</b><span class="dim">Turn ${B.turn}</span><button onclick="KBUI.quit()">${B.over ? 'Back' : 'Forfeit'}</button></div>
      <div class="gwrap"><div class="gscene ${B.doubles ? 'dbl' : ''}" id="gscene">${sceneHTML(B)}</div>
      <div class="gtext" id="gtext" onclick="KBUI.skip()">${esc(last)}</div></div>
      ${BT.playing ? '' : fieldInfo(B)}
      ${romNote()}
      ${BT.playing ? '<p class="dim" style="text-align:center">Tap the text to speed up</p>' : B.over ? `<div class="row"><b class="${B.winner === me || BT.mode === 'local' ? 'ok' : 'warn'}">${B.winner < 0 ? 'Draw!' : esc(B.sides[B.winner].name) + ' won!'}</b>
        ${BT.mode !== 'online' ? '<button class="primary" onclick="KBUI.rematch()">Rematch</button>' : ''}<button onclick="KBUI.quit()">New battle</button></div>`
        : `<div class="bctl ${controls.length > 1 ? 'two' : ''}">${controls.map((si) => controlPanel(B, si)).join('')}</div>`}
      <details class="glog"><summary>Battle log</summary><div class="blog" id="blog">${lines}</div></details>
      ${BT.netMsg ? `<p class="warn">${esc(BT.netMsg)}</p>` : ''}
    </div>`;
    const lg = main.querySelector('#blog'); if (lg) lg.scrollTop = lg.scrollHeight;
  }
  // ----- playback of a turn's events -----
  let skipFn = null, fast = false;
  const sleep = (ms) => new Promise((r) => { const t = setTimeout(() => { skipFn = null; r(); }, fast ? Math.min(ms, 60) : ms); skipFn = () => { clearTimeout(t); skipFn = null; r(); }; });
  function skip() { fast = true; if (skipFn) skipFn(); }
  const el = (id) => document.getElementById(id);
  const slotOf = (si, idx) => BT.view.act[si].indexOf(idx);
  function pulse(id, cls, ms) { const e = el(id); if (!e) return Promise.resolve(); e.classList.remove(cls); void e.offsetWidth; e.classList.add(cls); return sleep(ms).then(() => e.classList.remove(cls)); }
  function redrawScene() { const s = el('gscene'); if (s) s.innerHTML = sceneHTML(BT.B); }
  async function animateHp(si, idx, to) {
    const B = BT.B, m = B.sides[si].team[idx], from = BT.view.hp[si][idx], slot = slotOf(si, idx);
    const steps = fast ? 1 : Math.min(24, Math.max(6, Math.abs(from - to)));
    for (let k = 1; k <= steps; k++) {
      const v = Math.round(from + (to - from) * k / steps), p = Math.max(0, v / m.maxhp);
      const b = el(`hpb-${si}-${slot}`), n = el(`hpn-${si}-${slot}`);
      if (b) { b.style.width = (p * 100).toFixed(1) + '%'; b.style.background = p > .5 ? '#3cb043' : p > .2 ? '#e0b000' : '#d02020'; }
      if (n) n.textContent = `${v}/ ${m.maxhp}`;
      await sleep(22);
    }
    BT.view.hp[si][idx] = to;
  }
  async function play(events) {
    BT.playing = true; fast = false; BT.text = ''; rerender();
    for (const e of events) {
      if (!BT || !BT.B) return;
      if (e.t === 'msg') { BT.text = e.text; const t = el('gtext'); if (t) t.textContent = e.text; await sleep(e.cls === 'win' ? 900 : 750); }
      else if (e.t === 'switch') { BT.view.act[e.side][e.slot] = e.idx; BT.view.gone[e.side][e.idx] = false; redrawScene(); await pulse(`spr-${e.side}-${e.slot}`, 'enter', 380); }
      else if (e.t === 'use') { const s = slotOf(e.side, e.idx); if (s >= 0) await pulse(`spr-${e.side}-${s}`, e.side === BT.me ? 'lunge-up' : 'lunge-down', 300); }
      else if (e.t === 'hp') {
        const s = slotOf(e.side, e.idx);
        if (s < 0) { BT.view.hp[e.side][e.idx] = e.hp; continue; }
        if (e.hit && e.hp < BT.view.hp[e.side][e.idx]) { const sc = el('gscene'); if (sc && !fast) { sc.classList.add('shake'); setTimeout(() => sc.classList.remove('shake'), 260); } await pulse(`spr-${e.side}-${s}`, 'blink', 420); }
        await animateHp(e.side, e.idx, e.hp);
      }
      else if (e.t === 'faint') { const s = slotOf(e.side, e.idx); BT.view.gone[e.side][e.idx] = true; if (s >= 0) await pulse(`spr-${e.side}-${s}`, 'drop', 520); const sp = el(`spr-${e.side}-${s}`); if (sp) sp.classList.add('gone'); const inf = el(`inf-${e.side}-${s}`); if (inf) inf.style.visibility = 'hidden'; }
    }
    if (!BT || !BT.B) return;
    BT.playing = false;
    if (BT.needPlay) { BT.needPlay = false; return playNew(); }
    BT.view = snapshot(BT.B); fast = false;
    if (BT.B.over) BT.text = BT.B.winner < 0 ? 'Draw!' : `${BT.B.sides[BT.B.winner].name} won!`;
    else if (BT.B.phase === 'replace') BT.text = 'Choose the next Pokémon!';
    else if (BT.B.phase === 'shift') BT.text = 'Will you switch?';
    else { const m = KBattle.monAt(BT.B, BT.me, 0); BT.text = BT.mode === 'local' ? 'Choose your moves!' : (m && m.hp > 0 ? `What will ${m.name} do?` : ''); }
    rerender();
  }
  function playNew() { const B = BT.B, ev = B.log.slice(BT.logPos); BT.logPos = B.log.length; return play(ev); }
  function controlPanel(B, si) {
    const reqs = KBattle.requests(B)[si];
    const head = `<div class="ctlhead">${esc(B.sides[si].name)}</div>`;
    if (BT.pending[si]) return `<div class="ctl">${head}<p class="dim">${BT.mode === 'online' ? 'Waiting for your opponent...' : 'Ready. Waiting for the other player...'}</p>${BT.mode !== 'online' ? `<button onclick="KBUI.undo(${si})">Change</button>` : ''}</div>`;
    if (!reqs.length) return `<div class="ctl">${head}<p class="dim">Nothing to do this turn.</p></div>`;
    const draft = BT.draft[si], r = reqs[draft.length];
    if (!r) return `<div class="ctl">${head}</div>`;
    const taken = draft.filter((c) => c.kind === 'switch').map((c) => c.to);
    const benchBtns = (label) => KBattle.bench(B, si).filter((i) => !taken.includes(i)).map((i) => { const m = B.sides[si].team[i];
      return `<div class="swcard"><div class="fhead"><b>${esc(m.name)}</b> <span class="dim">Lv ${m.level}</span> ${m.types.filter((t, k, a) => a.indexOf(t) === k).map(typeChip).join('')}
        ${m.status ? `<span class="gst">${STAT_TXT[m.status]}</span>` : ''}</div>
        <div class="fhead">${hpBar(m.hp / m.maxhp)}<span class="fhp">${m.hp}/${m.maxhp}</span></div>${statRow(m)}${moveList(m)}
        <button class="primary" onclick="KBUI.choose(${si},{slot:${r.slot},kind:'switch',to:${i}})">${label} ${esc(m.name)}</button></div>`; }).join('');
    if (r.kind === 'shift') {
      const foes = B.sides[1 - si].active.map((_, k) => KBattle.monAt(B, 1 - si, k)).filter(KBattle.alive).map((x) => esc(x.name)).join(' and ');
      const mine = KBattle.monAt(B, si, r.slot);
      return `<div class="ctl">${head}<p>${esc(B.sides[1 - si].name)} sent out ${foes}. Will you switch ${esc(mine.name)}?</p>
        <button class="primary" onclick="KBUI.choose(${si},{slot:${r.slot},kind:'stay'})">Keep ${esc(mine.name)}</button><div class="swgrid">${benchBtns('Switch to')}</div></div>`;
    }
    if (r.kind === 'replace') return `<div class="ctl">${head}<p>Choose who goes in${B.doubles ? ` (slot ${r.slot + 1})` : ''}:</p><div class="swgrid">${benchBtns('Send in')}</div></div>`;
    const m = KBattle.monAt(B, si, r.slot);
    if (r.kind === 'forced') return `<div class="ctl">${head}<p>${esc(m.name)} is busy this turn.</p><button class="primary" onclick="KBUI.choose(${si},{slot:${r.slot},kind:'forced'})">Continue</button></div>`;
    if (BT.target && BT.target.si === si) {
      const mv = m.moves[BT.target.move];
      const foes = B.sides[1 - si].active.map((ti, slot) => ({ slot, m: KBattle.monAt(B, 1 - si, slot) })).filter((x) => KBattle.alive(x.m));
      const ally = B.sides[si].active.map((ti, slot) => ({ slot, m: KBattle.monAt(B, si, slot) })).filter((x) => KBattle.alive(x.m) && x.m !== m);
      return `<div class="ctl">${head}<p>${esc(mv.name)}: pick a target</p><div class="mvgrid">
        ${foes.map((x) => `<button onclick="KBUI.choose(${si},{slot:${r.slot},kind:'move',move:${BT.target.move},target:{side:${1 - si},slot:${x.slot}}})">${esc(x.m.name)} <small>foe</small></button>`).join('')}
        ${ally.map((x) => `<button onclick="KBUI.choose(${si},{slot:${r.slot},kind:'move',move:${BT.target.move},target:{side:${si},slot:${x.slot}}})">${esc(x.m.name)} <small>partner</small></button>`).join('')}
        </div><button onclick="KBUI.untarget()">Back</button></div>`;
    }
    const foes = B.sides[1 - si].active.map((ti, slot) => KBattle.monAt(B, 1 - si, slot)).filter(KBattle.alive);
    const usable = KBattle.usableMoves(m);
    const mvBtns = m.moves.map((mv, i) => {
      const k = effKind(mv, foes), col = EFF_COL[k];
      return `<button class="mv eff-${k}" style="border-color:${col};background:${col}22" ${usable.includes(i) ? '' : 'disabled'} onclick="KBUI.pickMove(${si},${r.slot},${i})">
        <span class="mvtop"><b>${esc(mv.name)}</b>${catBadge(mv)}</span>
        <span class="mvbot">${typeChip(mv.type)}<small>${mv.power > 1 ? 'Pow ' + mv.power + ' · ' : ''}${mv.acc ? 'Acc ' + mv.acc + '% · ' : ''}${mv.pp}/${mv.maxpp} PP</small><i class="effl" style="background:${col}">${EFF_TXT[k]}</i></span>${KBattle.describe(mv) ? `<span class="mvfx">${esc(KBattle.describe(mv))}</span>` : ''}</button>`;
    }).join('');
    const struggle = !usable.length ? `<button class="mv" onclick="KBUI.choose(${si},{slot:${r.slot},kind:'move',move:-1})">STRUGGLE</button>` : '';
    const canSwitch = !(m.v && m.v.trapped > 0);
    return `<div class="ctl">${head}<p>What will <b>${esc(m.name)}</b> do?</p><div class="effkey">${['super','normal','weak','none','status'].map((k) => `<i style="background:${EFF_COL[k]}">${EFF_TXT[k]}</i>`).join('')}</div><div class="mvgrid">${mvBtns}${struggle}</div>
      ${canSwitch && KBattle.bench(B, si).filter((i) => !taken.includes(i)).length ? `<details class="swdet"><summary>Switch (see your team)</summary><div class="swgrid">${benchBtns('Go')}</div></details>` : ''}
      ${draft.length ? `<button onclick="KBUI.undo(${si})">Back</button>` : ''}</div>`;
  }
  function pickMove(si, slot, i) {
    const B = BT.B, m = KBattle.monAt(B, si, slot), mv = m.moves[i];
    const foes = B.sides[1 - si].active.filter((ti) => ti >= 0 && B.sides[1 - si].team[ti].hp > 0);
    const ally = B.sides[si].active.filter((ti) => ti >= 0 && ti !== m.idx && B.sides[si].team[ti].hp > 0);
    if (B.doubles && KBattle.targetKind(mv) === 'single' && foes.length + ally.length > 1) { BT.target = { si, move: i }; return rerender(); }
    choose(si, { slot, kind: 'move', move: i, target: { side: 1 - si, slot: B.sides[1 - si].active.indexOf(foes[0]) } });
  }
  function untarget() { BT.target = null; rerender(); }
  function choose(si, c) {
    if (BT.playing) return;
    BT.target = null;
    const reqs = KBattle.requests(BT.B)[si];
    BT.draft[si].push(c);
    if (BT.draft[si].length >= reqs.length) commit(si);
    rerender();
  }
  function undo(si) { if (BT.mode === 'online' && BT.pending[si]) return; BT.pending[si] = null; BT.draft[si].pop(); rerender(); }
  function commit(si) {
    BT.pending[si] = BT.draft[si]; BT.draft[si] = [];
    if (BT.mode === 'online') { send({ t: 'choice', step: BT.step, choices: BT.pending[si] }); tryStep(); return; }
    if (BT.mode === 'ai') BT.pending[1] = KBattle.aiChoose(BT.B, 1, BT.ai);
    tryStep();
  }
  function tryStep() {
    const B = BT.B, reqs = KBattle.requests(B);
    for (const si of [0, 1]) if (!BT.pending[si] && !reqs[si].length) BT.pending[si] = [];
    if (BT.mode === 'ai' && !BT.pending[1]) BT.pending[1] = KBattle.aiChoose(B, 1, BT.ai);
    if (!BT.pending[0] || !BT.pending[1]) return;
    const ch = BT.pending; BT.pending = [null, null]; BT.step++;
    KBattle.step(B, ch);
    BT.needPlay = true;
    // auto-skip turns where the human has nothing to choose (e.g. only the computer replaces)
    const r2 = KBattle.requests(B);
    if (!B.over && BT.mode === 'ai' && !r2[0].length) tryStep();
    if (!B.over && BT.mode === 'local' && !r2[0].length && !r2[1].length) tryStep();
    if (BT.needPlay && !BT.playing) { BT.needPlay = false; playNew(); } else rerender();
  }
  function rematch() { const t = BT.teams; BT.seed = (Math.random() * 2 ** 32) >>> 0; BT.teams = t; beginPreviewOrBattle(); }
  function quit() {
    if (BT && BT.mode === 'online') { try { send({ t: 'leave' }); BT.ws && BT.ws.close(); } catch (e) {} }
    BT = null; ST.screen = 'setup'; rerender();
  }

  // ---------- online (link relay, lockstep) ----------
  function drawLobby(main) {
    main.innerHTML = `<div class="panel bt"><h3 style="margin-top:0">Online battle</h3>
      ${NET.host ? `<p>Room code: <b style="font-size:28px;letter-spacing:3px">${esc(NET.code)}</b></p><p class="dim">Tell the other player this code. They choose Battle > Online with a room code > Join.</p>` : `<p>Joining room <b>${esc(NET.code)}</b>...</p>`}
      <p>${esc(NET.status || '')}</p><button onclick="KBUI.quit()">Cancel</button></div>`;
  }
  let NET = {};
  function send(o) { if (BT && BT.ws && BT.ws.readyState === 1) BT.ws.send(new TextEncoder().encode(JSON.stringify(o))); }
  async function connect(code, host) {
    await ensureRom();
    const fmt = fmtById(ST.format);
    const team = buildTeam(1), errs = validate(team, fmt, ST.hack);
    if (host && errs.length) { ST.msg = 'Fix your team first: ' + errs[0]; return rerender(); }
    NET = { code, host, status: 'Connecting to the relay...', team };
    BT = { mode: 'online', me: host ? 0 : 1, fmt, names: ['', ''], teams: [null, null], netMsg: '' };
    ST.screen = 'lobby'; rerender();
    let ws;
    try { ws = new WebSocket(`${RELAY.replace(/\/$/, '')}/room/${code}?role=${host ? 'host' : 'join'}&id=${(() => { try { let v = localStorage.getItem('kestrel-link-id'); if (!v) { v = Array.from(crypto.getRandomValues(new Uint8Array(12)), (b) => b.toString(16).padStart(2, '0')).join(''); localStorage.setItem('kestrel-link-id', v); } return v; } catch (e) { return ''; } })()}`); } catch (e) { NET.status = 'Could not reach the relay.'; return rerender(); }
    ws.binaryType = 'arraybuffer'; BT.ws = ws;
    ws.onopen = () => { NET.status = host ? 'Waiting for the other player to join...' : 'Connected. Waiting for the room...'; rerender(); };
    ws.onerror = () => { NET.status = 'Connection problem with the relay.'; if (BT) BT.netMsg = NET.status; rerender(); };
    ws.onclose = () => { if (BT && BT.mode === 'online' && !(BT.B && BT.B.over)) { BT.netMsg = 'Disconnected from the other player.'; NET.status = BT.netMsg; rerender(); } };
    ws.onmessage = (ev) => {
      if (typeof ev.data === 'string') {
        let o; try { o = JSON.parse(ev.data); } catch (e) { return; }
        if (o.type === 'error') { NET.status = o.message; if (BT) BT.netMsg = o.message; rerender(); }
        if (o.type === 'peer' && o.state === 'joined') { NET.status = 'Connected! Swapping teams...'; send({ t: 'hello', v: 1, name: S.player_name || (host ? 'Host' : 'Guest'), team: NET.team, format: host ? ST.format : null, hack: ST.hack }); rerender(); }
        if (o.type === 'peer' && o.state === 'left') { if (BT) BT.netMsg = 'The other player left.'; rerender(); }
        return;
      }
      let o; try { o = JSON.parse(new TextDecoder().decode(ev.data)); } catch (e) { return; }
      onNet(o);
    };
  }
  function onNet(o) {
    if (!BT || BT.mode !== 'online') return;
    const host = NET.host;
    if (o.t === 'hello' && host) {
      const fmt = fmtById(ST.format), team = (o.team || []).slice(0, 6).map((m) => atLevel(m, fmt.level));
      const errs = validate(team, fmt, ST.hack);
      if (errs.length) { send({ t: 'reject', errors: errs, format: fmt.name }); NET.status = `${o.name}'s team doesn't fit ${fmt.name}: ${errs[0]}`; return rerender(); }
      const seed = (Math.random() * 2 ** 32) >>> 0;
      const start = { t: 'start', seed, format: ST.format, hack: ST.hack, rules: gameRules(), names: [S.player_name || 'Host', o.name || 'Guest'], teams: [NET.team.map((m) => atLevel(m, fmt.level)), team] };
      send(start); beginOnline(start);
    } else if (o.t === 'reject') {
      NET.status = `Your team doesn't fit the room's rules (${o.format}): ${(o.errors || [])[0] || ''}. Change your team and join again.`; rerender();
    } else if (o.t === 'start' && !host) {
      beginOnline(o);
    } else if (o.t === 'preview') {
      if (BT.order) { BT.order[1 - BT.me] = o.order; maybeFinishPreview(); } else BT.earlyPreview = o.order;
    } else if (o.t === 'choice') {
      (BT.inbox = BT.inbox || {})[o.step] = o.choices; pumpInbox();
    } else if (o.t === 'leave') { BT.netMsg = 'The other player left the battle.'; rerender(); }
  }
  function beginOnline(st) {
    BT.fmt = fmtById(st.format); BT.names = st.names; BT.teams = st.teams; BT.seed = st.seed >>> 0; BT.rules = st.rules || gameRules();
    if (BT.fmt.pick) { BT.order = [null, null]; BT.sel = [[], []]; if (BT.earlyPreview) BT.order[1 - BT.me] = BT.earlyPreview; ST.screen = 'preview'; rerender(); }
    else launch(BT.teams[0], BT.teams[1]);
  }
  function pumpInbox() {
    if (!BT || !BT.B || !BT.inbox) return;
    const c = BT.inbox[BT.step];
    if (c !== undefined && !BT.pending[1 - BT.me]) { BT.pending[1 - BT.me] = c; delete BT.inbox[BT.step]; }
    const before = BT.step; tryStep(); if (BT.step !== before) pumpInbox();
  }
  function host() { connect(Array.from(crypto.getRandomValues(new Uint8Array(6)), (b) => 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789'[b % 32]).join(''), true); }
  function join() { const c = (document.getElementById('roomcode').value || '').toUpperCase().replace(/[^A-Z0-9]/g, ''); if (c.length < 4) { ST.msg = 'Type the room code first.'; return rerender(); } ST.room = c; connect(c, false); }

  function infoToggle(o) { ST.infoOpen = o; }
  return { infoToggle, skip, pickRom, render, set, togglePick, copyCode, start, prevPick, prevDone, choose, pickMove, untarget, undo, rematch, quit, host, join,
    setRerender: (f) => { rerender = f; }, FORMATS, validate, fromSave, randomTeam, _state: () => ({ ST, BT }) };
})();
