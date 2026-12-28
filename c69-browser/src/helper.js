// Runs next to every page in a world of its own, which the page cannot see.
if (!globalThis.c69) globalThis.c69 = (() => {
	const say = o => globalThis.c69note && c69note(JSON.stringify(o));
	const active = () => {
		let e = document.activeElement;
		while (e && e.shadowRoot && e.shadowRoot.activeElement)
			e = e.shadowRoot.activeElement;
		return e;
	};
	const noText = /^(button|submit|reset|checkbox|radio|file|image|range|color|hidden)$/;
	const editable = e => e && (e.isContentEditable ||
		(e.localName === 'textarea' && !e.readOnly) ||
		(e.localName === 'input' && !noText.test(e.type) && !e.readOnly));

	// Animations only smear on E-Ink. They still run, to their end, at once.
	try {
		const s = new CSSStyleSheet();
		s.replaceSync('*,*::before,*::after{animation-duration:1ms!important;' +
			'animation-delay:0s!important;animation-iteration-count:1!important;' +
			'transition-duration:0s!important;transition-delay:0s!important;' +
			'scroll-behavior:auto!important;caret-color:transparent!important}');
		document.adoptedStyleSheets = [...document.adoptedStyleSheets, s];
	} catch (e) {}

	let clicked = 0, select = null;
	const report = () => say({ t: 'edit', on: !!editable(active()) });
	addEventListener('click', e => {
		if (!e.isTrusted) return;
		clicked = Date.now();
		setTimeout(report, 0);
	}, true);
	// Some search buttons focus their field a little later.
	addEventListener('focusin', () => {
		if (Date.now() - clicked < 1000) report();
	}, true);
	// Chromium's own list is a separate window, which nobody would see here.
	addEventListener('mousedown', e => {
		const s = e.isTrusted && e.composedPath()[0].closest?.('select');
		if (!s || s.disabled) return;
		e.preventDefault();
		select = s;
		say({ t: 'select', at: s.selectedIndex,
			options: [...s.options].slice(0, 200).map(o => o.label.slice(0, 80)) });
	}, true);

	const scrolls = (e, dy) => {
		const o = getComputedStyle(e).overflowY;
		return (o === 'auto' || o === 'scroll') && e.clientHeight > innerHeight / 3 &&
			(dy > 0 ? e.scrollTop + e.clientHeight < e.scrollHeight - 1 : e.scrollTop > 0);
	};
	const by = dy => {
		let e = document.elementFromPoint(innerWidth / 2, innerHeight / 2);
		while (e && e !== document.body && e !== document.documentElement && !scrolls(e, dy))
			e = e.parentElement || (e.getRootNode() || {}).host;
		if (!e || e === document.body) e = document.scrollingElement || document.documentElement;
		const was = e.scrollTop;
		e.scrollTop = was + dy;
		return e.scrollTop !== was;
	};
	const what = 'a[href],button,input,select,textarea,summary,label,[onclick],' +
		'[contenteditable=""],[contenteditable=true],[role=button],[role=link],' +
		'[role=tab],[role=menuitem],[role=checkbox],[role=option]';
	return {
		page: n => by(n * innerHeight * .88),
		by,
		choose(i) {
			const o = select && select.options[i];
			if (!o) return;
			if (select.multiple) o.selected = !o.selected;
			else select.selectedIndex = i;
			select.dispatchEvent(new Event('input', { bubbles: true }));
			select.dispatchEvent(new Event('change', { bubbles: true }));
		},
		reveal() {
			const e = active();
			if (e && e !== document.body) e.scrollIntoView({ block: 'center' });
		},
		leave() { const e = active(); if (e) e.blur(); },
		// Whatever can be opened and is really visible: x, y, w, h of each.
		links() {
			const out = [], seen = new Set();
			for (const e of document.querySelectorAll(what)) {
				if (e.disabled || e.type === 'hidden') continue;
				const r = [...e.getClientRects()].find(r => r.width > 3 && r.height > 3 &&
					r.top + r.height / 2 >= 0 && r.top + r.height / 2 < innerHeight &&
					r.left + r.width / 2 >= 0 && r.left + r.width / 2 < innerWidth);
				if (!r) continue;
				const h = document.elementFromPoint(r.left + r.width / 2, r.top + r.height / 2);
				if (!h || !(e.contains(h) || h.contains(e))) continue;
				if (h !== e && h.contains(e) && !h.closest('label')) continue;
				const b = [r.left, r.top, r.width, r.height].map(Math.round);
				const key = b.join();
				if (seen.has(key)) continue;
				seen.add(key);
				out.push(b);
				if (out.length === 200) break;
			}
			return out.sort((a, b) => Math.abs(a[1] - b[1]) > 8 ? a[1] - b[1] : a[0] - b[0]);
		},
	};
})();
