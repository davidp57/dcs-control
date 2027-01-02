'use strict';
/* View and head: the keys of the pivot and the snap views, and the list of snap views. The layer in DCS reads no keyboard: the
 * program that reads the combinations (bindings.js) tells it what is pressed, so these keys are this PC's and no profile has them.
 * A view keeps its number (slot, 1 to 16) for as long as it exists: its key is that number's. */
const HEAD_KEY_ROWS = [['headPivot','Pivot','Turns the pivot on and off.'],['headPivotHold','Hold pivot','On only while you hold it. If the pivot is already on, off while you hold it.'],['headSetOrigin','Set origin','Makes ahead where you sit and look now, for the pivot and the snap views.'],['headReleaseOrigin','Release origin','Ahead is the headset’s own again.']];
const SNAP_MAX = 16, SNAP_LABEL_MAX = 40;
/** The numbers of a view: [property, name, min, max, step, unit]. The ranges are the layer's own (HeadViewLayer.Check). */
const SNAP_NUMBERS = [['yaw','Sideways',-180,180,1,'°','Right is positive, left negative.'],['pitch','Up and down',-85,85,1,'°','Up is positive, down negative.'],['rightCm','Move right',-100,100,1,'cm','Left is negative.'],
  ['upCm','Move up',-100,100,1,'cm','Down is negative.'],['forwardCm','Move forward',-100,100,1,'cm','Back is negative.'],['transitionSeconds','Time to get there',0,2,.01,'s','']];
const SNAP_DEFAULT = {label:'', yaw:0, pitch:0, rightCm:0, upCm:0, forwardCm:0, transitionSeconds:.18, hold:false};

const snapViewsOf = p => p?.snapViewList ?? [];
const slotOf = path => { const m = /^headSnapView(\d+)$/.exec(path); return m ? Number(m[1]) : null; };
const isHeadKey = path => slotOf(path) !== null || HEAD_KEY_ROWS.some(([id]) => id === path);
const snapName = v => v.label || 'Snap view '+v.slot;
const headKeyName = path => { const slot = slotOf(path); return slot === null ? HEAD_KEY_ROWS.find(([id]) => id === path)[1] : snapName(snapViewsOf(profile).find(v => v.slot === slot) ?? {slot}); };
/** The head view layer is loaded (VrProfile.UsesHeadView), and with it this key does something (HeadViewLayer.ActiveKeys). */
const usesHeadView = p => Boolean(p && !p.desktop && (p.pivot || p.snapViews && snapViewsOf(p).length));
const headKeyUsed = (path, p) => usesHeadView(p) && (slotOf(path) === null || Boolean(p.snapViews) && snapViewsOf(p).some(v => v.slot === slotOf(path)));
const headKeyText = (path, list = combinations) => { const c = list.find(x => x.key === path); return c ? inputsText(c) : 'Not assigned'; };
/** [key, modifiers] of a combination that is one key, with or without Ctrl, Alt and Shift; else null. */
function plainOf(inputs) {
  const keys = inputs.filter(i => i.key != null && !COMBO_MODIFIERS[i.key]); if (keys.length !== 1 || inputs.some(i => i.key == null)) return null;
  return [keys[0].key, [[17,1],[18,2],[16,4]].filter(([key]) => inputs.some(i => i.key === key)).reduce((sum, [,bit]) => sum+bit, 0)];
}
/** The head view key in use that is this key alone, however it is pressed: the part in DCS that reads the same key does not wait. */
const headKeyTaken = value => combinations.find(c => headKeyUsed(c.key, profile) && (k => k && sameKey(keyCode(k), value))(plainOf(c.inputs)))?.key;
/** The same buttons in any order. */
const sameInputs = (a, b) => a.length === b.length && a.every(i => b.some(x => JSON.stringify(canonical({...i, deviceName:null})) === JSON.stringify(canonical({...x, deviceName:null}))));
/** What is wrong with a head view key as things are now, or ''. */
function headKeyNote(path) {
  const c = combinations.find(x => x.key === path); if (!c || !headKeyUsed(path, profile)) return '';
  const plain = plainOf(c.inputs), inUse = x => isHeadKey(x.key) ? headKeyUsed(x.key, profile) : HOTKEYS[x.key].used(profile) && combinationFor(profile[x.key])?.key === x.key;
  const others = combinations.filter(x => x.key !== path && inUse(x) && sameInputs(x.inputs, c.inputs));
  const by = plain && Object.keys(HOTKEYS).find(k => HOTKEYS[k].used(profile) && sameKey(profile[k] ?? HOTKEYS[k].fallback, keyCode(plain))) || others.find(x => (x.press ?? 'Normal') === (c.press ?? 'Normal'))?.key;
  if (by) return `The ${keyOwner(by)} key is the same. Change one of them.`;
  const view = snapViewsOf(profile).find(v => v.slot === slotOf(path));
  if ((view?.hold || path === 'headPivotHold') && (c.press ?? 'Normal') === 'Normal' && others.some(x => PRESS_NAMES[x.press])) return `Another function has a long or double press of the same buttons, so ${view ? 'this view shows' : 'this works'} only for an instant. Give it buttons of its own.`;
  return '';
}
/** Their lines on Home: how they are set, and a key that is missing. */
function headViewSummary(id, p) {
  const unset = path => !combinations.some(c => c.key === path), views = snapViewsOf(p), on = groupOn(id, p);
  if (id === 'pivot') return !on ? UI.groups.pivot.line : `Sideways ×${num(p.pivotYawMultiplier)}, up and down ×${num(p.pivotPitchMultiplier)}${p.pivotAtStart ? ' · on when DCS starts' : unset('headPivot') && unset('headPivotHold') ? ' · no key yet' : ''}`;
  if (!views.length) return 'Add a view first. Its key then shows it.';
  const without = views.filter(v => unset('headSnapView'+v.slot)).length;
  return !on ? UI.groups.snapviews.line : `${views.length} view${views.length === 1 ? '' : 's'}${without ? ` · ${without} without a key` : ''}`;
}
const keyOwner = path => isHeadKey(path) ? headKeyName(path) : HOTKEYS[path].name;

const keyRow = path => `<div class="hotkey-row"><div class="hotkey-line"><data class="hotkey-value" id="headkey-${path}" role="group"></data><button type="button" class="button secondary hotkey-combo" id="headbind-${path}" data-head-key="${path}" title="Assign keys, joystick buttons or both">Bind</button></div><span class="hotkey-note warn" id="headnote-${path}" role="status"></span></div>`;
function showHeadKey(path, title) {
  const box = $('headkey-'+path); if (!box) return;
  const bound = combinations.some(c => c.key === path), html = `<kbd>${escape(headKeyText(path))}</kbd>`; if (box.innerHTML !== html) box.innerHTML = html;
  box.classList.toggle('unset',!bound); box.setAttribute('aria-label',title); $('headnote-'+path).textContent = headKeyNote(path);
  const bind = $('headbind-'+path); bind.disabled = busy; bind.setAttribute('aria-label','Bind: '+title);
}
const snapCard = slot => `<div class="snap-view" data-slot="${slot}" role="group" id="snap-${slot}">
  <div class="snap-head"><input type="text" class="snap-label" data-snap="label" maxlength="${SNAP_LABEL_MAX}" placeholder="Snap view ${slot}" aria-label="Name" spellcheck="false" autocomplete="off">${keyRow('headSnapView'+slot)}</div>
  <div class="snap-values">${SNAP_NUMBERS.map(([prop,name,,,,unit,help]) => `<label${help ? ` title="${help}"` : ''}><span>${name}</span><span class="snap-number"><input type="text" inputmode="decimal" class="number-input" data-snap="${prop}" autocomplete="off" spellcheck="false"><span class="number-unit">${unit}</span></span></label>`).join('')}</div>
  <div class="snap-foot"><label><input type="checkbox" data-snap="hold"> Only while its key is held</label><button type="button" class="button quiet" data-snap-delete>Delete</button></div></div>`;
/** Called whenever something changed. The cards are built again only when a view came or went, so the field in use keeps the focus. */
function renderHeadView() {
  if (!profile) return;
  HEAD_KEY_ROWS.forEach(([path,name]) => showHeadKey(path, name+' key'));
  const box = $('snapViews'), views = snapViewsOf(profile), slots = views.map(v => v.slot).join();
  if (box.dataset.slots !== slots) { box.dataset.slots = slots; box.innerHTML = views.map(v => snapCard(v.slot)).join(''); }
  views.forEach(v => {
    const card = $('snap-'+v.slot); card.setAttribute('aria-label',snapName(v));
    card.querySelectorAll('[data-snap]').forEach(input => {
      input.disabled = busy; const value = v[input.dataset.snap] ?? SNAP_DEFAULT[input.dataset.snap];
      if (input.type === 'checkbox') input.checked = value; else if (input !== document.activeElement) input.value = typeof value === 'number' ? num(value) : value;
    });
    card.querySelector('[data-snap-delete]').disabled = busy; card.querySelector('[data-snap-delete]').setAttribute('aria-label','Delete '+snapName(v));
    showHeadKey('headSnapView'+v.slot, snapName(v)+' key');
  });
  $('snapEmpty').hidden = views.length > 0; $('snapAdd').disabled = busy || views.length >= SNAP_MAX;
  $('snapAdd').title = views.length >= SNAP_MAX ? `There are ${SNAP_MAX} already.` : '';
}
function addSnapView() {
  const views = snapViewsOf(profile), free = Array.from({length:SNAP_MAX},(_,i) => i+1).filter(n => !views.some(v => v.slot === n));
  // A number that has a key belongs to a view of another preset, or to one that was deleted: taken last.
  const slot = free.find(n => !combinations.some(c => slotOf(c.key) === n)) ?? free[0]; if (!slot || busy) return;
  // The first one turns them on: that is what it is added for.
  if (!views.length) { profile.snapViews = true; showProfile(['snapViews']); }
  profile.snapViewList = [...clone(views), {slot, ...SNAP_DEFAULT}]; change();
  $('snap-'+slot).querySelector('.snap-label').focus();
}
function deleteSnapView(slot) {
  if (busy) return; const at = snapViewsOf(profile).findIndex(v => v.slot === slot), view = snapViewsOf(profile)[at]; if (!view) return;
  const before = {profile:clone(profile), dcs, options, combinations:clone(combinations)};
  // Its key stays in the file: another preset can have a view with this number, and without the view it does nothing.
  profile.snapViewList = snapViewsOf(profile).filter(v => v.slot !== slot); change();
  const left = snapViewsOf(profile), next = left[Math.min(at, left.length-1)]; (next ? $('snap-'+next.slot).querySelector('.snap-label') : $('snapAdd')).focus();
  say(snapName(view)+' deleted.',() => { undoSteps.pop(); shownProfile = null; takeSettings(before); });
}
function editSnapView(slot, input) {
  const prop = input.dataset.snap, view = snapViewsOf(profile).find(v => v.slot === slot); if (!view) return;
  let value = input.type === 'checkbox' ? input.checked : input.value.trim();
  const range = SNAP_NUMBERS.find(([p]) => p === prop);
  if (range) {
    // What is no number is not taken, and one out of the range is brought into it: the field then shows what is kept.
    const typed = value === '' ? NaN : Number(value.replace(',','.').replace('−','-'));
    value = Number.isFinite(typed) ? Number(Math.min(range[3], Math.max(range[2], typed)).toFixed(2)) : view[prop];
    input.value = num(value);
  } else if (prop === 'label') input.value = value = value.slice(0, SNAP_LABEL_MAX);
  if (value === view[prop]) return;
  profile.snapViewList = snapViewsOf(profile).map(v => v.slot === slot ? {...v, [prop]:value} : v); change();
}
/** One view as a word for the list of changes. */
function snapViewText(v) {
  const place = [v.rightCm, v.upCm, v.forwardCm];
  return `${snapName(v)} ${num(v.yaw)}°/${num(v.pitch)}°${place.some(Boolean) ? ` ${place.map(num).join('/')} cm` : ''}${v.transitionSeconds === SNAP_DEFAULT.transitionSeconds ? '' : ` ${num(v.transitionSeconds)} s`}${v.hold ? ' held' : ''}`;
}
/** What layout.js calls describeProp, for what is no row of its own; null for anything else. */
function describeHeadView(prop) {
  if (prop === 'snapViewList') return {key:prop, name:'Your snap views', group:'snapviews', props:[prop], text:p => snapViewsOf(p).map(snapViewText).join(', ') || 'None'};
  if (isHeadKey(prop)) return {key:prop, name:headKeyName(prop)+' key', group:slotOf(prop) === null ? 'pivot' : 'snapviews', props:[prop], text:() => headKeyText(prop)};
  return null;
}
function initializeHeadView() {
  $('pivotKeys').innerHTML = HEAD_KEY_ROWS.map(([path,name,help]) => `<div class="setting"><div class="setting-text"><div class="setting-title"><span class="setting-label">${name} key</span></div><div class="setting-help"><p>${help}</p></div></div><div class="setting-control">${keyRow(path)}</div></div>`).join('');
  $('snapAdd').addEventListener('click',addSnapView);
  $('snapViews').addEventListener('change',e => { const input = e.target.closest('[data-snap]'); if (input && !busy) editSnapView(Number(input.closest('[data-slot]').dataset.slot), input); });
  $('snapViews').addEventListener('click',e => { const b = e.target.closest('[data-snap-delete]'); if (b) deleteSnapView(Number(b.closest('[data-slot]').dataset.slot)); });
  document.addEventListener('click',e => { const b = e.target.closest('[data-head-key]'); if (b && !b.disabled && !busy) window.comboEditor.open({path:b.dataset.headKey, title:headKeyName(b.dataset.headKey)+' key', head:true, input:{value:''}}); });
}
