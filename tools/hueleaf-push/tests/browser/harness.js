const assert = require('node:assert/strict');
const vm = require('node:vm');
const fs = require('node:fs');
const path = require('node:path');
const web = path.resolve(__dirname, '../../web');
const tick = () => new Promise((resolve) => setImmediate(resolve));
const result = (id) => ({ id, preview: id, name: id, coverage: 1 });

function element(tag = 'div') {
    return {
        tag,
        value: '',
        style: {},
        dataset: {},
        disabled: true,
        checked: false,
        options: [],
        children: [],
        handlers: {},
        captures: new Set(),
        classList: {
            add() {},
            remove() {},
            contains() {
                return false;
            }
        },
        set innerHTML(v) {
            this.options = [];
            this.children = [];
            for (const match of v.matchAll(/<(span|button|input)\b/g)) this.children.push(element(match[1]));
        },
        querySelectorAll(tag) {
            return this.children.flatMap((child) => [
                ...(child.tag === tag ? [child] : []),
                ...child.querySelectorAll(tag)
            ]);
        },
        addEventListener(name, fn) {
            (this.handlers[name] ||= []).push(fn);
        },
        appendChild(v) {
            this.options.push(v);
            this.children.push(v);
        },
        setPointerCapture(id) {
            this.captures.add(id);
        },
        hasPointerCapture(id) {
            return this.captures.has(id);
        },
        releasePointerCapture(id) {
            this.captures.delete(id);
        },
        setAttribute(name, value) {
            this[name] = value;
        },
        focus() {
            this.focused = true;
        },
        getContext() {
            return { translate() {}, rotate() {}, drawImage() {} };
        },
        toDataURL() {
            return 'data:rotated';
        },
        clientWidth: 480
    };
}

function pageElements() {
    const html = fs.readFileSync(path.join(web, 'index.html'), 'utf8').replace(/<!--[\s\S]*?-->/g, '');
    const elements = new Map();
    for (const [, tag, , id] of html.matchAll(/<(\w+)\b[^>]*?\sid\s*=\s*(["'])(.*?)\2[^>]*>/g)) {
        assert(!elements.has(id), 'Duplicate HTML id: ' + id);
        elements.set(id, element(tag));
    }
    return elements;
}

async function createApp(t, { connected = true } = {}) {
    const elements = pageElements();
    const requests = [],
        readers = [],
        images = [],
        uploads = [];
    const httpRequests = [],
        stripRequests = [],
        infoReplies = [],
        planRequests = [];
    const windowHandlers = {},
        documentHandlers = {};
    const intervals = [],
        timers = new Map();
    let nextId = 0;
    const unexpected = [];
    t.after(() => assert.deepEqual(unexpected, [], 'Missing HTML element or unexpected request'));

    const mock = {
        info: {
            fw: '1.5.0',
            battery: 80,
            free_kb: 1024,
            ready: true,
            state: 'idle',
            strip: true,
            upload_session_supported: true,
            upload_session_active: false,
            upload_no_refresh: true,
            uptime_ms: 100000
        },
        selectionListing: { connected: true, items: [] },
        confirmed: false,
        sessionFailure: null,
        infoError: null,
        holdList: false,
        listBusy: false,
        holdInfo: false
    };
    function node(id) {
        if (!elements.has(id)) {
            unexpected.push('#' + id);
            assert.fail('Missing HTML element #' + id);
        }
        return elements.get(id);
    }
    function runTimer(delay) {
        const entry = [...timers].find(([, timer]) => timer.delay === delay);
        assert(entry, 'No timer scheduled at ' + delay + 'ms');
        timers.delete(entry[0]);
        return entry[1].fn();
    }

    const context = vm.createContext({
        document: {
            getElementById: node,
            createElement: element,
            addEventListener(name, fn) {
                (documentHandlers[name] ||= []).push(fn);
            }
        },
        window: {
            addEventListener(name, fn) {
                windowHandlers[name] = fn;
            }
        },
        TextEncoder,
        console,
        confirm: () => mock.confirmed,
        setTimeout(fn, delay) {
            timers.set(++nextId, { fn, delay });
            return nextId;
        },
        clearTimeout(id) {
            timers.delete(id);
        },
        setInterval(fn, delay) {
            intervals.push({ fn, delay });
        },
        devicePixelRatio: 1,
        FileReader: class {
            readAsDataURL(file) {
                this.file = file;
                readers.push(this);
            }
        },
        Image: class {
            constructor() {
                this.naturalWidth = 480;
                this.naturalHeight = 720;
            }
            set src(v) {
                this.value = v;
                images.push(this);
            }
        },
        fetch: async (path, options) => {
            httpRequests.push({ path, body: options && options.body && JSON.parse(options.body) });
            let body,
                ok = true;
            if (path === '/api/convert') {
                body = await new Promise((resolve, reject) =>
                    requests.push({
                        body: JSON.parse(options.body),
                        resolve,
                        reject
                    })
                );
            } else if (path === '/api/ports') body = { ports: [], default: null };
            else if (path === '/api/settings') body = { settings: {}, panel_mm: [52.1, 78.2] };
            else if (path === '/api/send') {
                const upload = JSON.parse(options.body);
                uploads.push(upload);
                if (!upload.preview) mock.info = { ...mock.info, upload_session_active: true };
                body = { job: 'upload' };
            } else if (path === '/api/job?id=upload')
                body = await new Promise((resolve) => {
                    mock.finishUpload = resolve;
                });
            else if (path.startsWith('/api/list')) {
                if (mock.listBusy) {
                    ok = false;
                    body = { error: '设备忙碌', device_status: -9 };
                } else if (mock.holdList)
                    body = await new Promise((resolve) => {
                        mock.replyList = resolve;
                    });
                else body = JSON.parse(JSON.stringify(mock.selectionListing));
            } else if (path.startsWith('/api/info')) {
                if (mock.infoError) throw mock.infoError;
                body = mock.holdInfo
                    ? await new Promise((resolve) => infoReplies.push(resolve))
                    : { ...mock.info };
                if (body instanceof Error) throw body;
            } else if (path === '/api/remote-pin') body = { ok: true };
            else if (path === '/api/strip') {
                const request = JSON.parse(options.body);
                body = await new Promise((resolve) => stripRequests.push({ body: request, resolve }));
                ok = body.ok !== false;
                if (ok) mock.info = { ...mock.info, strip: request.on };
            } else if (path === '/api/show') {
                mock.info = { ...mock.info, name: JSON.parse(options.body).name };
                body = { ok: true };
            } else if (path === '/api/slideshow-plan') {
                body = await new Promise((resolve) =>
                    planRequests.push({ body: JSON.parse(options.body), resolve })
                );
                if (body.info) mock.info = { ...body.info };
                if (body.selection)
                    mock.selectionListing = {
                        connected: true,
                        selection: body.selection,
                        items: body.selection.items
                    };
            } else if (path === '/api/session') {
                const action = JSON.parse(options.body).action;
                if (mock.sessionFailure) {
                    ok = false;
                    body = { error: mock.sessionFailure };
                } else {
                    if (action === 0) mock.info = { ...mock.info, upload_session_active: false };
                    body = {
                        active: mock.info.upload_session_active,
                        supported: mock.info.upload_session_supported
                    };
                }
            } else {
                unexpected.push(path);
                throw new Error('Unexpected request: ' + path);
            }
            return { ok, json: async () => body };
        }
    });
    // Link the real ES import graph in one isolated browser context.
    async function loadApp() {
        const modules = new Map();
        function link(specifier, parent) {
            const file = path.resolve(parent ? path.dirname(parent.identifier) : web, specifier);
            if (!modules.has(file)) {
                const source = fs.readFileSync(file, 'utf8');
                const inspect = parent
                    ? ''
                    : '\nexport {device, editor, upload, gallery, syncControls, refresh, pollPlayback};';
                modules.set(file, new vm.SourceTextModule(source + inspect, { context, identifier: file }));
            }
            return modules.get(file);
        }
        const app = link('./app.js');
        await app.link(link);
        await app.evaluate();
        return app.namespace;
    }
    const {
        device,
        editor,
        upload: transfers,
        gallery,
        syncControls,
        refresh,
        pollPlayback
    } = await loadApp();
    const { image } = editor,
        { draft, planDirty } = gallery;
    const convert = () => node('mode').onchange();
    await tick();

    if (connected) {
        node('port').value = 'FAKE';
        await refresh();
    }

    async function loadImage() {
        node('file').onchange({ target: { files: [{ name: 'example.png', type: 'image/png' }] } });
        const reader = readers.at(-1);
        reader.result = 'data:example';
        await reader.onload();
        images.at(-1).onload();
        await tick();
        requests.at(-1).resolve(result('prepared'));
        await tick();
        assert.equal(image.frameId, 'prepared');
    }

    return {
        node,
        mock,
        device,
        editor,
        transfers,
        gallery,
        syncControls,
        refresh,
        pollPlayback,
        image,
        draft,
        planDirty,
        convert,
        loadImage,
        runTimer,
        requests,
        readers,
        images,
        uploads,
        httpRequests,
        stripRequests,
        infoReplies,
        planRequests,
        windowHandlers,
        documentHandlers,
        intervals
    };
}

module.exports = { createApp, tick, result };
