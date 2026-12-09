/* SPDX-License-Identifier: MIT
 *
 * pocketfox_jsdom_prelude.js - the JavaScript half of pocketfox_jsdom.c
 *
 * Compiled once per page by pf_jsdom_new(). It is one function expression:
 * it receives N (the native primitives, all of which take the node as
 * 'this') and G (the global object), builds the browser objects on G and
 * returns the hooks the C side calls. Page scripts never see N.
 *
 * After editing, regenerate pocketfox_jsdom_prelude.h:
 *     sh tools/gen_jsdom_prelude.sh
 */
(function (N, G) {
'use strict';

var doc;                                   /* the document wrapper */
var readyState = 'loading';
var t0 = Date.now();

function hide(obj, key, value) {
    Object.defineProperty(obj, key, { value: value, writable: true,
        enumerable: false, configurable: true });
    return value;
}
function getter(P, name, get) {
    Object.defineProperty(P, name, { get: get, enumerable: true,
        configurable: true });
}
function accessor(P, name, get, set) {
    Object.defineProperty(P, name, { get: get, set: set, enumerable: true,
        configurable: true });
}
function method(P, name, fn) {
    Object.defineProperty(P, name, { value: fn, writable: true,
        enumerable: false, configurable: true });
}
function attr(el, name) { return N.getAttribute.call(el, name); }
function setAttr(el, name, v) { N.setAttribute.call(el, name, String(v)); }
function hasAttr(el, name) { return N.hasAttribute.call(el, name); }
function tagOf(n) { return N.localName.call(n); }
function isNode(o) {
    return o !== null && typeof o === 'object' && o instanceof Node;
}
function isElement(o) { return isNode(o) && N.nodeType.call(o) === 1; }
function inherit(C, P) {
    C.prototype = Object.create(P.prototype, { constructor: { value: C,
        writable: true, configurable: true } });
    Object.setPrototypeOf(C, P);
}
function illegal() { throw new TypeError('Illegal constructor'); }

function DOMException(message, name) {
    var e = new Error(message === undefined ? '' : String(message));
    Object.setPrototypeOf(e, DOMException.prototype);
    hide(e, 'name', name === undefined ? 'Error' : String(name));
    return e;
}
inherit(DOMException, Error);

function formatError(e) {
    var s;
    try {
        s = String(e);
        if (e && typeof e === 'object' && typeof e.stack === 'string' &&
            e.stack)
            s += '\n' + e.stack.replace(/\s+$/, '');
    } catch (x) { s = 'exception (no string form)'; }
    return s;
}
function report(e) {
    N.consoleError('Uncaught ' + formatError(e));
    try {
        if (typeof G.onerror === 'function')
            G.onerror(String(e), '', 0, 0, e);
    } catch (x) { /* an onerror that throws is ignored */ }
}

/* ------------------------------------------------------------------ */
/* URLs                                                                */

var URL_RE = /^(?:([a-zA-Z][a-zA-Z0-9+.\-]*):)?(?:\/\/([^\/?#]*))?([^?#]*)(\?[^#]*)?(#[\s\S]*)?$/;
var DEFAULT_PORTS = { 'http:': '80', 'https:': '443', 'ftp:': '21' };

function dotSegments(path) {
    var out = [], parts = path.split('/'), i, p;
    for (i = 0; i < parts.length; i++) {
        p = parts[i];
        if (p === '..') { if (out.length > 1) out.pop(); }
        else if (p !== '.') out.push(p);
        if ((p === '.' || p === '..') && i === parts.length - 1) out.push('');
    }
    return out.join('/');
}

/* Split an absolute URL into its parts, or return null. */
function splitURL(s) {
    var m = URL_RE.exec(s), u, at, auth, colon;
    if (!m || !m[1]) return null;
    u = { protocol: m[1].toLowerCase() + ':', username: '', password: '',
          hostname: '', port: '', pathname: m[3] || '', search: m[4] || '',
          hash: m[5] || '', hier: m[2] !== undefined };
    if (u.search === '?') u.search = '';
    if (u.hash === '#') u.hash = '';
    if (u.hier) {
        auth = m[2];
        at = auth.lastIndexOf('@');
        if (at >= 0) {
            u.username = auth.slice(0, at);
            auth = auth.slice(at + 1);
            colon = u.username.indexOf(':');
            if (colon >= 0) {
                u.password = u.username.slice(colon + 1);
                u.username = u.username.slice(0, colon);
            }
        }
        colon = auth.lastIndexOf(':');
        if (colon >= 0 && auth.indexOf(']', colon) < 0) {
            u.port = auth.slice(colon + 1);
            auth = auth.slice(0, colon);
        }
        u.hostname = auth.toLowerCase();
        if (u.port === DEFAULT_PORTS[u.protocol]) u.port = '';
        if (u.pathname === '') u.pathname = '/';
        u.pathname = dotSegments(u.pathname);
    }
    return u;
}
function hostOf(u) { return u.hostname + (u.port ? ':' + u.port : ''); }
function originOf(u) {
    /* for display (location.origin) only; requests are judged in C */
    if (!u.hier || (u.protocol !== 'http:' && u.protocol !== 'https:'))
        return 'null';
    return u.protocol + '//' + hostOf(u);
}
function joinURL(u) {
    var s = u.protocol;
    if (u.hier) {
        s += '//';
        if (u.username || u.password)
            s += u.username + (u.password ? ':' + u.password : '') + '@';
        s += hostOf(u);
    }
    return s + u.pathname + u.search + u.hash;
}
/* Resolve ref against an absolute base; returns a split URL or null. */
function resolveURL(ref, base) {
    var b, m, u, i;
    ref = String(ref).replace(/^[\s\0]+|[\s\0]+$/g, '').replace(/[\t\n\r]/g, '');
    u = splitURL(ref);
    if (u && (u.hier || !base)) return u;
    b = (typeof base === 'string') ? splitURL(base) : base;
    if (u) {
        /* "http:foo" style or a non-hierarchical scheme */
        if (!b || u.protocol !== b.protocol || !b.hier) return u;
        ref = ref.slice(u.protocol.length);
    }
    if (!b) return null;
    if (!b.hier) return ref.charAt(0) === '#'
        ? splitURL(joinURL(b).replace(/#[\s\S]*$/, '') + ref) : null;
    m = URL_RE.exec(ref);
    if (!m) return null;
    if (m[2] !== undefined)
        return splitURL(b.protocol + ref);
    u = { protocol: b.protocol, username: b.username, password: b.password,
          hostname: b.hostname, port: b.port, hier: true,
          pathname: b.pathname, search: b.search, hash: m[5] || '' };
    if (m[3] === '') {
        if (m[4] !== undefined) u.search = m[4];
    } else {
        if (m[3].charAt(0) === '/') {
            u.pathname = m[3];
        } else {
            i = b.pathname.lastIndexOf('/');
            u.pathname = b.pathname.slice(0, i + 1) + m[3];
        }
        u.pathname = dotSegments(u.pathname);
        u.search = m[4] || '';
    }
    if (u.search === '?') u.search = '';
    if (u.hash === '#') u.hash = '';
    return u;
}

var pageURL = splitURL(N.baseUrl) || splitURL('about:blank');
var baseURL = null;                        /* <base href>, looked up lazily */
function docBase() {
    var b, h;
    if (baseURL === null) {
        baseURL = pageURL;
        b = doc && N.querySelector.call(doc, 'base[href]');
        if (b) {
            h = resolveURL(attr(b, 'href'), pageURL);
            if (h) baseURL = h;
        }
    }
    return baseURL;
}
function absURL(ref) {
    var u = resolveURL(ref, docBase());
    return u ? joinURL(u) : String(ref);
}

function encodeForm(s) {
    return encodeURIComponent(s).replace(/%20/g, '+')
        .replace(/[!'()~]/g, function (c) {
            return '%' + c.charCodeAt(0).toString(16).toUpperCase();
        });
}
function decodeForm(s) {
    s = s.replace(/\+/g, ' ');
    try { return decodeURIComponent(s); } catch (e) { return s; }
}

function URLSearchParams(init) {
    var list = [], i, k, p, eq;
    hide(this, '_l', list);
    hide(this, '_url', null);
    if (init === undefined || init === null) return;
    if (typeof init === 'object' && !(init instanceof URLSearchParams)) {
        if (Array.isArray(init)) {
            for (i = 0; i < init.length; i++)
                list.push([String(init[i][0]), String(init[i][1])]);
        } else {
            for (k in init)
                if (Object.prototype.hasOwnProperty.call(init, k))
                    list.push([k, String(init[k])]);
        }
        return;
    }
    init = String(init);
    if (init.charAt(0) === '?') init = init.slice(1);
    p = init.split('&');
    for (i = 0; i < p.length; i++) {
        if (p[i] === '') continue;
        eq = p[i].indexOf('=');
        if (eq < 0) list.push([decodeForm(p[i]), '']);
        else list.push([decodeForm(p[i].slice(0, eq)),
                        decodeForm(p[i].slice(eq + 1))]);
    }
}
(function (P) {
    function changed(sp) {
        var s;
        if (sp._url) { s = sp.toString(); sp._url._u.search = s ? '?' + s : ''; }
    }
    method(P, 'append', function (k, v) {
        this._l.push([String(k), String(v)]); changed(this); });
    method(P, 'delete', function (k) {
        var l = this._l, i;
        k = String(k);
        for (i = l.length - 1; i >= 0; i--) if (l[i][0] === k) l.splice(i, 1);
        changed(this);
    });
    method(P, 'get', function (k) {
        var l = this._l, i;
        k = String(k);
        for (i = 0; i < l.length; i++) if (l[i][0] === k) return l[i][1];
        return null;
    });
    method(P, 'getAll', function (k) {
        k = String(k);
        return this._l.filter(function (e) { return e[0] === k; })
            .map(function (e) { return e[1]; });
    });
    method(P, 'has', function (k) { return this.get(k) !== null; });
    method(P, 'set', function (k, v) {
        var l = this._l, i, done = false;
        k = String(k); v = String(v);
        for (i = 0; i < l.length; i++) {
            if (l[i][0] !== k) continue;
            if (done) { l.splice(i--, 1); } else { l[i][1] = v; done = true; }
        }
        if (!done) l.push([k, v]);
        changed(this);
    });
    method(P, 'forEach', function (fn, self) {
        var l = this._l.slice(), i;
        for (i = 0; i < l.length; i++) fn.call(self, l[i][1], l[i][0], this);
    });
    method(P, 'keys', function () {
        return this._l.map(function (e) { return e[0]; }).values(); });
    method(P, 'values', function () {
        return this._l.map(function (e) { return e[1]; }).values(); });
    method(P, 'entries', function () {
        return this._l.map(function (e) { return [e[0], e[1]]; }).values(); });
    method(P, Symbol.iterator, P.entries);
    method(P, 'toString', function () {
        return this._l.map(function (e) {
            return encodeForm(e[0]) + '=' + encodeForm(e[1]); }).join('&');
    });
})(URLSearchParams.prototype);

function URL(url, base) {
    var b = null, u;
    if (!(this instanceof URL))
        throw new TypeError("Failed to construct 'URL': use new");
    if (base !== undefined) {
        b = resolveURL(String(base), null);
        if (!b) throw new TypeError('Invalid base URL');
    }
    u = resolveURL(String(url), b);
    if (!u) throw new TypeError('Invalid URL');
    hide(this, '_u', u);
    hide(this, '_sp', null);
}
/* The location-like accessors, shared by URL, location and <a>. 'get'
 * returns the split URL of 'this'; 'set' stores a changed one. */
function urlProps(P, get, set) {
    function prop(name, read, write) {
        accessor(P, name, function () { return read(get(this)); },
            function (v) {
                var u = get(this), c = {}, k;
                for (k in u) c[k] = u[k];
                write(c, String(v));
                set(this, c);
            });
    }
    accessor(P, 'href', function () { return joinURL(get(this)); },
        function (v) {
            var u = resolveURL(String(v), get(this));
            if (u) set(this, u);
        });
    getter(P, 'origin', function () { return originOf(get(this)); });
    prop('protocol', function (u) { return u.protocol; },
        function (u, v) { u.protocol = v.replace(/:.*$/, '').toLowerCase() + ':'; });
    prop('host', hostOf, function (u, v) {
        var i = v.lastIndexOf(':');
        if (i >= 0) { u.port = v.slice(i + 1); v = v.slice(0, i); }
        u.hostname = v.toLowerCase();
    });
    prop('hostname', function (u) { return u.hostname; },
        function (u, v) { u.hostname = v.toLowerCase(); });
    prop('port', function (u) { return u.port; },
        function (u, v) { u.port = v; });
    prop('pathname', function (u) { return u.pathname; },
        function (u, v) {
            u.pathname = (u.hier && v.charAt(0) !== '/') ? '/' + v : v; });
    prop('search', function (u) { return u.search; },
        function (u, v) {
            u.search = (v === '' || v === '?') ? ''
                : (v.charAt(0) === '?' ? v : '?' + v); });
    prop('hash', function (u) { return u.hash; },
        function (u, v) {
            u.hash = (v === '' || v === '#') ? ''
                : (v.charAt(0) === '#' ? v : '#' + v); });
    prop('username', function (u) { return u.username; },
        function (u, v) { u.username = v; });
    prop('password', function (u) { return u.password; },
        function (u, v) { u.password = v; });
}
urlProps(URL.prototype, function (o) { return o._u; },
    function (o, u) { o._u = u; if (o._sp) o._sp = null; });
getter(URL.prototype, 'searchParams', function () {
    if (!this._sp) {
        this._sp = new URLSearchParams(this._u.search);
        this._sp._url = this;
    }
    return this._sp;
});
method(URL.prototype, 'toString', function () { return joinURL(this._u); });
method(URL.prototype, 'toJSON', function () { return joinURL(this._u); });

/* ------------------------------------------------------------------ */
/* events                                                              */

var S_LISTEN = Symbol('listeners');
var S_HANDLERS = Symbol('handlers');
var S_COMPILED = Symbol('compiled');
var S_STOP = Symbol('stop');
var S_STOPNOW = Symbol('stopNow');
var S_PASSIVE = Symbol('passive');
var S_BUSY = Symbol('dispatching');
var S_PATH = Symbol('path');

function Event(type, init) {
    if (!(this instanceof Event))
        throw new TypeError("Failed to construct 'Event': use new");
    if (arguments.length < 1)
        throw new TypeError("Failed to construct 'Event': type required");
    this.type = String(type);
    this.bubbles = !!(init && init.bubbles);
    this.cancelable = !!(init && init.cancelable);
    this.composed = !!(init && init.composed);
    this.defaultPrevented = false;
    this.target = null;
    this.srcElement = null;
    this.currentTarget = null;
    this.eventPhase = 0;
    this.isTrusted = false;
    this.timeStamp = Date.now() - t0;
    hide(this, S_STOP, false);
    hide(this, S_STOPNOW, false);
    hide(this, S_PASSIVE, false);
    hide(this, S_BUSY, false);
    hide(this, S_PATH, []);
}
Event.NONE = 0; Event.CAPTURING_PHASE = 1; Event.AT_TARGET = 2;
Event.BUBBLING_PHASE = 3;
(function (P) {
    P.NONE = 0; P.CAPTURING_PHASE = 1; P.AT_TARGET = 2; P.BUBBLING_PHASE = 3;
    method(P, 'preventDefault', function () {
        if (this.cancelable && !this[S_PASSIVE]) this.defaultPrevented = true;
    });
    method(P, 'stopPropagation', function () { this[S_STOP] = true; });
    method(P, 'stopImmediatePropagation', function () {
        this[S_STOP] = true; this[S_STOPNOW] = true; });
    method(P, 'composedPath', function () { return this[S_PATH].slice(); });
    method(P, 'initEvent', function (type, bubbles, cancelable) {
        if (this[S_BUSY]) return;
        this.type = String(type);
        this.bubbles = !!bubbles;
        this.cancelable = !!cancelable;
        this.defaultPrevented = false;
    });
    accessor(P, 'returnValue', function () { return !this.defaultPrevented; },
        function (v) { if (!v) this.preventDefault(); });
    accessor(P, 'cancelBubble', function () { return this[S_STOP]; },
        function (v) { if (v) this[S_STOP] = true; });
})(Event.prototype);

/* Event subclasses: 'fields' are copied from the init dictionary. */
function defEvent(name, Parent, fields) {
    var keys = Object.keys(fields);
    var C = function (type, init) {
        var i, k;
        if (!(this instanceof C))
            throw new TypeError("Failed to construct '" + name + "': use new");
        Parent.call(this, type, init);
        for (i = 0; i < keys.length; i++) {
            k = keys[i];
            this[k] = (init && init[k] !== undefined) ? init[k] : fields[k];
        }
    };
    Object.defineProperty(C, 'name', { value: name });
    inherit(C, Parent);
    G[name] = C;
    return C;
}
var CustomEvent = defEvent('CustomEvent', Event, { detail: null });
method(CustomEvent.prototype, 'initCustomEvent',
    function (type, bubbles, cancelable, detail) {
        this.initEvent(type, bubbles, cancelable);
        this.detail = detail === undefined ? null : detail;
    });
var UIEvent = defEvent('UIEvent', Event, { view: null, detail: 0 });
var MouseEvent = defEvent('MouseEvent', UIEvent, { screenX: 0, screenY: 0,
    clientX: 0, clientY: 0, pageX: 0, pageY: 0, ctrlKey: false,
    shiftKey: false, altKey: false, metaKey: false, button: 0, buttons: 0,
    relatedTarget: null });
method(MouseEvent.prototype, 'initMouseEvent',
    function (type, bubbles, cancelable) {
        this.initEvent(type, bubbles, cancelable); });
defEvent('KeyboardEvent', UIEvent, { key: '', code: '', keyCode: 0,
    charCode: 0, which: 0, ctrlKey: false, shiftKey: false, altKey: false,
    metaKey: false, repeat: false });
defEvent('FocusEvent', UIEvent, { relatedTarget: null });
defEvent('InputEvent', UIEvent, { data: null, inputType: '' });
var ErrorEvent = defEvent('ErrorEvent', Event, { message: '', filename: '',
    lineno: 0, colno: 0, error: null });
var ProgressEvent = defEvent('ProgressEvent', Event,
    { lengthComputable: false, loaded: 0, total: 0 });
defEvent('HashChangeEvent', Event, { oldURL: '', newURL: '' });
defEvent('PopStateEvent', Event, { state: null });
defEvent('StorageEvent', Event, { key: null, oldValue: null, newValue: null,
    url: '', storageArea: null });

function EventTarget() {}

/* Events whose handler on <body> really belongs to the window. */
var WINDOW_EVENTS = { load: 1, unload: 1, beforeunload: 1, resize: 1,
    scroll: 1, hashchange: 1, popstate: 1, storage: 1, pageshow: 1,
    pagehide: 1 };

function compileHandler(obj, type, src) {
    var cache = obj[S_COMPILED] || hide(obj, S_COMPILED, {});
    var c = cache[type];
    if (c && c.src === src) return c.fn;
    c = cache[type] = { src: src, fn: null };
    try {
        /* an attribute handler sees the element's and the document's
           properties as variables, as in every browser */
        c.fn = Function('event',
            'with(document){with(this){' + src + '\n}}');
    } catch (e) { report(e); }
    return c.fn;
}
/* The on<type> handler of an object: the property if a script set one,
 * else the attribute, compiled on first use. */
function getHandler(obj, type) {
    var hs, src, body;
    if (obj === G) {
        hs = G['on' + type];
        if (typeof hs === 'function') return hs;
        if (hs === undefined && WINDOW_EVENTS[type] === 1) {
            body = N.body.call(doc);
            if (body) {
                src = attr(body, 'on' + type);
                if (src !== null) return compileHandler(body, type, src);
            }
        }
        return null;
    }
    hs = obj[S_HANDLERS];
    if (hs && type in hs) return hs[type];
    if (isElement(obj)) {
        if (WINDOW_EVENTS[type] === 1 && tagOf(obj) === 'body') return null;
        src = attr(obj, 'on' + type);
        if (src !== null) return compileHandler(obj, type, src);
    }
    return null;
}
function setHandler(obj, type, fn) {
    var hs = obj[S_HANDLERS] || hide(obj, S_HANDLERS, {});
    hs[type] = (typeof fn === 'function') ? fn : null;
}

function invoke(obj, ev, capture) {
    var h, r, m, list, i, l;
    ev.currentTarget = obj;
    if (capture !== true) {
        h = getHandler(obj, ev.type);
        if (typeof h === 'function') {
            try {
                r = h.call(obj === G ? G : obj, ev);
                if (r === false) ev.preventDefault();
            } catch (e) { report(e); }
            if (ev[S_STOPNOW]) return;
        }
    }
    m = obj[S_LISTEN];
    list = m && m[ev.type];
    if (!list) return;
    list = list.slice();
    for (i = 0; i < list.length; i++) {
        l = list[i];
        if (l.removed) continue;
        if (capture !== null && l.capture !== capture) continue;
        if (l.once) removeListener(obj, ev.type, l.fn, l.capture);
        ev[S_PASSIVE] = l.passive;
        try {
            if (typeof l.fn === 'function') l.fn.call(obj, ev);
            else if (l.fn && typeof l.fn.handleEvent === 'function')
                l.fn.handleEvent(ev);
        } catch (e) { report(e); }
        ev[S_PASSIVE] = false;
        if (ev[S_STOPNOW]) break;
    }
}

/* Returns true unless the event was cancelled. */
function dispatch(target, ev) {
    var path = [], n, i;
    if (ev[S_BUSY])
        throw new DOMException('The event is already being dispatched',
                               'InvalidStateError');
    ev[S_BUSY] = true;
    ev[S_STOP] = false;
    ev[S_STOPNOW] = false;
    ev.target = target;
    ev.srcElement = target;
    if (isNode(target)) {
        for (n = N.parentNode.call(target); n; n = N.parentNode.call(n))
            path.push(n);
        /* the tree's events reach the window, except "load" */
        if ((target === doc || path[path.length - 1] === doc) &&
            ev.type !== 'load')
            path.push(G);
    }
    ev[S_PATH] = [target].concat(path);
    ev.eventPhase = 1;
    for (i = path.length - 1; i >= 0 && !ev[S_STOP]; i--)
        invoke(path[i], ev, true);
    if (!ev[S_STOP]) {
        ev.eventPhase = 2;
        invoke(target, ev, null);
    }
    if (ev.bubbles) {
        ev.eventPhase = 3;
        for (i = 0; i < path.length && !ev[S_STOP]; i++)
            invoke(path[i], ev, false);
    }
    ev.eventPhase = 0;
    ev.currentTarget = null;
    ev[S_BUSY] = false;
    ev[S_PATH] = [];
    return !ev.defaultPrevented;
}

function removeListener(obj, type, fn, capture) {
    var m = obj[S_LISTEN], list = m && m[type], i;
    if (!list) return;
    for (i = 0; i < list.length; i++) {
        if (list[i].fn === fn && list[i].capture === capture) {
            list[i].removed = true;
            list.splice(i, 1);
            return;
        }
    }
}
function etAdd(type, fn, opts) {
    var self = (this === undefined || this === null) ? G : this;
    var capture, m, list, i;
    if (fn === null || fn === undefined) return;
    if (typeof fn !== 'function' && typeof fn !== 'object') return;
    type = String(type);
    capture = (typeof opts === 'boolean') ? opts : !!(opts && opts.capture);
    m = self[S_LISTEN] || hide(self, S_LISTEN, Object.create(null));
    list = m[type] || (m[type] = []);
    for (i = 0; i < list.length; i++)
        if (list[i].fn === fn && list[i].capture === capture) return;
    list.push({ fn: fn, capture: capture, removed: false,
        once: !!(opts && typeof opts === 'object' && opts.once),
        passive: !!(opts && typeof opts === 'object' && opts.passive) });
}
function etRemove(type, fn, opts) {
    var self = (this === undefined || this === null) ? G : this;
    removeListener(self, String(type), fn,
        (typeof opts === 'boolean') ? opts : !!(opts && opts.capture));
}
function etDispatch(ev) {
    var self = (this === undefined || this === null) ? G : this;
    if (!(ev instanceof Event))
        throw new TypeError('dispatchEvent: argument is not an Event');
    return dispatch(self, ev);
}
method(EventTarget.prototype, 'addEventListener', etAdd);
method(EventTarget.prototype, 'removeEventListener', etRemove);
method(EventTarget.prototype, 'dispatchEvent', etDispatch);

function onProps(P, names) {
    names.forEach(function (type) {
        accessor(P, 'on' + type,
            function () { return getHandler(this, type); },
            function (fn) { setHandler(this, type, fn); });
    });
}
var ELEMENT_EVENTS = ['click', 'dblclick', 'mousedown', 'mouseup',
    'mouseover', 'mouseout', 'mousemove', 'mouseenter', 'mouseleave',
    'contextmenu', 'keydown', 'keyup', 'keypress', 'focus', 'blur',
    'change', 'input', 'submit', 'reset', 'select', 'load', 'error',
    'abort', 'scroll', 'wheel', 'touchstart', 'touchend', 'touchmove',
    'readystatechange', 'DOMContentLoaded'];

/* ------------------------------------------------------------------ */
/* nodes                                                               */

function Node() { illegal(); }
inherit(Node, EventTarget);
function Element() { illegal(); }
inherit(Element, Node);
function HTMLElement() { illegal(); }
inherit(HTMLElement, Element);
function CharacterData() { illegal(); }
inherit(CharacterData, Node);
function Text() { illegal(); }
inherit(Text, CharacterData);
function Comment() { illegal(); }
inherit(Comment, CharacterData);
function Document() { illegal(); }
inherit(Document, Node);
function DocumentFragment() { illegal(); }
inherit(DocumentFragment, Node);
function DocumentType() { illegal(); }
inherit(DocumentType, Node);
function NodeList() { illegal(); }
NodeList.prototype = Object.create(Array.prototype, { constructor: {
    value: NodeList, writable: true, configurable: true } });
method(NodeList.prototype, 'item', function (i) {
    i = i >>> 0;
    return i < this.length ? this[i] : null;
});
method(NodeList.prototype, 'namedItem', function (name) {
    var i;
    for (i = 0; i < this.length; i++)
        if (attr(this[i], 'id') === name || attr(this[i], 'name') === name)
            return this[i];
    return null;
});

N.setProtos(HTMLElement.prototype, Text.prototype, Comment.prototype,
    Document.prototype, DocumentFragment.prototype, DocumentType.prototype,
    NodeList.prototype);
doc = N.document();

(function () {
    var NP = Node.prototype, i;
    var consts = { ELEMENT_NODE: 1, ATTRIBUTE_NODE: 2, TEXT_NODE: 3,
        CDATA_SECTION_NODE: 4, PROCESSING_INSTRUCTION_NODE: 7,
        COMMENT_NODE: 8, DOCUMENT_NODE: 9, DOCUMENT_TYPE_NODE: 10,
        DOCUMENT_FRAGMENT_NODE: 11 };
    var navs = ['parentNode', 'firstChild', 'lastChild', 'nextSibling',
        'previousSibling', 'parentElement', 'ownerDocument', 'nodeType',
        'nodeName', 'isConnected', 'childNodes'];
    for (i in consts) { Node[i] = consts[i]; NP[i] = consts[i]; }
    for (i = 0; i < navs.length; i++) getter(NP, navs[i], N[navs[i]]);
    accessor(NP, 'textContent', N.getText, N.setText);
    accessor(NP, 'nodeValue', N.getData, function (v) {
        if (N.getData.call(this) !== null) N.setData.call(this, v); });
    getter(NP, 'baseURI', function () { return joinURL(docBase()); });
    method(NP, 'hasChildNodes', N.hasChildNodes);
    method(NP, 'appendChild', N.appendChild);
    method(NP, 'insertBefore', N.insertBefore);
    method(NP, 'removeChild', N.removeChild);
    method(NP, 'replaceChild', N.replaceChild);
    method(NP, 'cloneNode', N.cloneNode);
    method(NP, 'contains', N.contains);
    method(NP, 'isSameNode', function (o) { return o === this; });
    method(NP, 'getRootNode', function () {
        var n = this, p;
        while ((p = N.parentNode.call(n))) n = p;
        return n;
    });
    method(NP, 'normalize', function () {});
    method(NP, 'compareDocumentPosition', function (o) {
        if (o === this) return 0;
        if (N.contains.call(this, o)) return 20;
        if (isNode(o) && N.contains.call(o, this)) return 10;
        return 1;
    });
})();

/* things given to append() & co: nodes stay, the rest becomes text */
function toNode(args) {
    var f, i;
    if (args.length === 1)
        return isNode(args[0]) ? args[0] : N.createTextNode(String(args[0]));
    f = N.createDocumentFragment();
    for (i = 0; i < args.length; i++)
        N.appendChild.call(f, isNode(args[i]) ? args[i]
            : N.createTextNode(String(args[i])));
    return f;
}
/* ParentNode / ChildNode mixins */
function parentMixin(P) {
    getter(P, 'children', N.children);
    getter(P, 'firstElementChild', N.firstElementChild);
    getter(P, 'lastElementChild', N.lastElementChild);
    getter(P, 'childElementCount', N.childElementCount);
    method(P, 'querySelector', N.querySelector);
    method(P, 'querySelectorAll', N.querySelectorAll);
    method(P, 'append', function () {
        if (arguments.length) N.appendChild.call(this, toNode(arguments)); });
    method(P, 'prepend', function () {
        if (arguments.length)
            N.insertBefore.call(this, toNode(arguments),
                                N.firstChild.call(this));
    });
    method(P, 'replaceChildren', function () {
        N.setText.call(this, '');
        if (arguments.length) N.appendChild.call(this, toNode(arguments));
    });
}
function childMixin(P) {
    method(P, 'remove', N.remove);
    getter(P, 'nextElementSibling', N.nextElementSibling);
    getter(P, 'previousElementSibling', N.previousElementSibling);
    method(P, 'before', function () {
        var p = N.parentNode.call(this);
        if (p && arguments.length)
            N.insertBefore.call(p, toNode(arguments), this);
    });
    method(P, 'after', function () {
        var p = N.parentNode.call(this);
        if (p && arguments.length)
            N.insertBefore.call(p, toNode(arguments),
                                N.nextSibling.call(this));
    });
    method(P, 'replaceWith', function () {
        var p = N.parentNode.call(this), next;
        if (!p) return;
        next = N.nextSibling.call(this);
        N.remove.call(this);
        if (arguments.length) N.insertBefore.call(p, toNode(arguments), next);
    });
}
parentMixin(Element.prototype);
parentMixin(Document.prototype);
parentMixin(DocumentFragment.prototype);
childMixin(Element.prototype);
childMixin(CharacterData.prototype);
childMixin(DocumentType.prototype);

(function (P) {
    accessor(P, 'data', N.getData, N.setData);
    getter(P, 'length', function () { return N.getData.call(this).length; });
    method(P, 'appendData', function (s) {
        N.setData.call(this, N.getData.call(this) + s); });
})(CharacterData.prototype);
getter(Text.prototype, 'wholeText', N.getData);
getter(DocumentType.prototype, 'name', N.nodeName);
method(DocumentFragment.prototype, 'getElementById', function (id) {
    return N.querySelector.call(this, '#' + cssEscape(id)); });

function cssEscape(s) {
    return String(s).replace(/[^a-zA-Z0-9_\-\u00a0-\uffff]/g, function (c) {
        return '\\' + c.charCodeAt(0).toString(16) + ' '; })
        .replace(/^(-?)([0-9])/, function (m, a, d) {
            return a + '\\3' + d + ' '; });
}
function byClass(root, names) {
    var sel = String(names).split(/\s+/).filter(Boolean)
        .map(function (c) { return '.' + cssEscape(c); }).join('');
    if (!sel) return N.querySelectorAll.call(root, ':not(*)');
    return N.querySelectorAll.call(root, sel);
}

/* ---- style: a live view of the style attribute --------------------- */

function cssName(k) {
    if (k === 'cssFloat') return 'float';
    if (k.indexOf('-') >= 0) return k.toLowerCase();
    k = k.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); });
    return /^(webkit|moz|ms|o)-/.test(k) ? '-' + k : k;
}
function jsName(k) {
    if (k === 'float') return 'cssFloat';
    return k.replace(/^-/, '').replace(/-([a-z])/g,
        function (m, c) { return c.toUpperCase(); });
}
function parseStyle(text) {
    var map = new Map(), parts = [], depth = 0, q = '', start = 0, i, c, p, k;
    for (i = 0; i < text.length; i++) {
        c = text.charAt(i);
        if (q) { if (c === '\\') i++; else if (c === q) q = ''; }
        else if (c === '"' || c === "'") q = c;
        else if (c === '(') depth++;
        else if (c === ')') { if (depth > 0) depth--; }
        else if (c === ';' && depth === 0) {
            parts.push(text.slice(start, i));
            start = i + 1;
        }
    }
    parts.push(text.slice(start));
    for (i = 0; i < parts.length; i++) {
        p = parts[i].indexOf(':');
        if (p < 0) continue;
        k = parts[i].slice(0, p).trim().toLowerCase();
        c = parts[i].slice(p + 1).trim();
        if (k && c) { map.delete(k); map.set(k, c); }
    }
    return map;
}
var STYLE_API = { cssText: 1, length: 1, getPropertyValue: 1, setProperty: 1,
    removeProperty: 1, getPropertyPriority: 1, item: 1, parentRule: 1 };
function makeStyle(el) {
    var src = null, map = null;
    function load() {
        var a = attr(el, 'style') || '';
        if (a !== src) { src = a; map = parseStyle(a); }
        return map;
    }
    function store() {
        var out = [];
        map.forEach(function (v, k) { out.push(k + ': ' + v + ';'); });
        src = out.join(' ');
        if (src === '' && !hasAttr(el, 'style')) return;
        setAttr(el, 'style', src);
    }
    function put(name, value, prio) {
        load();
        value = (value === null || value === undefined) ? ''
            : String(value).trim();
        if (value === '') {
            if (!map.delete(name)) return;
        } else {
            if (prio) value += ' !important';
            if (map.get(name) === value) return;
            map.set(name, value);
        }
        store();
    }
    var api = {
        getPropertyValue: function (n) {
            var v = load().get(String(n).toLowerCase());
            return v === undefined ? '' : v.replace(/\s*!important$/, '');
        },
        getPropertyPriority: function (n) {
            var v = load().get(String(n).toLowerCase());
            return v !== undefined && /!important$/.test(v) ? 'important' : '';
        },
        setProperty: function (n, v, prio) {
            put(String(n).toLowerCase(), v, prio === 'important'); },
        removeProperty: function (n) {
            var old = api.getPropertyValue(n);
            put(String(n).toLowerCase(), '');
            return old;
        },
        item: function (i) {
            return Array.from(load().keys())[i] || ''; }
    };
    return new Proxy({}, {
        get: function (t, key) {
            var v;
            if (typeof key !== 'string') return undefined;
            if (key === 'cssText') return attr(el, 'style') || '';
            if (key === 'length') return load().size;
            if (key === 'parentRule') return null;
            if (STYLE_API[key] === 1) return api[key];
            v = load().get(cssName(key));
            return v === undefined ? '' : v;
        },
        set: function (t, key, value) {
            if (typeof key !== 'string') return true;
            if (key === 'cssText') {
                setAttr(el, 'style', value === null ? '' : value);
                return true;
            }
            if (STYLE_API[key] === 1) return true;
            put(cssName(key), value);
            return true;
        },
        has: function (t, key) {
            return typeof key === 'string' &&
                (STYLE_API[key] === 1 || load().has(cssName(key)));
        },
        deleteProperty: function (t, key) {
            if (typeof key === 'string') put(cssName(key), '');
            return true;
        },
        ownKeys: function () {
            return Array.from(load().keys()).map(jsName); },
        getOwnPropertyDescriptor: function (t, key) {
            var v = (typeof key === 'string') ? load().get(cssName(key))
                : undefined;
            if (v === undefined) return undefined;
            return { value: v, writable: true, enumerable: true,
                     configurable: true };
        }
    });
}

/* ---- classList ------------------------------------------------------ */

function DOMTokenList(el) { hide(this, '_el', el); }
(function (P) {
    function tokens(l) {
        var c = attr(l._el, 'class');
        return c ? c.split(/[ \t\n\f\r]+/).filter(Boolean) : [];
    }
    function save(l, t) { setAttr(l._el, 'class', t.join(' ')); }
    function check(t) {
        t = String(t);
        if (t === '')
            throw new DOMException('The token must not be empty',
                                   'SyntaxError');
        if (/[ \t\n\f\r]/.test(t))
            throw new DOMException('The token must not contain whitespace',
                                   'InvalidCharacterError');
        return t;
    }
    method(P, 'contains', function (t) {
        return tokens(this).indexOf(String(t)) >= 0; });
    method(P, 'add', function () {
        var t = tokens(this), i, c, changed = false;
        for (i = 0; i < arguments.length; i++) {
            c = check(arguments[i]);
            if (t.indexOf(c) < 0) { t.push(c); changed = true; }
        }
        if (changed) save(this, t);
    });
    method(P, 'remove', function () {
        var t = tokens(this), i, k, changed = false;
        for (i = 0; i < arguments.length; i++) {
            k = t.indexOf(check(arguments[i]));
            if (k >= 0) { t.splice(k, 1); changed = true; }
        }
        if (changed) save(this, t);
    });
    method(P, 'toggle', function (name, force) {
        var t = tokens(this), k;
        name = check(name);
        k = t.indexOf(name);
        if (k >= 0) {
            if (force === true) return true;
            t.splice(k, 1); save(this, t);
            return false;
        }
        if (force === false) return false;
        t.push(name); save(this, t);
        return true;
    });
    method(P, 'replace', function (a, b) {
        var t = tokens(this), k = t.indexOf(check(a));
        b = check(b);
        if (k < 0) return false;
        if (t.indexOf(b) >= 0) t.splice(k, 1); else t[k] = b;
        save(this, t);
        return true;
    });
    method(P, 'item', function (i) { return tokens(this)[i] || null; });
    method(P, 'forEach', function (fn, self) {
        tokens(this).forEach(function (t, i) { fn.call(self, t, i, this); },
                             this);
    });
    method(P, 'toString', function () { return attr(this._el, 'class') || ''; });
    method(P, Symbol.iterator, function () { return tokens(this).values(); });
    getter(P, 'length', function () { return tokens(this).length; });
    accessor(P, 'value', function () { return attr(this._el, 'class') || ''; },
        function (v) { setAttr(this._el, 'class', v); });
})(DOMTokenList.prototype);

/* ---- dataset -------------------------------------------------------- */

function dataAttr(key) {
    return 'data-' + key.replace(/[A-Z]/g,
        function (c) { return '-' + c.toLowerCase(); });
}
function makeDataset(el) {
    function keys() {
        var a = N.attrList.call(el), out = [], i;
        for (i = 0; i < a.length; i += 2)
            if (a[i].slice(0, 5) === 'data-')
                out.push(a[i].slice(5).replace(/-([a-z])/g,
                    function (m, c) { return c.toUpperCase(); }));
        return out;
    }
    return new Proxy({}, {
        get: function (t, key) {
            var v;
            if (typeof key !== 'string') return undefined;
            v = attr(el, dataAttr(key));
            return v === null ? undefined : v;
        },
        set: function (t, key, value) {
            if (typeof key === 'string') setAttr(el, dataAttr(key), value);
            return true;
        },
        has: function (t, key) {
            return typeof key === 'string' && hasAttr(el, dataAttr(key)); },
        deleteProperty: function (t, key) {
            if (typeof key === 'string')
                N.removeAttribute.call(el, dataAttr(key));
            return true;
        },
        ownKeys: keys,
        getOwnPropertyDescriptor: function (t, key) {
            var v = (typeof key === 'string') ? attr(el, dataAttr(key)) : null;
            if (v === null) return undefined;
            return { value: v, writable: true, enumerable: true,
                     configurable: true };
        }
    });
}

/* ---- Element -------------------------------------------------------- */

var S_STYLE = Symbol('style');
var S_CLASSES = Symbol('classList');
var S_DATA = Symbol('dataset');

function reflect(P, prop, name) {
    accessor(P, prop, function () { return attr(this, name) || ''; },
        function (v) { setAttr(this, name, v); });
}
function reflectBool(P, prop, name) {
    accessor(P, prop, function () { return hasAttr(this, name); },
        function (v) {
            if (v) setAttr(this, name, '');
            else N.removeAttribute.call(this, name);
        });
}
function reflectURL(P, prop, name) {
    accessor(P, prop, function () {
        var v = attr(this, name);
        return v === null ? '' : absURL(v);
    }, function (v) { setAttr(this, name, v); });
}
function closest(el, sel) {
    var n = el;
    while (n && N.nodeType.call(n) === 1) {
        if (N.matches.call(n, sel)) return n;
        n = N.parentNode.call(n);
    }
    return null;
}
/* parse html the way it would be parsed inside 'context' */
function fragmentFrom(context, html) {
    var tag = (context && N.nodeType.call(context) === 1) ? tagOf(context)
        : 'body';
    var tmp, f = N.createDocumentFragment(), c;
    try { tmp = N.createElement(tag); } catch (e) { tmp = N.createElement('div'); }
    N.setInner.call(tmp, html);
    while ((c = N.firstChild.call(tmp))) N.appendChild.call(f, c);
    return f;
}

(function (P) {
    getter(P, 'tagName', N.nodeName);
    getter(P, 'localName', N.localName);
    getter(P, 'namespaceURI', function () {
        return 'http://www.w3.org/1999/xhtml'; });
    accessor(P, 'innerHTML', N.getInner, N.setInner);
    accessor(P, 'outerHTML', N.getOuter, function (html) {
        var p = N.parentNode.call(this);
        if (!p) return;
        N.replaceChild.call(p, fragmentFrom(p, html === null ? '' : String(html)), this);
    });
    method(P, 'getAttribute', N.getAttribute);
    method(P, 'setAttribute', N.setAttribute);
    method(P, 'removeAttribute', N.removeAttribute);
    method(P, 'hasAttribute', N.hasAttribute);
    method(P, 'hasAttributes', function () {
        return N.attrList.call(this).length > 0; });
    method(P, 'getAttributeNames', function () {
        var a = N.attrList.call(this), out = [], i;
        for (i = 0; i < a.length; i += 2) out.push(a[i]);
        return out;
    });
    method(P, 'toggleAttribute', function (name, force) {
        if (hasAttr(this, name)) {
            if (force === true) return true;
            N.removeAttribute.call(this, name);
            return false;
        }
        if (force === false) return false;
        setAttr(this, name, '');
        return true;
    });
    getter(P, 'attributes', function () {
        var a = N.attrList.call(this), out = [], i;
        for (i = 0; i < a.length; i += 2) {
            out.push({ name: a[i], localName: a[i], value: a[i + 1],
                       specified: true });
            out[a[i]] = out[out.length - 1];
        }
        return out;
    });
    reflect(P, 'id', 'id');
    reflect(P, 'className', 'class');
    getter(P, 'classList', function () {
        return this[S_CLASSES] || hide(this, S_CLASSES, new DOMTokenList(this));
    });
    method(P, 'matches', N.matches);
    method(P, 'webkitMatchesSelector', N.matches);
    method(P, 'closest', function (sel) { return closest(this, String(sel)); });
    method(P, 'getElementsByTagName', N.byTag);
    method(P, 'getElementsByClassName', function (names) {
        return byClass(this, names); });
    method(P, 'insertAdjacentElement', function (where, el) {
        var p = N.parentNode.call(this);
        switch (String(where).toLowerCase()) {
        case 'beforebegin': if (p) N.insertBefore.call(p, el, this); break;
        case 'afterbegin':
            N.insertBefore.call(this, el, N.firstChild.call(this)); break;
        case 'beforeend': N.appendChild.call(this, el); break;
        case 'afterend':
            if (p) N.insertBefore.call(p, el, N.nextSibling.call(this));
            break;
        default:
            throw new DOMException('Bad position: ' + where, 'SyntaxError');
        }
        return el;
    });
    method(P, 'insertAdjacentHTML', function (where, html) {
        var w = String(where).toLowerCase();
        var ctx = (w === 'beforebegin' || w === 'afterend')
            ? N.parentNode.call(this) : this;
        if (!ctx) return;
        this.insertAdjacentElement(w, fragmentFrom(ctx, String(html)));
    });
    method(P, 'insertAdjacentText', function (where, text) {
        this.insertAdjacentElement(where, N.createTextNode(String(text))); });
    /* no layout yet: geometry is all zeros */
    method(P, 'getBoundingClientRect', function () {
        return { x: 0, y: 0, top: 0, left: 0, right: 0, bottom: 0, width: 0,
                 height: 0 };
    });
    method(P, 'getClientRects', function () { return []; });
    method(P, 'scrollIntoView', function () {});
    ['offsetWidth', 'offsetHeight', 'offsetTop', 'offsetLeft', 'clientWidth',
     'clientHeight', 'clientTop', 'clientLeft', 'scrollWidth',
     'scrollHeight'].forEach(function (k) {
        getter(P, k, function () { return 0; }); });
    ['scrollTop', 'scrollLeft'].forEach(function (k) {
        accessor(P, k, function () { return 0; }, function () {}); });
})(Element.prototype);

var activeElement = null;

(function (P) {
    accessor(P, 'style', function () {
        return this[S_STYLE] || hide(this, S_STYLE, makeStyle(this));
    }, function (v) { setAttr(this, 'style', v === null ? '' : v); });
    getter(P, 'dataset', function () {
        return this[S_DATA] || hide(this, S_DATA, makeDataset(this)); });
    accessor(P, 'innerText', N.getText, N.setText);
    ['title', 'lang', 'dir', 'name', 'alt', 'rel', 'target', 'method',
     'placeholder', 'accept', 'align', 'width', 'height', 'media', 'charset',
     'coords', 'shape', 'pattern', 'min', 'max', 'step', 'label', 'rows',
     'cols', 'bgColor', 'color', 'face', 'size', 'border', 'role',
     'enctype', 'autocomplete', 'wrap'].forEach(
        function (k) { reflect(P, k, k.toLowerCase()); });
    reflect(P, 'htmlFor', 'for');
    reflect(P, 'accessKey', 'accesskey');
    reflect(P, 'httpEquiv', 'http-equiv');
    reflect(P, 'content', 'content');
    reflect(P, 'defaultValue', 'value');
    ['disabled', 'hidden', 'readOnly', 'multiple', 'required', 'autofocus',
     'defer', 'async', 'noValidate', 'open', 'controls', 'loop', 'muted',
     'autoplay'].forEach(
        function (k) { reflectBool(P, k, k.toLowerCase()); });
    reflectBool(P, 'defaultChecked', 'checked');
    reflectBool(P, 'defaultSelected', 'selected');
    reflectURL(P, 'src', 'src');
    reflectURL(P, 'action', 'action');
    accessor(P, 'tabIndex', function () {
        var v = parseInt(attr(this, 'tabindex'), 10);
        return isNaN(v) ? -1 : v;
    }, function (v) { setAttr(this, 'tabindex', v | 0); });
    accessor(P, 'type', function () {
        var t = attr(this, 'type'), tag = tagOf(this);
        if (tag === 'input') return (t || 'text').toLowerCase();
        if (tag === 'button') return (t || 'submit').toLowerCase();
        if (tag === 'select')
            return hasAttr(this, 'multiple') ? 'select-multiple' : 'select-one';
        if (tag === 'textarea') return 'textarea';
        return t || '';
    }, function (v) { setAttr(this, 'type', v); });

    /* links: href plus the location-like parts */
    urlProps(P, function (el) {
        return resolveURL(attr(el, 'href') || '', docBase()) ||
            splitURL('about:blank');
    }, function (el, u) { setAttr(el, 'href', joinURL(u)); });
    accessor(P, 'href', function () {
        var v = attr(this, 'href');
        return v === null ? '' : absURL(v);
    }, function (v) { setAttr(this, 'href', v); });
    accessor(P, 'text', N.getText, N.setText);

    /* form controls. State lives in attributes (value, checked, selected),
       so what a script sets is what the host draws from the DOM. */
    accessor(P, 'value', function () {
        var tag = tagOf(this), o, v;
        if (tag === 'textarea') return N.getText.call(this);
        if (tag === 'select') {
            o = selectedOption(this);
            return o ? o.value : '';
        }
        v = attr(this, 'value');
        if (v === null) {
            if (tag === 'option') return N.getText.call(this).trim();
            if (tag === 'input' && /^(checkbox|radio)$/i.test(attr(this, 'type') || ''))
                return 'on';
            return '';
        }
        return v;
    }, function (v) {
        var tag = tagOf(this), opts, i;
        v = (v === null || v === undefined) ? '' : String(v);
        if (tag === 'textarea') { N.setText.call(this, v); return; }
        if (tag === 'select') {
            opts = N.querySelectorAll.call(this, 'option');
            for (i = 0; i < opts.length; i++) opts[i].selected = false;
            for (i = 0; i < opts.length; i++)
                if (opts[i].value === v) { opts[i].selected = true; break; }
            return;
        }
        setAttr(this, 'value', v);
    });
    accessor(P, 'checked', function () { return hasAttr(this, 'checked'); },
        function (v) {
            if (v) {
                if (/^radio$/i.test(attr(this, 'type') || ''))
                    radioGroup(this).forEach(function (r) {
                        N.removeAttribute.call(r, 'checked'); });
                setAttr(this, 'checked', '');
            } else {
                N.removeAttribute.call(this, 'checked');
            }
        });
    accessor(P, 'selected', function () {
        var sel;
        if (hasAttr(this, 'selected')) return true;
        /* the first option of a single select counts when none is marked */
        sel = closest(this, 'select');
        return !!sel && !hasAttr(sel, 'multiple') &&
            !N.querySelector.call(sel, 'option[selected]') &&
            N.querySelector.call(sel, 'option') === this;
    }, function (v) {
        if (v) setAttr(this, 'selected', '');
        else N.removeAttribute.call(this, 'selected');
    });
    getter(P, 'options', function () {
        return N.querySelectorAll.call(this, 'option'); });
    accessor(P, 'selectedIndex', function () {
        var o = selectedOption(this);
        return o ? Array.prototype.indexOf.call(this.options, o) : -1;
    }, function (i) {
        var opts = this.options, k;
        for (k = 0; k < opts.length; k++) opts[k].selected = (k === (i | 0));
    });
    getter(P, 'form', function () {
        var id = attr(this, 'form');
        if (id) return N.getElementById(id);
        return closest(N.parentNode.call(this), 'form');
    });
    getter(P, 'elements', function () {
        return N.querySelectorAll.call(this,
            'input,select,textarea,button,fieldset'); });
    getter(P, 'length', function () {
        var tag = tagOf(this);
        if (tag === 'form') return this.elements.length;
        if (tag === 'select') return this.options.length;
        return undefined;
    });
    getter(P, 'labels', function () {
        var id = attr(this, 'id');
        return id ? N.querySelectorAll.call(doc,
            'label[for="' + id.replace(/["\\]/g, '\\$&') + '"]') : [];
    });
    method(P, 'submit', function () {
        if (tagOf(this) === 'form') N.submitForm.call(this, null); });
    method(P, 'requestSubmit', function (btn) {
        if (tagOf(this) === 'form') submitForm(this, btn || null, false); });
    method(P, 'reset', function () {
        if (tagOf(this) === 'form')
            dispatch(this, new Event('reset', { bubbles: true,
                                                cancelable: true }));
    });
    method(P, 'checkValidity', function () { return true; });
    method(P, 'reportValidity', function () { return true; });
    method(P, 'setCustomValidity', function () {});
    method(P, 'select', function () {});
    method(P, 'click', function () { fireClick(this, false); });
    method(P, 'focus', function () {
        var old = activeElement;
        if (old === this || !N.isConnected.call(this)) return;
        if (old) dispatch(old, new G.FocusEvent('blur', { relatedTarget: this }));
        activeElement = this;
        dispatch(this, new G.FocusEvent('focus', { relatedTarget: old }));
    });
    method(P, 'blur', function () {
        if (activeElement !== this) return;
        activeElement = null;
        dispatch(this, new G.FocusEvent('blur'));
    });
    onProps(P, ELEMENT_EVENTS);
})(HTMLElement.prototype);

function selectedOption(sel) {
    return N.querySelector.call(sel, 'option[selected]') ||
        (hasAttr(sel, 'multiple') ? null : N.querySelector.call(sel, 'option'));
}
function radioGroup(el) {
    var name = attr(el, 'name'), root, all, i, out = [];
    if (!name) return [el];
    root = closest(el, 'form') || doc;
    all = N.querySelectorAll.call(root, 'input');
    for (i = 0; i < all.length; i++)
        if (/^radio$/i.test(attr(all[i], 'type') || '') &&
            attr(all[i], 'name') === name &&
            (root !== doc || !closest(all[i], 'form')))
            out.push(all[i]);
    return out;
}

/* HTMLxxxElement constructors: every element shares HTMLElement.prototype,
 * so these only exist for "instanceof", decided by tag name. */
(function () {
    var map = { Anchor: 'a', Body: 'body', Button: 'button', Canvas: 'canvas',
        Div: 'div', Form: 'form', Head: 'head', Html: 'html', IFrame: 'iframe',
        Image: 'img', Input: 'input', Label: 'label', LI: 'li', Link: 'link',
        Meta: 'meta', Option: 'option', Paragraph: 'p', Script: 'script',
        Select: 'select', Span: 'span', Style: 'style', Table: 'table',
        TableCell: 'td,th', TableRow: 'tr', TextArea: 'textarea',
        Title: 'title', UList: 'ul', OList: 'ol', Pre: 'pre', Font: 'font',
        Heading: 'h1,h2,h3,h4,h5,h6', Template: 'template' };
    Object.keys(map).forEach(function (k) {
        var tags = map[k].split(',');
        var C = function () { illegal(); };
        Object.defineProperty(C, 'name', { value: 'HTML' + k + 'Element' });
        C.prototype = HTMLElement.prototype;
        Object.defineProperty(C, Symbol.hasInstance, { value: function (o) {
            return isElement(o) && tags.indexOf(tagOf(o)) >= 0; } });
        G['HTML' + k + 'Element'] = C;
    });
    G.Image = function (w, h) {
        var img = N.createElement('img');
        if (w !== undefined) setAttr(img, 'width', w);
        if (h !== undefined) setAttr(img, 'height', h);
        return img;
    };
    G.Option = function (text, value) {
        var o = N.createElement('option');
        if (text !== undefined) N.setText.call(o, String(text));
        if (value !== undefined) setAttr(o, 'value', value);
        return o;
    };
})();

/* ---- clicks and form submission ------------------------------------ */

function runJsUrl(href) {
    var code = href.replace(/^\s*javascript:/i, '');
    try { code = decodeURIComponent(code); } catch (e) { /* run as written */ }
    try { (0, eval)(code); } catch (e2) { report(e2); }
}
function submitForm(form, submitter, fromHost) {
    var ev = new Event('submit', { bubbles: true, cancelable: true });
    ev.submitter = submitter;
    ev.isTrusted = fromHost;
    if (!dispatch(form, ev)) return false;
    if (!fromHost) N.submitForm.call(form, submitter);
    return true;
}
/* Dispatch a click and do what follows from it. Returns false when the
 * host must not go on with its own default action. */
function fireClick(el, fromHost) {
    var ev, tag, type, undo = null, was, group, n, href, form;
    if (!isElement(el)) {
        el = isNode(el) ? N.parentElement.call(el) : null;
        if (!el) return true;
    }
    tag = tagOf(el);
    if ((tag === 'input' || tag === 'button' || tag === 'select' ||
         tag === 'textarea') && hasAttr(el, 'disabled'))
        return false;
    type = (tag === 'input') ? (attr(el, 'type') || '').toLowerCase() : '';
    if (type === 'checkbox') {
        was = hasAttr(el, 'checked');
        el.checked = !was;
        undo = function () { el.checked = was; };
    } else if (type === 'radio') {
        group = radioGroup(el).filter(function (r) {
            return hasAttr(r, 'checked'); });
        was = hasAttr(el, 'checked');
        el.checked = true;
        undo = function () {
            el.checked = false;
            group.forEach(function (r) { r.checked = true; });
        };
    }
    ev = new MouseEvent('click', { bubbles: true, cancelable: true, view: G,
                                   detail: 1 });
    ev.isTrusted = fromHost;
    if (!dispatch(el, ev)) {
        if (undo) undo();
        return false;
    }
    if (undo && (type === 'checkbox' || !was)) {
        dispatch(el, new Event('input', { bubbles: true }));
        dispatch(el, new Event('change', { bubbles: true }));
    }
    for (n = el; n && N.nodeType.call(n) === 1; n = N.parentNode.call(n)) {
        tag = tagOf(n);
        if ((tag === 'a' || tag === 'area') && hasAttr(n, 'href')) {
            href = attr(n, 'href');
            if (/^\s*javascript:/i.test(href)) {
                runJsUrl(href);
                return false;
            }
            if (!fromHost) navigate(href, false);
            return true;
        }
        type = (attr(n, 'type') || '').toLowerCase();
        if ((tag === 'button' && type !== 'button' && type !== 'reset') ||
            (tag === 'input' && (type === 'submit' || type === 'image'))) {
            form = n.form;
            return form ? submitForm(form, n, fromHost) : true;
        }
        if ((tag === 'button' || tag === 'input') && type === 'reset') {
            form = n.form;
            if (form) form.reset();
            return true;
        }
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* document                                                            */

var writeBuf = '';

(function (P) {
    method(P, 'createElement', function (tag) {
        return N.createElement(String(tag)); });
    method(P, 'createElementNS', function (ns, tag) {
        return N.createElement(String(tag).replace(/^.*:/, '')); });
    method(P, 'createTextNode', function (s) {
        return N.createTextNode(String(s)); });
    method(P, 'createComment', function (s) {
        return N.createComment(String(s)); });
    method(P, 'createDocumentFragment', function () {
        return N.createDocumentFragment(); });
    method(P, 'createEvent', function (kind) {
        var k = String(kind).toLowerCase();
        if (k === 'customevent') return new CustomEvent('');
        if (k === 'mouseevent' || k === 'mouseevents') return new MouseEvent('');
        if (k === 'uievent' || k === 'uievents') return new UIEvent('');
        if (k === 'keyboardevent' || k === 'keyevents')
            return new G.KeyboardEvent('');
        return new Event('');
    });
    method(P, 'getElementById', function (id) {
        return N.getElementById(String(id)); });
    method(P, 'getElementsByTagName', N.byTag);
    method(P, 'getElementsByClassName', function (names) {
        return byClass(this, names); });
    method(P, 'getElementsByName', function (name) {
        return N.querySelectorAll.call(this, '[name="' +
            String(name).replace(/["\\]/g, '\\$&') + '"]'); });
    method(P, 'importNode', function (n, deep) {
        return N.cloneNode.call(n, !!deep); });
    method(P, 'adoptNode', function (n) { return n; });
    method(P, 'hasFocus', function () { return true; });
    getter(P, 'documentElement', N.documentElement);
    getter(P, 'head', N.head);
    getter(P, 'body', N.body);
    getter(P, 'currentScript', function () {
        var s = N.currentScript();
        return (s && readyState !== undefined) ? s : null;
    });
    getter(P, 'defaultView', function () { return G; });
    getter(P, 'readyState', function () { return readyState; });
    getter(P, 'compatMode', function () { return 'CSS1Compat'; });
    getter(P, 'characterSet', function () { return 'UTF-8'; });
    getter(P, 'charset', function () { return 'UTF-8'; });
    getter(P, 'contentType', function () { return 'text/html'; });
    getter(P, 'referrer', function () { return ''; });
    getter(P, 'hidden', function () { return false; });
    getter(P, 'visibilityState', function () { return 'visible'; });
    getter(P, 'URL', function () { return joinURL(pageURL); });
    getter(P, 'documentURI', function () { return joinURL(pageURL); });
    getter(P, 'domain', function () { return pageURL.hostname; });
    getter(P, 'doctype', function () {
        var c = N.firstChild.call(this);
        while (c && N.nodeType.call(c) !== 10) c = N.nextSibling.call(c);
        return c;
    });
    getter(P, 'activeElement', function () {
        return (activeElement && N.isConnected.call(activeElement))
            ? activeElement : N.body.call(this);
    });
    getter(P, 'forms', function () {
        return N.querySelectorAll.call(this, 'form'); });
    getter(P, 'images', function () {
        return N.querySelectorAll.call(this, 'img'); });
    getter(P, 'links', function () {
        return N.querySelectorAll.call(this, 'a[href],area[href]'); });
    getter(P, 'anchors', function () {
        return N.querySelectorAll.call(this, 'a[name]'); });
    getter(P, 'scripts', function () {
        return N.querySelectorAll.call(this, 'script'); });
    getter(P, 'styleSheets', function () { return []; });
    accessor(P, 'title', function () {
        var t = N.querySelector.call(this, 'title');
        return t ? N.getText.call(t).replace(/\s+/g, ' ').trim() : '';
    }, function (v) {
        var t = N.querySelector.call(this, 'title'), h;
        if (!t) {
            h = N.head.call(this);
            if (!h) return;
            t = N.createElement('title');
            N.appendChild.call(h, t);
        }
        N.setText.call(t, String(v));
    });
    accessor(P, 'cookie', function () {
        return N.cookieGet(joinURL(pageURL)); },
        function (v) { N.cookieSet(joinURL(pageURL), String(v)); });
    accessor(P, 'location', function () { return location; },
        function (v) { navigate(v, false); });
    function write() {
        var i, s = '';
        for (i = 0; i < arguments.length; i++) s += String(arguments[i]);
        if (readyState !== 'loading' || !N.currentScript()) {
            N.consoleWarn('document.write() ignored: the page has finished ' +
                          'loading');
            return;
        }
        writeBuf += s;
    }
    method(P, 'write', write);
    method(P, 'writeln', function () {
        write.apply(this, arguments);
        write('\n');
    });
    method(P, 'open', function () { return this; });
    method(P, 'close', function () {});
    onProps(P, ELEMENT_EVENTS);
})(Document.prototype);

/*
 * Inert documents: document.implementation.createHTMLDocument() and
 * DOMParser.parseFromString(s, 'text/html').
 *
 * There is one native document per page, so an inert document is a
 * detached <html> element in it with a Document-like object in front.
 * Libraries (jQuery.parseHTML, sanitizers) use these to parse markup
 * without running it: nothing in a detached tree is loaded or run, and its
 * nodes can be moved into the real document unchanged. Differences from a
 * browser: a node's ownerDocument is still the page's document, and only
 * the members below are provided.
 */
function InertDocument() { illegal(); }
InertDocument.prototype = Object.create(Document.prototype, { constructor: {
    value: InertDocument, writable: true, configurable: true } });
function inertDocument(html) {
    var d = Object.create(InertDocument.prototype),
        root = N.createElement('html');
    hide(d, '_root', root);
    if (html === undefined) {
        N.appendChild.call(root, N.createElement('head'));
        N.appendChild.call(root, N.createElement('body'));
    } else {
        N.setInner.call(root, String(html));   /* head and body implied */
    }
    return d;
}
(function (P) {
    function root(d) {
        if (!(d instanceof InertDocument)) throw new TypeError('Illegal invocation');
        return d._root;
    }
    function part(d, tag) {
        var c = N.firstChild.call(root(d));
        while (c && !(N.nodeType.call(c) === 1 && tagOf(c) === tag))
            c = N.nextSibling.call(c);
        return c;
    }
    getter(P, 'nodeType', function () { return 9; });
    getter(P, 'nodeName', function () { return '#document'; });
    getter(P, 'ownerDocument', function () { return null; });
    getter(P, 'parentNode', function () { return null; });
    getter(P, 'parentElement', function () { return null; });
    getter(P, 'isConnected', function () { return false; });
    getter(P, 'documentElement', function () { return root(this); });
    getter(P, 'firstChild', function () { return root(this); });
    getter(P, 'lastChild', function () { return root(this); });
    getter(P, 'firstElementChild', function () { return root(this); });
    getter(P, 'childNodes', function () { return [root(this)]; });
    getter(P, 'children', function () { return [root(this)]; });
    getter(P, 'head', function () { return part(this, 'head'); });
    getter(P, 'body', function () { return part(this, 'body'); });
    getter(P, 'doctype', function () { return null; });
    getter(P, 'defaultView', function () { return null; });
    getter(P, 'location', function () { return null; });
    getter(P, 'readyState', function () { return 'complete'; });
    getter(P, 'URL', function () { return 'about:blank'; });
    getter(P, 'documentURI', function () { return 'about:blank'; });
    getter(P, 'activeElement', function () { return null; });
    accessor(P, 'cookie', function () { return ''; }, function () {});
    accessor(P, 'title', function () {
        var t = N.querySelector.call(root(this), 'title');
        return t ? N.getText.call(t).replace(/\s+/g, ' ').trim() : '';
    }, function (v) {
        var t = N.querySelector.call(root(this), 'title'), h;
        if (!t) {
            h = part(this, 'head');
            if (!h) return;
            t = N.createElement('title');
            N.appendChild.call(h, t);
        }
        N.setText.call(t, String(v));
    });
    function onRoot(fn) {
        return function () { return fn.apply(root(this), arguments); };
    }
    method(P, 'querySelector', onRoot(function (s) {
        return N.querySelector.call(this, String(s)); }));
    method(P, 'querySelectorAll', onRoot(function (s) {
        return N.querySelectorAll.call(this, String(s)); }));
    method(P, 'getElementsByTagName', onRoot(function (t) {
        return N.byTag.call(this, String(t)); }));
    method(P, 'getElementsByClassName', onRoot(function (c) {
        return byClass(this, c); }));
    method(P, 'getElementsByName', onRoot(function (name) {
        return N.querySelectorAll.call(this, '[name="' +
            String(name).replace(/["\\]/g, '\\$&') + '"]'); }));
    method(P, 'getElementById', onRoot(function (id) {
        return id === '' ? null : N.querySelector.call(this,
            '[id="' + String(id).replace(/["\\]/g, '\\$&') + '"]'); }));
    method(P, 'contains', onRoot(function (n) {
        return n === this || (isNode(n) && N.contains.call(this, n)); }));
    method(P, 'hasChildNodes', function () { return true; });
    method(P, 'write', function () {});
    method(P, 'writeln', function () {});
    method(P, 'addEventListener', function () {});
    method(P, 'removeEventListener', function () {});
    method(P, 'dispatchEvent', function () { return true; });
})(InertDocument.prototype);

var implementation = {};
method(implementation, 'createHTMLDocument', function (title) {
    var d = inertDocument();
    if (title !== undefined) d.title = title;
    return d;
});
method(implementation, 'hasFeature', function () { return true; });
getter(Document.prototype, 'implementation', function () {
    return implementation; });

function DOMParser() {
    if (!(this instanceof DOMParser))
        throw new TypeError("Constructor DOMParser requires 'new'");
}
method(DOMParser.prototype, 'parseFromString', function (s, type) {
    if (String(type).toLowerCase() !== 'text/html')
        throw new TypeError('DOMParser: only text/html is supported');
    return inertDocument(s);
});

/*
 * document.write() without a streaming parser.
 *
 * The document is parsed completely before the first script runs, so what a
 * script writes cannot be fed to the parser. Instead the text a script
 * wrote is collected (one buffer per running script: writeBuf, with the
 * buffers of the scripts that inserted it on writeStack) and, when that
 * script ends, parsed as a fragment and put in right after the script.
 *
 * One thing a real parser does that this would lose: an element opened by
 * one script and closed by a later one ("<div id=x>" ... "</div>", or the
 * classic "<table><tr><td>" ... "</td></tr></table>"), with page content in
 * between. For that, the elements a write left open are remembered in
 * writeOpen (outermost first). When the next script in document order ends,
 * everything between the open element and that script (and the script) is
 * moved inside it, as a parser would have placed it, and the new text
 * continues there; an end tag in the text closes the remembered element and
 * the rest of the text goes after it. Only elements whose end tag is never
 * implied are tracked (div, span, table, tr, td, a, b, ...; not p or li).
 */
var writeStack = [];
var writeOpen = [];
var WRITE_VOID = { area: 1, base: 1, br: 1, col: 1, embed: 1, hr: 1, img: 1,
    input: 1, link: 1, meta: 1, param: 1, source: 1, track: 1, wbr: 1,
    frame: 1, basefont: 1, bgsound: 1, keygen: 1 };
/* end tag may be left out, or the parser moves/creates them itself */
var WRITE_LOOSE = { p: 1, li: 1, dd: 1, dt: 1, option: 1, optgroup: 1,
    html: 1, head: 1, body: 1, tbody: 1, thead: 1, tfoot: 1, colgroup: 1,
    caption: 1, rp: 1, rt: 1 };
var WRITE_TAG = /<!--[\s\S]*?(?:-->|$)|<(script|style|textarea|title|xmp|iframe|noscript)\b[\s\S]*?(?:<\/\1\s*>|$)|<(\/?)([a-zA-Z][a-zA-Z0-9]*)(?:"[^"]*"|'[^']*'|[^'">])*>/gi;

function writeInsert(html, into, parent, ref) {
    /* append to 'into', or insert into 'parent' before 'ref'; returns the
       top-level nodes that went in */
    var f, nodes;
    if (html === '') return [];
    f = fragmentFrom(into || parent, html);
    nodes = Array.prototype.slice.call(N.childNodes.call(f));
    if (into) N.appendChild.call(into, f);
    else N.insertBefore.call(parent, f, ref);
    return nodes;
}
/* The element a just-inserted piece left open for tag 'name': on the path
 * of last element children below 'start' (the parser may have wrapped it,
 * e.g. a <tr> in a <tbody>). */
function writeFindOpen(start, name) {
    var n = start, depth = 0;
    while (n && depth < 4) {
        if (tagOf(n) === name) return n;
        n = N.lastElementChild.call(n);
        depth++;
    }
    return null;
}
function flushWrite(nested) {
    var html = writeBuf, cs, parent, ref, m, name, i, k, seg = 0, local = [];
    var outer, inner, n, next, nodes, last, top, el, inside;
    writeBuf = nested ? (writeStack.pop() || '') : '';
    if (!nested) writeStack = [];
    cs = N.currentScript();
    parent = cs && N.parentNode.call(cs);
    if (!parent) { if (!nested) writeOpen = []; return; }
    if (nested) {
        /* a script that a script inserted: plain "after it", no carrying */
        if (html !== '') writeInsert(html, null, parent, N.nextSibling.call(cs));
        return;
    }
    if (html === '' && writeOpen.length === 0) return;

    /* where the text goes: into the innermost open element, else after cs */
    ref = N.nextSibling.call(cs);
    if (writeOpen.length) {
        outer = writeOpen[0];
        inner = writeOpen[writeOpen.length - 1];
        inside = N.contains.call(outer, cs);
        if (!inside) {
            /* find the sibling of 'outer' that is, or holds, this script */
            top = cs;
            while (top && N.parentNode.call(top) !== N.parentNode.call(outer))
                top = N.parentNode.call(top);
            if (!top || !isAfter(outer, top)) {
                writeOpen = [];          /* not where a parser would be */
            } else {
                for (n = N.nextSibling.call(outer); n; n = next) {
                    next = N.nextSibling.call(n);
                    N.appendChild.call(inner, n);
                    if (n === top) break;
                }
            }
        }
    }
    if (html === '') return;

    /* body content written from <head> belongs in the body */
    if (!writeOpen.length && tagOf(parent) === 'head' && N.body.call(doc) &&
        !/^\s*<(script|link|meta|style|base|title|!--)/i.test(html)) {
        parent = N.body.call(doc);
        ref = N.firstChild.call(parent);
    }

    WRITE_TAG.lastIndex = 0;
    last = null;
    while ((m = WRITE_TAG.exec(html))) {
        if (!m[3]) continue;                 /* comment or raw-text element */
        name = m[3].toLowerCase();
        if (WRITE_VOID[name] === 1 || WRITE_LOOSE[name] === 1) continue;
        if (!m[2]) { local.push(name); continue; }
        k = local.lastIndexOf(name);
        if (k >= 0) { local.length = k; continue; }
        /* an end tag for something this text did not open */
        for (k = writeOpen.length - 1; k >= 0; k--)
            if (tagOf(writeOpen[k]) === name) break;
        if (k < 0) continue;
        el = writeOpen[k];
        writeInsert(html.slice(seg, m.index), writeOpen[writeOpen.length - 1]);
        seg = m.index + m[0].length;
        local = [];
        writeOpen.length = k;
        if (k === 0) {                        /* back at the top level */
            parent = N.parentNode.call(el);
            ref = N.nextSibling.call(el);
        }
    }
    inner = writeOpen.length ? writeOpen[writeOpen.length - 1] : null;
    nodes = writeInsert(html.slice(seg), inner, parent, ref);

    /* remember what this text left open */
    for (i = nodes.length - 1; i >= 0 && !last; i--)
        if (N.nodeType.call(nodes[i]) === 1) last = nodes[i];
    for (i = 0; i < local.length && last; i++) {
        el = writeFindOpen(last, local[i]);
        if (!el) break;
        writeOpen.push(el);
        last = N.lastElementChild.call(el);
    }
}
function isAfter(a, b) {
    var n;
    for (n = N.nextSibling.call(a); n; n = N.nextSibling.call(n))
        if (n === b) return true;
    return false;
}

/* ------------------------------------------------------------------ */
/* window                                                              */

G.window = G; G.self = G; G.top = G; G.parent = G; G.frames = G;
G.globalThis = G;
G.document = doc;
G.addEventListener = etAdd;
G.removeEventListener = etRemove;
G.dispatchEvent = etDispatch;

['EventTarget', 'Node', 'Element', 'HTMLElement', 'CharacterData', 'Text',
 'Comment', 'Document', 'DocumentFragment', 'DocumentType', 'NodeList',
 'Event', 'DOMException', 'URL', 'URLSearchParams', 'DOMTokenList']
    .forEach(function (k, i) {
        G[k] = [EventTarget, Node, Element, HTMLElement, CharacterData, Text,
                Comment, Document, DocumentFragment, DocumentType, NodeList,
                Event, DOMException, URL, URLSearchParams, DOMTokenList][i];
    });
G.HTMLDocument = Document;
G.DOMParser = DOMParser;
G.HTMLCollection = NodeList;
G.CSS = { escape: cssEscape, supports: function () { return false; } };

function navigate(url, replace) {
    var raw = String(url), u = resolveURL(raw, docBase());
    if (!u) return;
    if (u.protocol === 'javascript:') { runJsUrl(joinURL(u)); return; }
    /* The C side decides where navigation goes (pf_url_canon), as for
       fetch: an absolute URL is passed exactly as written, so this parser's
       reading of it never matters; a relative one is resolved here first. */
    N.navigate(/^[a-zA-Z][a-zA-Z0-9+.\-]*:/.test(raw.replace(/^[\s\u0000-\u001f]+/, '')) ? raw : joinURL(u),
               replace ? 1 : 0);
}
function sameDocument(u) {
    var a = joinURL(u).replace(/#[\s\S]*$/, '');
    return a === joinURL(pageURL).replace(/#[\s\S]*$/, '');
}
function Location() {}
var location = new Location();
urlProps(Location.prototype, function () { return pageURL; },
    function (o, u) {
        var old;
        if (sameDocument(u) && u.hash !== pageURL.hash) {
            /* only the fragment changed: stay on the page */
            old = joinURL(pageURL);
            pageURL = u;
            setTimeout(function () {
                dispatch(G, new G.HashChangeEvent('hashchange',
                    { oldURL: old, newURL: joinURL(u) }));
            }, 0);
            return;
        }
        N.navigate(joinURL(u), 0);
    });
method(Location.prototype, 'assign', function (u) { navigate(u, false); });
method(Location.prototype, 'replace', function (u) { navigate(u, true); });
method(Location.prototype, 'reload', function () {
    N.navigate(joinURL(pageURL), 1); });
method(Location.prototype, 'toString', function () {
    return joinURL(pageURL); });
Object.defineProperty(G, 'location', { get: function () { return location; },
    set: function (v) { navigate(v, false); }, enumerable: true,
    configurable: false });

G.history = {
    get length() { return 1; },
    state: null,
    back: function () { N.historyGo(-1); },
    forward: function () { N.historyGo(1); },
    go: function (n) { N.historyGo(n | 0); },
    pushState: function (state, title, url) {
        var u;
        this.state = state === undefined ? null : state;
        if (url === undefined || url === null) return;
        u = resolveURL(String(url), pageURL);
        if (!u || originOf(u) !== originOf(pageURL))
            throw new DOMException('pushState: URL of another origin',
                                   'SecurityError');
        pageURL = u;
    },
    replaceState: function (state, title, url) {
        this.pushState(state, title, url); }
};

G.navigator = { userAgent: N.userAgent, appName: 'Netscape',
    appCodeName: 'Mozilla', appVersion: N.userAgent.replace(/^Mozilla\//, ''),
    product: 'Gecko', platform: 'MacPPC', vendor: '', language: 'en-US',
    languages: ['en-US', 'en'], cookieEnabled: true, onLine: true,
    javaEnabled: function () { return false; }, plugins: [], mimeTypes: [] };
G.screen = { width: N.viewW, height: N.viewH, availWidth: N.viewW,
    availHeight: N.viewH, colorDepth: 24, pixelDepth: 24 };
G.innerWidth = N.viewW; G.innerHeight = N.viewH;
G.outerWidth = N.viewW; G.outerHeight = N.viewH;
G.devicePixelRatio = 1;
G.scrollX = 0; G.scrollY = 0; G.pageXOffset = 0; G.pageYOffset = 0;
G.screenX = 0; G.screenY = 0;
G.name = '';
G.closed = false;
G.opener = null;
G.length = 0;
G.scrollTo = function () {}; G.scroll = G.scrollTo; G.scrollBy = G.scrollTo;
G.focus = function () {}; G.blur = function () {};
G.close = function () {}; G.stop = function () {}; G.print = function () {};
G.open = function (url) {
    if (url !== undefined && url !== '') navigate(url, false);
    return null;
};
G.alert = function (msg) { N.alert(msg === undefined ? '' : String(msg)); };
G.confirm = function (msg) {
    return N.confirm(msg === undefined ? '' : String(msg)); };
G.prompt = function (msg, def) {
    return N.prompt(msg === undefined ? '' : String(msg),
                    def === undefined ? '' : String(def));
};
if (typeof G.performance === 'undefined')
    G.performance = { now: function () { return Date.now() - t0; },
                      timeOrigin: t0 };
if (typeof G.queueMicrotask === 'undefined')
    G.queueMicrotask = function (fn) {
        Promise.resolve().then(function () {
            try { fn(); } catch (e) { report(e); } });
    };
G.requestAnimationFrame = function (cb) {
    return setTimeout(function () { cb(G.performance.now()); }, 16); };
G.cancelAnimationFrame = function (id) { clearTimeout(id); };
G.requestIdleCallback = function (cb) {
    return setTimeout(function () {
        cb({ didTimeout: false, timeRemaining: function () { return 10; } });
    }, 1);
};
G.cancelIdleCallback = function (id) { clearTimeout(id); };
/* no layout or cascade yet: the "computed" style is the element's own */
G.getComputedStyle = function (el) { return el.style; };
G.matchMedia = function (q) {
    return { matches: false, media: String(q), onchange: null,
        addListener: function () {}, removeListener: function () {},
        addEventListener: function () {}, removeEventListener: function () {},
        dispatchEvent: function () { return true; } };
};
G.getSelection = function () {
    return { rangeCount: 0, isCollapsed: true, toString: function () {
        return ''; }, removeAllRanges: function () {},
        addRange: function () {} };
};
/* accepted so that pages which use them do not die; they never fire */
['MutationObserver', 'IntersectionObserver', 'ResizeObserver'].forEach(
    function (name) {
        var C = function () {};
        C.prototype.observe = function () {};
        C.prototype.unobserve = function () {};
        C.prototype.disconnect = function () {};
        C.prototype.takeRecords = function () { return []; };
        Object.defineProperty(C, 'name', { value: name });
        G[name] = C;
    });

/* ---- localStorage / sessionStorage --------------------------------- */

/* Quota per storage, in UTF-16 code units (String.length) of all keys plus
 * all values. */
var STORAGE_QUOTA = 5000000;
function makeStorage(kind) {
    var data = null, size = 0, saving = false;
    var origin = N.origin;         /* informative: C uses its own copy */
    function load() {
        var s, o, k;
        if (data !== null) return data;
        data = Object.create(null);
        s = N.storageLoad(origin, kind);
        if (typeof s === 'string' && s !== '') {
            try {
                o = JSON.parse(s);
                for (k in o)
                    if (typeof o[k] === 'string') {
                        data[k] = o[k];
                        size += k.length + o[k].length;
                    }
            } catch (e) { /* unreadable: start empty */ }
        }
        return data;
    }
    function changed() {
        if (saving) return;
        saving = true;
        /* one save per script run, not one per setItem */
        Promise.resolve().then(function () {
            saving = false;
            N.storageSave(origin, kind, JSON.stringify(data));
        });
    }
    var api = {
        getItem: function (k) {
            var d = load();
            k = String(k);
            return k in d ? d[k] : null;
        },
        setItem: function (k, v) {
            var d = load(), old;
            k = String(k); v = String(v);
            if (d[k] === v) return;
            old = (k in d) ? k.length + d[k].length : 0;
            /* only growth can break the quota: a store that is already
               over it (loaded that way) can still be changed and shrunk */
            if (k.length + v.length > old &&
                size - old + k.length + v.length > STORAGE_QUOTA)
                throw new DOMException('The quota has been exceeded',
                                       'QuotaExceededError');
            size += k.length + v.length - old;
            d[k] = v;
            changed();
        },
        removeItem: function (k) {
            var d = load();
            k = String(k);
            if (!(k in d)) return;
            size -= k.length + d[k].length;
            delete d[k];
            changed();
        },
        clear: function () {
            if (Object.keys(load()).length === 0) return;
            data = Object.create(null);
            size = 0;
            changed();
        },
        key: function (i) {
            var k = Object.keys(load());
            return (i >>> 0) < k.length ? k[i >>> 0] : null;
        }
    };
    return new Proxy({}, {
        get: function (t, key) {
            if (typeof key !== 'string') return undefined;
            if (key === 'length') return Object.keys(load()).length;
            if (Object.prototype.hasOwnProperty.call(api, key)) return api[key];
            return key in load() ? data[key] : undefined;
        },
        set: function (t, key, v) {
            if (typeof key === 'string') api.setItem(key, v);
            return true;
        },
        has: function (t, key) {
            return typeof key === 'string' && (key in api || key in load()); },
        deleteProperty: function (t, key) {
            if (typeof key === 'string') api.removeItem(key);
            return true;
        },
        ownKeys: function () { return Object.keys(load()); },
        getOwnPropertyDescriptor: function (t, key) {
            if (typeof key !== 'string' || !(key in load())) return undefined;
            return { value: data[key], writable: true, enumerable: true,
                     configurable: true };
        }
    });
}
(function () {
    var stores = [null, null];
    ['localStorage', 'sessionStorage'].forEach(function (name, kind) {
        Object.defineProperty(G, name, { get: function () {
            return stores[kind] || (stores[kind] = makeStorage(kind));
        }, enumerable: true, configurable: true });
    });
})();

/* ------------------------------------------------------------------ */
/* network: XMLHttpRequest and fetch over one host callback            */

var netWaiting = Object.create(null);      /* request id -> callback */
var STATUS_TEXT = { 200: 'OK', 201: 'Created', 204: 'No Content',
    301: 'Moved Permanently', 302: 'Found', 304: 'Not Modified',
    400: 'Bad Request', 401: 'Unauthorized', 403: 'Forbidden',
    404: 'Not Found', 500: 'Internal Server Error',
    502: 'Bad Gateway', 503: 'Service Unavailable' };

function parseHeaders(text) {
    var out = [], lines = String(text || '').split(/\r?\n/), i, p;
    for (i = 0; i < lines.length; i++) {
        p = lines[i].indexOf(':');
        if (p > 0)
            out.push([lines[i].slice(0, p).trim().toLowerCase(),
                      lines[i].slice(p + 1).trim()]);
    }
    return out;
}
/* Start a request. cb(error, status, headerList, body). Returns a function
 * that aborts it. Throws nothing: failures arrive through cb, later.
 * This code only resolves the URL against the page; whether the URL is
 * acceptable and whether it is same-origin is decided by N.netSend (C). */
function netStart(method, url, headers, body, binary, cb) {
    var u, id, text = '', k, timer;
    function fail(msg) {
        timer = setTimeout(function () { cb(msg, 0, [], null); }, 0);
        return function () { clearTimeout(timer); };
    }
    url = String(url).replace(/^[\s\0]+|[\s\0]+$/g, '');
    if (!/^[a-zA-Z][a-zA-Z0-9+.\-]*:/.test(url)) {
        /* relative: resolve it here; an absolute URL goes to C exactly as
           the script wrote it */
        u = resolveURL(url, docBase());
        if (!u) return fail('invalid URL');
        url = joinURL(u);
    }
    for (k in headers) text += headers[k][0] + ': ' + headers[k][1] + '\r\n';
    id = N.netSend(method, url, text,
        (body === undefined || body === null) ? null : String(body), binary);
    if (typeof id !== 'number') return fail(String(id));
    netWaiting[id] = cb;
    return function () {
        if (netWaiting[id]) { delete netWaiting[id]; N.netCancel(id); }
    };
}
function netDone(id, status, headers, body, err) {
    var cb = netWaiting[id];
    if (!cb) return;
    delete netWaiting[id];
    cb(err, status, parseHeaders(headers), body);
}

function XMLHttpRequest() {
    if (!(this instanceof XMLHttpRequest))
        throw new TypeError("Failed to construct 'XMLHttpRequest': use new");
    this.readyState = 0;
    this.status = 0;
    this.statusText = '';
    this.responseText = '';
    this.response = '';
    this.responseType = '';
    this.responseURL = '';
    this.timeout = 0;
    this.withCredentials = false;
    this.upload = new EventTarget();
    hide(this, '_x', { method: 'GET', url: '', headers: {}, abort: null,
        resHeaders: [], sent: false, timer: 0, mime: null });
}
inherit(XMLHttpRequest, EventTarget);
XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1;
XMLHttpRequest.HEADERS_RECEIVED = 2; XMLHttpRequest.LOADING = 3;
XMLHttpRequest.DONE = 4;
(function (P) {
    P.UNSENT = 0; P.OPENED = 1; P.HEADERS_RECEIVED = 2; P.LOADING = 3;
    P.DONE = 4;
    function fire(xhr, type) {
        dispatch(xhr, new ProgressEvent(type, { lengthComputable: false,
            loaded: xhr.responseText ? xhr.responseText.length : 0 }));
    }
    function state(xhr, n) {
        xhr.readyState = n;
        dispatch(xhr, new Event('readystatechange'));
    }
    function finish(xhr, kind) {
        var x = xhr._x;
        if (x.timer) { clearTimeout(x.timer); x.timer = 0; }
        x.abort = null;
        x.sent = false;
        if (kind !== 'load') {
            xhr.status = 0; xhr.statusText = '';
            xhr.responseText = ''; xhr.response = '';
            x.resHeaders = [];
        }
        state(xhr, 4);
        fire(xhr, kind);
        fire(xhr, 'loadend');
    }
    method(P, 'open', function (m, url, async) {
        var x = this._x, u;
        if (async === false)
            throw new DOMException('Synchronous XMLHttpRequest is not ' +
                                   'supported', 'InvalidAccessError');
        if (x.abort) { x.abort(); x.abort = null; }
        u = resolveURL(String(url), docBase());
        if (!u) throw new DOMException('Invalid URL', 'SyntaxError');
        x.method = String(m).toUpperCase();
        /* an absolute URL is handed on as written (netStart, then C) */
        x.url = /^\s*[a-zA-Z][a-zA-Z0-9+.\-]*:/.test(url) ? String(url)
            : joinURL(u);
        x.headers = {};
        x.sent = false;
        x.resHeaders = [];
        this.status = 0; this.statusText = '';
        this.responseText = ''; this.response = '';
        state(this, 1);
    });
    method(P, 'setRequestHeader', function (name, value) {
        var x = this._x, k = String(name).toLowerCase();
        if (this.readyState !== 1 || x.sent)
            throw new DOMException('setRequestHeader: call open() first',
                                   'InvalidStateError');
        if (x.headers[k]) x.headers[k][1] += ', ' + value;
        else x.headers[k] = [String(name), String(value)];
    });
    method(P, 'overrideMimeType', function (m) { this._x.mime = String(m); });
    method(P, 'send', function (body) {
        var xhr = this, x = this._x, binary;
        if (this.readyState !== 1 || x.sent)
            throw new DOMException('send: call open() first',
                                   'InvalidStateError');
        x.sent = true;
        if (body !== undefined && body !== null && typeof body !== 'string') {
            if (body instanceof URLSearchParams && !x.headers['content-type'])
                x.headers['content-type'] = ['Content-Type',
                    'application/x-www-form-urlencoded;charset=UTF-8'];
            body = String(body);
        } else if (typeof body === 'string' && !x.headers['content-type']) {
            x.headers['content-type'] = ['Content-Type',
                                         'text/plain;charset=UTF-8'];
        }
        if (x.method === 'GET' || x.method === 'HEAD') body = null;
        binary = this.responseType === 'arraybuffer';
        fire(this, 'loadstart');
        x.abort = netStart(x.method, x.url, x.headers, body, binary,
            function (err, status, headers, data) {
                if (err) { finish(xhr, 'error'); return; }
                xhr.status = status;
                xhr.statusText = STATUS_TEXT[status] || '';
                xhr.responseURL = x.url;
                x.resHeaders = headers;
                state(xhr, 2);
                state(xhr, 3);
                if (binary) {
                    xhr.response = data;
                } else {
                    xhr.responseText = data;
                    xhr.response = data;
                    if (xhr.responseType === 'json') {
                        try { xhr.response = JSON.parse(data); }
                        catch (e) { xhr.response = null; }
                    }
                }
                finish(xhr, 'load');
            });
        if (this.timeout > 0)
            x.timer = setTimeout(function () {
                if (!x.abort) return;
                x.timer = 0;
                x.abort();
                finish(xhr, 'timeout');
            }, this.timeout);
    });
    method(P, 'abort', function () {
        var x = this._x;
        if (x.abort) {
            x.abort();
            finish(this, 'abort');
        }
        this.readyState = 0;
    });
    method(P, 'getResponseHeader', function (name) {
        var h = this._x.resHeaders, k = String(name).toLowerCase(), i, out = [];
        for (i = 0; i < h.length; i++) if (h[i][0] === k) out.push(h[i][1]);
        return out.length ? out.join(', ') : null;
    });
    method(P, 'getAllResponseHeaders', function () {
        return this._x.resHeaders.map(function (h) {
            return h[0] + ': ' + h[1] + '\r\n'; }).join('');
    });
    onProps(P, ['readystatechange', 'load', 'error', 'abort', 'timeout',
                'loadstart', 'loadend', 'progress']);
})(XMLHttpRequest.prototype);
G.XMLHttpRequest = XMLHttpRequest;

function Headers(init) {
    var k, i;
    hide(this, '_h', []);
    if (!init) return;
    if (init instanceof Headers) {
        for (i = 0; i < init._h.length; i++)
            this.append(init._h[i][0], init._h[i][1]);
    } else if (Array.isArray(init)) {
        for (i = 0; i < init.length; i++) this.append(init[i][0], init[i][1]);
    } else {
        for (k in init)
            if (Object.prototype.hasOwnProperty.call(init, k))
                this.append(k, init[k]);
    }
}
(function (P) {
    function find(h, name) {
        var k = String(name).toLowerCase(), i;
        for (i = 0; i < h._h.length; i++) if (h._h[i][0] === k) return i;
        return -1;
    }
    method(P, 'append', function (name, value) {
        var i = find(this, name);
        if (i >= 0) this._h[i][1] += ', ' + value;
        else this._h.push([String(name).toLowerCase(), String(value)]);
    });
    method(P, 'set', function (name, value) {
        var i = find(this, name);
        if (i >= 0) this._h[i][1] = String(value);
        else this._h.push([String(name).toLowerCase(), String(value)]);
    });
    method(P, 'get', function (name) {
        var i = find(this, name);
        return i >= 0 ? this._h[i][1] : null;
    });
    method(P, 'has', function (name) { return find(this, name) >= 0; });
    method(P, 'delete', function (name) {
        var i = find(this, name);
        if (i >= 0) this._h.splice(i, 1);
    });
    method(P, 'forEach', function (fn, self) {
        var h = this._h.slice(), i;
        for (i = 0; i < h.length; i++) fn.call(self, h[i][1], h[i][0], this);
    });
    method(P, 'entries', function () {
        return this._h.map(function (e) { return [e[0], e[1]]; }).values(); });
    method(P, 'keys', function () {
        return this._h.map(function (e) { return e[0]; }).values(); });
    method(P, 'values', function () {
        return this._h.map(function (e) { return e[1]; }).values(); });
    method(P, Symbol.iterator, P.entries);
})(Headers.prototype);
G.Headers = Headers;

function Response(body, init) {
    init = init || {};
    hide(this, '_body', (body === undefined || body === null) ? ''
        : String(body));
    this.status = init.status === undefined ? 200 : init.status | 0;
    this.statusText = init.statusText === undefined
        ? (STATUS_TEXT[this.status] || '') : String(init.statusText);
    this.ok = this.status >= 200 && this.status < 300;
    this.headers = new Headers(init.headers);
    this.url = init.url ? String(init.url) : '';
    this.redirected = false;
    this.type = 'basic';
    this.bodyUsed = false;
}
(function (P) {
    function take(r) {
        if (r.bodyUsed)
            return Promise.reject(new TypeError('body already read'));
        r.bodyUsed = true;
        return Promise.resolve(r._body);
    }
    method(P, 'text', function () { return take(this); });
    method(P, 'json', function () { return take(this).then(JSON.parse); });
    method(P, 'clone', function () {
        var r;
        if (this.bodyUsed) throw new TypeError('body already read');
        r = new Response(this._body, { status: this.status,
            statusText: this.statusText, headers: this.headers,
            url: this.url });
        return r;
    });
})(Response.prototype);
G.Response = Response;

G.fetch = function (input, init) {
    return new Promise(function (resolve, reject) {
        var url, method, headers = {}, body, h, sent;
        init = init || {};
        if (input && typeof input === 'object' && !(input instanceof URL) &&
            input.url !== undefined) {
            url = String(input.url);
            if (init.method === undefined) init.method = input.method;
            if (init.headers === undefined) init.headers = input.headers;
            if (init.body === undefined) init.body = input.body;
        } else {
            url = String(input);
        }
        method = String(init.method || 'GET').toUpperCase();
        h = new Headers(init.headers);
        h.forEach(function (v, k) { headers[k] = [k, v]; });
        body = init.body;
        if (body !== undefined && body !== null) {
            if (method === 'GET' || method === 'HEAD') {
                reject(new TypeError('fetch: GET/HEAD cannot have a body'));
                return;
            }
            if (!headers['content-type'])
                headers['content-type'] = ['content-type',
                    (body instanceof URLSearchParams)
                        ? 'application/x-www-form-urlencoded;charset=UTF-8'
                        : 'text/plain;charset=UTF-8'];
            body = String(body);
        }
        sent = absURL(url);
        netStart(method, url, headers, body, false,
            function (err, status, resHeaders, data) {
                var r;
                if (err) {
                    reject(new TypeError('fetch failed: ' + err));
                    return;
                }
                r = new Response(data, { status: status, url: sent });
                resHeaders.forEach(function (e) {
                    r.headers.append(e[0], e[1]); });
                resolve(r);
            });
    });
};

/* ------------------------------------------------------------------ */
/* hooks for the C side                                                */

function fireReady(state) {
    readyState = state;
    writeOpen = [];
    dispatch(doc, new Event('readystatechange'));
    if (state === 'interactive')
        dispatch(doc, new Event('DOMContentLoaded', { bubbles: true }));
    else if (state === 'complete')
        dispatch(G, new Event('load'));
}

return {
    click: function (node) { return fireClick(node, true); },
    submit: function (form) { return submitForm(form, null, true); },
    event: function (target, type, flags) {
        var ev = new Event(type, { bubbles: !!(flags & 1),
                                   cancelable: !!(flags & 2) });
        ev.isTrusted = true;
        return dispatch(target === null ? G : target, ev);
    },
    net: netDone,
    ready: fireReady,
    scriptError: function (msg, file) {
        var ev;
        try {
            if (typeof G.onerror === 'function' &&
                G.onerror(msg, file, 0, 0, null) === true)
                return;
        } catch (e) { /* ignored */ }
        ev = new ErrorEvent('error', { message: msg, filename: file,
                                       cancelable: true });
        /* window.onerror was called above with its own signature */
        var m = G[S_LISTEN];
        if (m && m.error) {
            ev.target = G; ev.currentTarget = G;
            m.error.slice().forEach(function (l) {
                try {
                    if (typeof l.fn === 'function') l.fn.call(G, ev);
                } catch (e) { /* ignored */ }
            });
        }
    },
    flushWrite: flushWrite,
    pushWrite: function () { writeStack.push(writeBuf); writeBuf = ''; },
    resolve: absURL
};
})
